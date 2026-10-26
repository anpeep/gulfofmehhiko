// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
//
// Tokenizes Gulf of Mexico code with the grammar, using vscode-textmate and
// vscode-oniguruma: the libraries Visual Studio Code itself uses to highlight
// code. Then checks which scopes (colours) selected pieces of text get.
//
//   cd editor/vscode-gom/test && npm install && npm test
"use strict";
const fs = require("fs");
const path = require("path");
const vsctm = require("vscode-textmate");
const oniguruma = require("vscode-oniguruma");

const grammarPath = path.join(__dirname, "..", "syntaxes", "gom.tmLanguage.json");
const wasm = fs.readFileSync(require.resolve("vscode-oniguruma/release/onig.wasm")).buffer;
const onigLib = oniguruma.loadWASM(wasm).then(() => ({
  createOnigScanner: (patterns) => new oniguruma.OnigScanner(patterns),
  createOnigString: (s) => new oniguruma.OnigString(s),
}));

const registry = new vsctm.Registry({
  onigLib,
  loadGrammar: async (scope) =>
    scope === "source.gom"
      ? vsctm.parseRawGrammar(fs.readFileSync(grammarPath, "utf8"), grammarPath)
      : null,
});

// Each case: source lines, then [line index, text, scope that must be present].
// A scope of "!x" means that x must NOT be present.
const cases = [
  ["declaration", ['const const sName = "Lu"!'], [
    [0, "const", "storage.type.gom"],
    [0, '"Lu"', "string.quoted.double.gom"],
    [0, "!", "keyword.operator.priority.gom"],
  ]],
  ["const const const", ["const const const pi = 3.14!"], [
    [0, "3.14", "constant.numeric.gom"],
  ]],
  ["interpolation", ['print("Hello ${name}, {age}€!")!'], [
    [0, "print", "entity.name.function.call.gom"],
    [0, "${name}", "meta.embedded.interpolation.gom"],
    [0, "{age}€", "meta.embedded.interpolation.gom"],
  ]],
  ["function keyword, fuzzy", ["fn add(a, b) => a + b!"], [
    [0, "fn", "storage.type.function.gom"],
    [0, "add", "entity.name.function.gom"],
    [0, "=>", "keyword.operator.gom"],
  ]],
  ["function keyword, longer", ["functi power(a, b) => a ^ b!"], [
    [0, "functi", "storage.type.function.gom"],
  ]],
  ["async function", ["async funct count() => {"], [
    [0, "async", "storage.modifier.async.gom"],
    [0, "funct", "storage.type.function.gom"],
    [0, "count", "entity.name.function.gom"],
  ]],
  ["a call is not a definition", ["print(x)!", "score++!"], [
    [0, "print", "!storage.type.function.gom"],
    [0, "print", "entity.name.function.call.gom"],
    [1, "++", "keyword.operator.gom"],
  ]],
  ["lifetimes", ["const const name<2> = \"Luke\"!", "const const early<-1> = 5!", "var var n<Infinity> = 1!", "var var t<20s> = 1!"], [
    [0, "<2>", "storage.modifier.lifetime.gom"],
    [1, "<-1>", "storage.modifier.lifetime.gom"],
    [2, "<Infinity>", "storage.modifier.lifetime.gom"],
    [3, "<20s>", "storage.modifier.lifetime.gom"],
  ]],
  ["comment", ["print(1)! // not code"], [
    [0, "// not code", "comment.line.double-slash.gom"],
  ]],
  ["strings with many quotes", ['"""say "hi" now"""', "''''four''''", "\"\"", "''"], [
    [0, 'say "hi" now', "string.quoted.multi.gom"],
    [1, "four", "string.quoted.multi.gom"],
  ]],
  ["unclosed string stops at the end of the line", ['print("oops', "const const x = 5!"], [
    [0, "oops", "string.quoted.double.gom"],
    [1, "const", "storage.type.gom"],
    [1, "5", "!string"],
  ]],
  ["control flow and constants", ["if (;false) {", "} else if (maybe) {", "return True!"], [
    [0, "if", "keyword.control.gom"],
    [0, "false", "constant.language.gom"],
    [1, "else", "keyword.control.gom"],
    [1, "maybe", "constant.language.gom"],
    [2, "return", "keyword.control.gom"],
    [2, "True", "constant.language.gom"],
  ]],
  ["terminators", ["print(1)!!!", "print(2)?", "print(3)¡"], [
    [0, "!!!", "keyword.operator.priority.gom"],
    [1, "?", "keyword.operator.debug.gom"],
    [2, "¡", "keyword.operator.priority.negative.gom"],
  ]],
  ["equality operators", ["3 ==== pi", "a === b"], [
    [0, "====", "keyword.operator.gom"],
    [1, "===", "keyword.operator.gom"],
  ]],
  ["rich text names", ["print(<b>name</b>)!"], [
    [0, "<b>name</b>", "markup.bold.gom"],
  ]],
  ["types", ["const var age: Int = 28!", "const const e: RegExp<[a-z]+> = \"a\"!"], [
    [0, "Int", "support.type.gom"],
    [1, "RegExp", "support.type.gom"],
  ]],
  ["comparison is not a tag", ["print(a < b)!", "if (a <b) {"], [
    [0, "<", "!entity.name.tag.gom"],
    [1, "b", "!entity.name.tag.gom"],
  ]],
  ["DBX element with attributes and expressions", ['   return <div htmlClassName="big" id={name}>Hello {name}</div>'], [
    [0, "div", "entity.name.tag.gom"],
    [0, "htmlClassName", "entity.other.attribute-name.gom"],
    [0, '"big"', "string.quoted.double.gom"],
    [0, "name", "meta.embedded.expression.gom"],
  ]],
  ["DBX over several lines", ["funct F() => {", "   return (", '      <label for="n">Name</label>', '      <input id="n" />', "   )", "}", "print(1)!"], [
    [2, "label", "entity.name.tag.gom"],
    [2, "for", "entity.other.attribute-name.gom"],
    [3, "input", "entity.name.tag.gom"],
    [6, "print", "entity.name.function.call.gom"],
  ]],
  ["DBX at the start of a line", ["<p>Click here</p>", "print(1)!"], [
    [0, "p", "entity.name.tag.gom"],
    [1, "print", "entity.name.function.call.gom"],
  ]],
  ["array and signals", ["const var [get, set] = use(0)!", "scores[-1]"], [
    [0, "use", "entity.name.function.call.gom"],
    [1, "-", "keyword.operator.gom"],
  ]],
];

async function main() {
  const grammar = await registry.loadGrammar("source.gom");
  let failures = 0;
  let checks = 0;

  for (const [name, lines, expectations] of cases) {
    // Tokenize all lines, carrying the state from one line to the next.
    let ruleStack = vsctm.INITIAL;
    const tokens = [];
    for (const line of lines) {
      const result = grammar.tokenizeLine(line, ruleStack);
      tokens.push(result.tokens.map((t) => ({ text: line.slice(t.startIndex, t.endIndex), scopes: t.scopes })));
      ruleStack = result.ruleStack;
    }

    for (const [lineIndex, text, wanted] of expectations) {
      checks++;
      const negative = wanted.startsWith("!");
      const scope = negative ? wanted.slice(1) : wanted;

      // The tokens that make up `text` on that line (a token may be bigger or smaller).
      const line = lines[lineIndex];
      const start = line.indexOf(text);
      if (start < 0) {
        console.log(`FAIL ${name}: the text ${JSON.stringify(text)} is not on line ${lineIndex}`);
        failures++;
        continue;
      }
      let offset = 0;
      const covering = [];
      for (const t of tokens[lineIndex]) {
        const end = offset + t.text.length;
        if (end > start && offset < start + text.length) covering.push(t);
        offset = end;
      }
      const has = covering.some((t) => t.scopes.some((s) => s.startsWith(scope)));
      if (has === negative) {
        failures++;
        console.log(`FAIL ${name}: ${JSON.stringify(text)} ${negative ? "should not have" : "should have"} the scope ${scope}`);
        for (const t of covering) console.log(`       ${JSON.stringify(t.text)} -> ${t.scopes.slice(1).join(" ")}`);
      }
    }
  }

  console.log(`${checks - failures} of ${checks} checks passed`);
  process.exit(failures === 0 ? 0 : 1);
}

main().catch((e) => {
  console.error(e);
  process.exit(2);
});
