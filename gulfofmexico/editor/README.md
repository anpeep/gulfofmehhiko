<!-- SPDX-License-Identifier: MIT -->

# Editor support

`vscode-gom/` is a Visual Studio Code extension that highlights `.gom` files: strings with any
number of quotes, `!` `?` `¡` terminators, lifetimes like `<2>`, the four declaration kinds, the
fuzzy `function` keyword, DBX tags with `{expressions}`, rich-text names, comments and so on.

## Install

Copy the folder into your extensions directory and restart VS Code:

```sh
cp -r editor/vscode-gom ~/.vscode/extensions/gulfofmexico-gom   # Linux / macOS
```

Or build an installable package and install that:

```sh
cd editor/vscode-gom
npx @vscode/vsce package --allow-missing-repository --skip-license
code --install-extension gulfofmexico-gom-0.1.0.vsix
```

It is a plain TextMate grammar, so other editors that read `.tmLanguage.json` files (such as Sublime
Text) can use `vscode-gom/syntaxes/gom.tmLanguage.json` too.

## How it was tested

The extension was tried in Visual Studio Code by the project's author and works. In addition,
`make test-editor` (needs Node.js) runs `vscode-gom/test/tokens.test.js`. It loads the grammar with
`vscode-textmate` and `vscode-oniguruma`, the libraries Visual Studio Code itself uses to highlight
code, tokenizes 21 pieces of Gulf of Mexico code (55 checks) and verifies which scopes, i.e.
colours, selected words receive. The package was built with the official `@vscode/vsce` tool, which
validates the extension manifest.

The language README suggests another route, the third-party `vscode-highlight` extension with a
settings file from the language's own repository. That file could not be downloaded when this was
written, so this extension does the job instead.
