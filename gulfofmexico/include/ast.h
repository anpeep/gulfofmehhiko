// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    // expressions
    N_WORD,    // text: identifier, number, or bare string
    N_STR,     // text: string literal
    N_INTERP,  // list: literal (N_STR) and expression parts
    N_ARRAY,   // list: elements
    N_OBJECT,  // list: key, value, key, value, ...
    N_UNARY,   // op, a
    N_BINARY,  // op, a, b
    N_CALL,    // a: callee, list: arguments
    N_INDEX,   // a: container, b: index
    N_MEMBER,  // a: object, text: member name
    N_NEW,     // text: class name, list: arguments
    N_PREV,    // text: "previous" or "current", a: variable
    N_POSTFIX, // op (OP_INC or OP_DEC), a: target
    N_LAMBDA,  // list: parameters (N_WORD), a: body, expr_body
    N_HTML,    // a: expression inserted into DBX markup (escaped); is_attr
    // statements
    S_DECL,   // text (or b: destructuring pattern), flags, life_*, a: initializer
    S_FUNC,   // text, list: parameters (N_WORD), a: body, expr_body
    S_CLASS,  // text, a: body block
    S_IF,     // a: condition, b: then, c: else (may be NULL)
    S_WHEN,   // a: condition, b: body
    S_RETURN, // a (may be NULL)
    S_DELETE, // text: keyword to delete, or a: value to delete
    S_REVERSE,
    S_BLOCK,  // list: statements
    S_EXPR,   // a
    S_ASSIGN, // op (OP_SET, OP_ADD, ...), a: target, b: value
    S_EXPORT, // text: name, text2: target file
    S_IMPORT  // text: name
} NodeKind;

typedef enum {
    OP_NONE,
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_POW,
    OP_MOD,
    OP_EQ1, // =
    OP_EQ2, // ==
    OP_EQ3, // ===
    OP_EQ4, // ====
    OP_LT,
    OP_GT,
    OP_LE,
    OP_GE,
    OP_NOT,
    OP_NEG,
    OP_INC,
    OP_DEC,
    OP_SET
} Op;

typedef enum { LIFE_NONE, LIFE_LINES, LIFE_SECONDS, LIFE_FOREVER } LifeKind;

typedef struct Node Node;

struct Node {
    NodeKind kind;
    int line;
    const char *kw; // keyword that introduced the statement (it can be deleted)
    char *text;
    char *text2;
    Op op;
    Node *a, *b, *c;
    Node **list;
    size_t n;
    size_t cap;

    // statement terminator
    int priority;
    bool debug;

    // declarations
    bool can_reassign;
    bool can_mutate;
    bool eternal;
    LifeKind life_kind;
    double life_val;

    bool expr_body; // S_FUNC: body is an expression, not a block
    bool is_async;  // S_FUNC: declared with `async`
    bool is_dbx;    // N_INTERP: the result is markup (a DBX element)
    bool is_attr;   // N_HTML: the value is an unquoted attribute value, attr={x}

    const char *src; // source text of the statement, for '?' debugging
    size_t srclen;
};

Node *node_new(NodeKind kind, int line);
void node_push(Node *parent, Node *child);
