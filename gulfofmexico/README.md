# Gulf of Mexico (C Edition)

Welcome to **Gulf of Mexico** (formerly known as DreamBerd)[https://github.com/TodePond/GulfOfMexico], the most advanced, mathematically sound, and emotionally volatile programming language ever conceived—now being built from scratch in pure **C**.

## Overview

Gulf of Mexico is a work of satire and a masterclass in esoteric language design created by Lu Wilson[https://github.com/TodePond]. This project brings its visionary specification to life using systems-level C. No garbage-collected runtimes, no hand-holding—just raw pointers, custom parsing, and strict adherence to the rules of the Gulf of Mexico Foundation.

---

## Core Rules & Language Specification

To ensure our C implementation achieves perfection, our interpreter will support the following canonical Gulf of Mexico features:

### 1. Punctuation & Emotion (`!`, `?`, `;`)
* **Statements:** End every statement with an exclamation mark (`!`). Feel free to use multiple for added intensity (`print("Hello")!!!`).
* **Debugging:** Use a question mark (`?`) at the end of a line to print runtime debug information to the console.
* **The "Not" Operator:** In a brilliant twist, exclamation marks are for enthusiasm, so the logical NOT operator is a semi-colon (`;`).

### 2. Variable Declarations & Mutability
Gulf of Mexico features a granular four-tier declaration matrix:
* `const const`: Immutable constants that cannot change in any way.
* `const var`: Constant variables that can be edited (e.g., popped/pushed) but not reassigned.
* `var const`: Variable constants that can be reassigned but not edited.
* `var var`: Fully mutable variables.
* **Global Persistence:** The ultimate `const const const` keyword, which makes a value immutable globally across all machines by opening GitHub issues and running GitHub Actions.

### 3. Naming & Unicode
* Variables and constants can be named using any Unicode character, string, or even numbers (e.g., `const const 5 = 4!`).

### 4. Arrays
* **Starting Index:** Arrays start at `-1` to bridge the gap between user intuition and hardware reality.
* **Float Indexing:** You can use floating-point numbers for indices (e.g., `scores[0.5] = 4!`).

### 5. Booleans (1.5 Bits)
* Booleans can be `true`, `false`, or `maybe`. Stored internally as one-and-a-half bits.

### 6. Significant Whitespace & Arithmetic
* The order of operations is determined by spacing: `1 + 2*3` evaluates differently than `1+2 * 3`.
* Supports native fractions (`1/2`) and number names (`one + two`).

### 7. Indentation
* All indents must be precisely 3 spaces long (or -3 spaces).

### 8. Multi-Level Equality
* Compare with varying degrees of precision: `=`, `==`, `===`, and `====`.

### 9. Flexible Functions
* Declare functions using any sequential letters from the word `function` (`function`, `func`, `fun`, `fn`, `f`).

### 10. Time Travel & Lifetimes
* Specify variable lifetimes using angle brackets (`name<2>`).
* Use negative lifetimes (`<-1>)` for variable hoisting so variables exist before they are created.

---

## How We Plan to Build It in C

Writing an esoteric language interpreter in C requires a robust, modular layout. We are organizing the project with clean separation of concerns:

```text
gulfofmexico/                # Binary name contains "GulfOfMexico" (satisfies ownership rules)
├── .gitignore               # Ignores build/ and binaries
├── .clang-format            # Code formatting rules
├── LICENSE                  # Open-source license
├── README.md                # Project documentation and specifications
├── Makefile                 # Build automation script (-Iinclude, -lm, debug targets)
├── include/                 # Public header files using opaque structs
│   ├── exitcodes.h          # OK, USAGE, SYNTAX_ERROR, RUNTIME_ERROR, IO_ERROR
│   ├── options.h            # Command-line options parsing
│   ├── diag.h               # Error types and reporting to stderr
│   ├── source.h             # File loading and ===== splitting
│   ├── token.h              # Token definitions
│   ├── lexer.h              # Lexical analysis
│   ├── ast.h                # Abstract Syntax Tree nodes
│   ├── parser.h             # Recursive descent and Pratt parsing
│   ├── value.h              # Tagged union Value type (reference-counted)
│   ├── garray.h             # Arrays starting at -1 with float indexing
│   ├── numnames.h           # Number names mapping (zero to twenty, etc.)
│   ├── env.h                # Variables, overloading, lifetimes, and history
│   ├── eval.h               # Expression and statement evaluation
│   ├── equality.h           # Multi-level equality operators (= to ====)
│   ├── interp.h             # Interpretation orchestration
│   ├── scheduler.h          # Async statement-stepping scheduler
│   ├── builtins.h           # Core built-in functions
│   ├── module.h             # File-to-file export/import handling
│   ├── persist.h            # Global state storage (e.g., $XDG_DATA_HOME)
│   └── util.h               # xmalloc, dynamic vectors, and UTF-8 helpers
├── src/                     # Implementation files (.c) corresponding to headers, plus main.c
├── examples/                # Sample files (hello.gom, arrays.gom, reverse.gom, etc.)
├── tests/
│   ├── run_tests.sh         # Test runner comparing cases/*.gom against .expected outputs
│   └── cases/               # Test cases
└── build/                   # Compiled objects (*.o) and binaries (ignored by git)
```

## Implementation Strategy in C

- The Lexer (src/lexer.c): Must tokenize unconventional identifiers (like emojis and numbers as variable names), multiple exclamation marks, and complex equality operators (====).

- The Parser (src/parser.c): Implements line-ending validation for ! and ?, checks 3-space indentation rules, and builds expressions where parentheses act as pure whitespace.

- The Evaluator (src/evaluator.c): Handles array indexing starting at -1, three-valued boolean logic (true, false, maybe), and variable overloading where heavily-exclaimed declarations take priority.

## Ownership Notice

In accordance with Gulf of Mexico Foundation guidelines: Because this project uses the name GulfOfMexico (via its C implementation context), ownership remains strictly with the community, free from corporate foundation oversight.

## Installation & Running

To build and run the interpreter using the Makefile:

```bash
make
./build/gom source.gom
```