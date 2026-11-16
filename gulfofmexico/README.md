<!-- SPDX-License-Identifier: MIT -->

# gulfofmexico

An interpreter for the [Gulf of Mexico](https://github.com/TodePond/GulfOfMexico) programming
language (formerly DreamBerd), written in C11. It is a tree-walking interpreter: source text is
turned into tokens, then into an AST, which is evaluated directly. There is no target language.

> **AI use:** large parts of this code were written with the help of Claude (Anthropic) and then
> reviewed and tested by the author. This is also marked in the header of every source file.

## Platform

Linux only (uses POSIX `clock_gettime`, `nanosleep`, `getline`, `getopt_long`).
Tested on Ubuntu 24.04 with GCC 13.3. Needs a C11 compiler and `make`.

## Build and run

```sh
make                                   # builds ./gulfofmexico
./gulfofmexico examples/hello.gom      # run a program
echo 'print("hi")!' | ./gulfofmexico - # read the program from stdin
```

```
Usage: gulfofmexico [options] FILE

  -s, --seed N      seed the random number generator (maybe, tariff)
      --no-tariff   do not apply the tariff to imported code
      --state FILE  keep const const const / <Infinity> values in FILE
                    (default: $GOM_STATE_FILE or ~/.gulfofmexico_state)
      --no-persist  do not read or write that file
      --event SPEC  queue an event for addEventListener: TYPE or TYPE:KEY
                    (click, keydown:a, ...); can be repeated
      --events FILE read events from FILE, one per line
      --gc-stress   collect garbage before every statement (testing)
  -V, --version     print the version
  -h, --help        print this help text
```

Output of the program (`print`) goes to stdout. Warnings, errors and `?` debug lines go to stderr.
Exit codes: `0` ok, `64` bad command line, `65` syntax error, `66` a file could not be read or
written (the program, an `--events` file, the state file or the output), `70` runtime error.

Other make targets:

| target | what it does |
|---|---|
| `make test` | runs all the test programs (`tests/cases`, `tests/readme`) and some option checks |
| `make debug` | builds `./gulfofmexico-debug` with AddressSanitizer and UBSan |
| `make test-gc` | the tests under the sanitizers with a garbage collection before every statement |
| `make test-rx` | compares the regular expression engine with Python's `re` (and `regex`, if installed) on random patterns |
| `make unicode-data` | regenerates `src/unicode_data.c` (needs `pip install regex`) |
| `make test-fuzz` | feeds the interpreter random and damaged programs under the sanitizers |
| `make test-editor` | checks the VS Code highlighting grammar (needs Node.js) |
| `make lint` | cppcheck and a strict clang build (needs cppcheck and clang) |
| `make format` | clang-format |
| `make clean` | removes build products |

## Writing programs

Every statement ends with `!` (more of them means more priority) or `?` (also prints debug info).

```java
const const name = "Luke"!                // can't be changed in any way
const var list = [3, 2, 5]!               // can be edited, not re-assigned
var const mood = "calm"!                  // can be re-assigned, not edited
var var score = 0!                        // both

print("Hello ${name}!")!
print(list[-1])!                          // arrays start at -1
list[0.5] = 4!                            // float indexes
score++!
print(previous score)!

function add(a, b) => a + b!              // fn, func, f ... any letters of "function"
print(add(1, 2*3))!                       // 7: spaces decide precedence
print(add 1, 2)!                          // parentheses are just whitespace

if (score = 1) {                          // = is the loosest equality
   print("one")!
}
```

Things to know:

- **Indent with 3 spaces.** Other indents produce a warning.
- **There are no loops.** Use recursion or `when`. Recursion stops at 800 nested calls.
- **Limits:** code nested more than ~600 levels deep is a syntax error, and expressions nested more
  than ~4000 levels deep are a runtime error (instead of crashing).
- **`a = b`** assigns when `a` is a variable, and compares otherwise (`3 = 3.14!` is true). Assignments chain: `x = y = 3!` sets both.
- **`?`** debug output looks like `[debug] file.gom:3: score() => 9`.
- **Several files in one program:** lines of `=====` start a new file; `export x to "file"!` in
  one file and `import x!` in the target file connect them. Imported functions run 25% slower and
  lose 25% of their lines (use `--no-tariff` while testing).
- **State between runs:** `const const const` values and `<Infinity>` variables are saved to the
  state file. Use `--no-persist` to keep a program from touching it.
- **Events:** there is no browser, so events come from the command line:
  `./gulfofmexico --event keydown:a --event click prog.gom`. `addEventListener("keydown", (e) => ...)`
  registers a listener, `await next x` waits (delivering queued events) until `x` changes, and the
  events that are left are delivered when the program ends.
- See `examples/` for runnable programs.

## Supported language features

| Feature | Notes |
|---|---|
| `!` priority, `?` debug, `¡` negative priority | |
| `const`/`var` x2, `const const const` | the last one is global, immutable and saved between runs |
| Overloading | highest `!` count wins, then the newest declaration |
| Any name, numbers as names, number words | `const const 5 = 4!`, `one + two`, emoji names |
| Strings with any number of quotes, or none | `"a"`, `'a'`, `"""a"""`, bare `Luke` |
| Interpolation | `${x}`, `£{x}`, `¥{x}`, `{x}€`, member access as `{obj$field}` |
| Arrays from -1 with float indexes | `push`, `pop`, `length`; destructuring `[a, b] = [1, 2]`; strings are indexed and counted by character, not byte (`"日本".length` is 2) |
| Whitespace precedence, fractions | `1 + 2*3` is 7, `1+2 * 3` is 9, `1/2` is 0.5; numbers may be `1e-5` or `2.5e+3` |
| Division by zero | gives `undefined` |
| Booleans with `maybe` | `maybe` is random in conditions |
| Four equality levels | `=`, `==`, `===`, `====` (identity) |
| Types | annotations are ignored; `String == Char[]` and `Int == Digit[]` are true |
| `RegExp<...>` types | string values (also when re-assigned) must match the whole pattern; Perl/JavaScript syntax, see below |
| Functions | any in-order abbreviation of `function`; `async` functions take turns line by line; lambdas `(a, b) => a + b` |
| Parentheses are whitespace | `add(3, 2)`, `add 3, 2`, `(add (3, 2))`, `add)3, 2(` all work, also for functions imported from another file |
| `if` / `else if` / `else`, `return` | |
| Lifetimes | `<2>` lines, `<20s>` seconds (also `ms`, `m`, `h`), `<-1>` hoisting (lines only), `<Infinity>` kept between runs |
| `previous x`, `current x`, `next x` | `await next x` waits for a change, delivering events meanwhile |
| `when (cond) { ... }` | runs after the watched variables change |
| `delete` | values (`delete 3!`) and keywords (`delete class!`, `delete delete!`) |
| Classes | `class` / `className`, `new`, only one instance ever |
| `reverse!` | runs the current block backwards |
| `Date.now()` | can be assigned to: `Date.now() -= 3600000!` |
| `addEventListener`, `requestAnimationFrame` | events come from `--event` / `--events` |
| Signals | `use(0)`, `score(9)!`, `score()?`, `[get, set] = use(0)` and deeper splitting |
| Semantic naming | `sName`, `iAge`, `fScore`, `bHappy` are checked against their values (warning only); `g_name` is global |
| DBX | `return <div htmlClassName="x" id={name}>Hi {name}</div>` gives the HTML as a string; `{expressions}` work in text and attributes and are HTML-escaped; `class`/`className` are errors |
| Rich text | `<b>name</b>` and `<i>name</i>` are separate variables from `name` |
| AEMI, AQMI, ABI, AI | missing `!`, quotes and brackets are inserted; incomplete code is "queued" |

## Regular expression types

`const const code: RegExp<[A-Z][0-9]+> = "A12"!` only accepts strings that match the *whole* pattern,
and the check is repeated whenever the variable changes. The engine is part of this program
(`rx.c`), so there is no library to install. It supports:

- groups `(...)`, `(?:...)`, named `(?<name>...)` / `(?P<name>...)`, atomic `(?>...)`
- back-references `\1`..`\9`, `\k<name>`, `(?P=name)` (a reference to a group that has not matched fails)
- alternation, classes `[a-z\d]`, `. \d \w \s \D \W \S \b \B`, `^ $`
- escapes `\n \r \t \f \v \0 \xHH \uHHHH \u{H...}`
- quantifiers `* + ? {n} {n,} {n,m}`, lazy (`*?`) and possessive (`*+`)
- lookahead `(?=...)` `(?!...)` and lookbehind `(?<=...)` `(?<!...)` (of any width, as in JavaScript)
- flags `(?i)` (ignore case), `(?m)` (`^` `$` at every line), `(?s)` (`.` matches a newline) and
  `(?x)` (ignore white space and `#` comments), also off (`(?-i)`), combined (`(?im)`) and scoped
  (`(?i:...)`). A flag set inside a group ends with the group
- Unicode properties `\p{...}`: **every property** the Python `regex` package knows, about 100
  properties with all their values and aliases and 1,500 names that work on their own. That includes
  the general categories (`\p{L}` `\p{Lu}` `\p{Nd}` `\p{Sc}`, `\p{Uppercase_Letter}`), all scripts
  (`\p{Greek}`, `\p{Script=Han}`, `\p{sc:Cyrl}`, `\p{Script_Extensions=Greek}`), blocks
  (`\p{InBasicLatin}`, `\p{Block=Greek_and_Coptic}`), binary properties (`\p{Alphabetic}` `\p{Emoji}`
  `\p{ID_Start}` `\p{Math}` `\p{White_Space}` ..., also `\p{Emoji=No}`) and enumerated ones
  (`\p{East_Asian_Width=Wide}`, `\p{Line_Break=BK}`, `\p{Bidi_Class=R}`, `\p{Numeric_Type=Decimal}`,
  `\p{NFD_Quick_Check=No}`, ...). Names ignore case, spaces, `_` and `-`. They can be negated
  (`\P{L}`, `\p{^L}`) and used inside classes (`[\p{L}\d_]`). Case-insensitively, `\p{Lu}` `\p{Ll}`
  `\p{Lt}` mean "any cased letter"
- conditionals `(?(1)yes|no)`, `(?(name)yes|no)` and `(?(?=x)yes|no)`; the `no` branch is optional
- recursion and subroutine calls: `(?R)` (the whole pattern), `(?1)`, `(?-1)`, `(?+1)`, `(?&name)`,
  `(?P>name)`. They can be used before the group is written, backtrack like everything else, and give
  the captured groups back their old values when the call returns. A call that would recurse
  forever without consuming anything simply fails. This is enough for balanced brackets,
  palindromes and arithmetic expressions (`tests/cases/75_regex_recursion.gom`)

Text is UTF-8 and is matched one character at a time (`.` matches `日`, `[^é]` matches a whole
character); `\d \w \s` match ASCII only. Case-insensitive matching follows the Unicode simple case
folding of *all* characters (1,424 groups of letters that are equal when case is ignored: `k` and the
Kelvin sign, `s` and `ſ`, `ǆ` `ǅ` `Ǆ`, Georgian, Cherokee, Deseret, ...); a character that needs a
full folding to several letters (`ß` to `ss`) is not equal to those letters. As in JavaScript, `$`
only matches at the very end (not before a final newline) and `.` does not match `\r`. `\g<name>` and
`\g<1>` are back-references, as in the `regex` package. A pattern that needs too much backtracking is
reported as too complex, and an invalid or unsupported pattern (an unknown `\p{...}`, the flag `(?a)`,
a conditional with three branches, a call of a group that does not exist) is a syntax error. A
pattern may span several lines (useful with `(?x)`). The engine was compared with Python's `re` and
`regex` modules on hundreds of thousands of random patterns, strings, property names and
characters (`make test-rx`), and the long email regex from the language README behaves identically.
The Unicode data in `src/unicode_data.c` (about 1.4 MB of generated source) is generated by
`tools/gen_unicode_data.py` (`make unicode-data`).

## DBX and escaping

Values put into DBX with `{...}` are HTML-escaped (`& < > " '`), so a string cannot inject markup:
`<p>{"<b>"}</p>` is `<p>&lt;b&gt;</p>`. The result of a DBX element is *markup*, and markup is inserted
as it is, so elements nest (`<ul>{Item("a")}</ul>`), and so do arrays of elements
(`<ul>{[Item("a"), Item("b")]}</ul>`). A string you build yourself, even from markup
(`"<i>" + x`), is plain text and gets escaped. In an attribute value (`title={x}`) everything is escaped.
A lone `<b>word</b>` or `<i>word</i>` is a rich-text name, not an element. DBX can be used
wherever an operand is expected, also after operators: `a == <p>x</p>`, `"a" + <i>b</i>`.

## Editor support

`editor/vscode-gom/` is a small VS Code extension that highlights `.gom` files; see
`editor/README.md`. `make test-editor` checks the grammar with the same libraries VS Code uses.

## Not implemented

Nothing from the language README is missing. Beyond it, the regular expression engine has no
`\p{...}` names that the `regex` package does not know and no flags other than `i m s x`.

## Layout

```
include/   headers (one per module)
src/       main.c, options, source (file splitting), lexer, parser, ast, value, equality,
           env (variables and lifetimes), interp, builtins, persist, rx (regular expressions) with
           unicode and unicode_data (generated tables),
           gc (memory), diag (errors), util (allocation)
docs/      WALKTHROUGH.md: how the regex engine and DBX work
tools/     gen_unicode_data.py (generates src/unicode_data.c)
editor/    VS Code highlighting extension
tests/     run_tests.sh; cases/*.gom (own tests) and readme/*.gom (every example from the language
           README), each with a .expected file (and .exit / .args when needed)
examples/  small programs
```

## Memory

- **Values and scopes** (`Value`, `Env`) are garbage collected (`gc.c`, mark and sweep). Collection
  runs at the start of a statement when the number of objects has doubled. Everything created while
  a statement runs stays alive until that statement ends, so no C variable ever points at freed
  memory. `--gc-stress` collects before *every* statement; `make test-gc` runs the whole test suite
  that way under AddressSanitizer.
- **Scratch text** (the result of `value_to_string`) is freed at the end of the statement;
  argument arrays and string buffers are freed right after use (`mem_free`, `sb_free`).
- **The program itself** (tokens, syntax tree, the source text) lives as long as the run.
- **Everything else is a safety net:** every block is also registered in a list (`util.c`), and
  `mem_free_all()` frees whatever is left when the program ends, including after an error. So the
  program never leaks, whichever way it exits.
- Files are closed after use and `getline()` buffers are freed with `free()`.

Example: `fib(24)` makes about 75,000 calls; before the collector it needed 142 MB, now it stays
at about 11 MB.
