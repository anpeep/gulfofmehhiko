# Gulf of Mexico (C Edition)

Welcome to **Gulf of Mexico** (formerly known as DreamBerd)[cite: 2], the most advanced, mathematically sound, and emotionally volatile programming language ever conceived—now being built from scratch in pure **C**.

## Overview

Gulf of Mexico is a work of satire and a masterclass in esoteric language design created by Lu Wilson[cite: 2]. This project brings its visionary specification to life using systems-level C. No garbage-collected runtimes, no hand-holding—just raw pointers, custom parsing, and strict adherence to the rules of the Gulf of Mexico Foundation.

---

## Core Rules & Language Specification

To ensure our C implementation achieves perfection, our interpreter will support the following canonical Gulf of Mexico features:

### 1. Punctuation & Emotion (`!`, `?`, `;`)
* **Statements:** End every statement with an exclamation mark (`!`). Feel free to use multiple for added intensity (`print("Hello")!!!`)[cite: 2].
* **Debugging:** Use a question mark (`?`) at the end of a line to print runtime debug information to the console[cite: 2].
* **The "Not" Operator:** In a brilliant twist, exclamation marks are for enthusiasm, so the logical NOT operator is a semi-colon (`;`)[cite: 2].

### 2. Variable Declarations & Mutability
Gulf of Mexico features a granular four-tier declaration matrix:
* `const const`: Immutable constants that cannot change in any way[cite: 2].
* `const var`: Constant variables that can be edited (e.g., popped/pushed) but not reassigned[cite: 2].
* `var const`: Variable constants that can be reassigned but not edited[cite: 2].
* `var var`: Fully mutable variables[cite: 2].
* **Global Persistence:** The ultimate `const const const` keyword, which makes a value immutable globally across all machines by opening GitHub issues and running GitHub Actions[cite: 2].

### 3. Naming & Unicode
* Variables and constants can be named using any Unicode character, string, or even numbers (e.g., `const const 5 = 4!`)[cite: 2].

### 4. Arrays
* **Starting Index:** Arrays start at `-1` to bridge the gap between user intuition and hardware reality[cite: 2].
* **Float Indexing:** You can use floating-point numbers for indices (e.g., `scores[0.5] = 4!`)[cite: 2].

### 5. Booleans (1.5 Bits)
* Booleans can be `true`, `false`, or `maybe`[cite: 2]. Stored internally as one-and-a-half bits.

### 6. Significant Whitespace & Arithmetic
* The order of operations is determined by spacing: `1 + 2*3` evaluates differently than `1+2 * 3`[cite: 2].
* Supports native fractions (`1/2`) and number names (`one + two`)[cite: 2].

### 7. Indentation
* All indents must be precisely 3 spaces long (or -3 spaces)[cite: 2].

### 8. Multi-Level Equality
* Compare with varying degrees of precision: `=`, `==`, `===`, and `====`[cite: 2].

### 9. Flexible Functions
* Declare functions using any sequential letters from the word `function` (`function`, `func`, `fun`, `fn`, `f`)[cite: 2].

### 10. Time Travel & Lifetimes
* Specify variable lifetimes using angle brackets (`name<2>`)[cite: 2].
* Use negative lifetimes (`<-1>)` for variable hoisting so variables exist before they are created[cite: 2].

---

## How We Plan to Build It in C

Writing an esoteric language interpreter in C requires a robust, modular layout. We are organizing the project with clean separation of concerns:

```text
gulf-of-mexico-c/
├── .gitignore
├── .clang-format
├── LICENSE
├── README.md
├── Makefile
├── include/
│   ├── lexer.h          # Tokenizes symbols, handles multi-character operators (===, etc.)
│   ├── parser.h         # Builds AST respecting 3-space indents and emotion markers (!)
│   ├── evaluator.h      # Executes statements and handles weird semantics (arrays at -1)
│   └── memory.h         # Manages lifetimes, variable overloading, and global state
├── src/
│   ├── main.c           # Entry point and file runner
│   ├── lexer.c          # Lexical analysis implementation
│   ├── parser.c         # Parsing logic
│   ├── evaluator.c      # Tree-walk evaluation engine
│   └── memory.c         # Variable storage, overloading, and scope handling
└── tests/
    └── run_tests.sh     # Integration tests verifying correct satire execution
```

## Implementation Strategy in C

- The Lexer (src/lexer.c): Must tokenize unconventional identifiers (like emojis and numbers as variable names), multiple exclamation marks, and complex equality operators (====)[cite: 2].

- The Parser (src/parser.c): Implements line-ending validation for ! and ?, checks 3-space indentation rules, and builds expressions where parentheses act as pure whitespace[cite: 2].

- The Evaluator (src/evaluator.c): Handles array indexing starting at -1, three-valued boolean logic (true, false, maybe), and variable overloading where heavily-exclaimed declarations take priority[cite: 2].

## Ownership Notice

In accordance with Gulf of Mexico Foundation guidelines: Because this project uses the name GulfOfMexico (via its C implementation context), ownership remains strictly with the community, free from corporate foundation oversight.

## Installation & Running

To build and run the interpreter using the Makefile:

```bash
make
./build/gom source.gom
```