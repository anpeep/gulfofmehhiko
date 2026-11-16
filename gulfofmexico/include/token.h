// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    T_WORD, // identifiers, numbers, keywords: anything that is not punctuation
    T_STR,  // a string literal (text holds the decoded content)
    T_OP,   // operators and brackets
    T_TERM, // a statement terminator: !, !!!, ?, ¡
    T_DBX,  // an embedded <element>...</element> (text holds the raw markup)
    T_EOF
} TokType;

typedef struct {
    TokType type;
    char *text;
    size_t off; // byte offset into the unit source
    size_t len;
    int line;
    int spaces_before; // spaces directly before the token (same line)
    int spaces_after;  // spaces directly after the token (same line)
    bool nl_before;    // the token is the first one on its line
    int prio;          // T_TERM: number of '!' (negative for '¡')
    bool debug;        // T_TERM: it was a '?'
} Token;
