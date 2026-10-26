// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include <stddef.h>

#include "ast.h"

// Records the functions declared in a unit. Call it for every unit of the program
// before parsing any of them, so that calls written without parentheses (`add 3, 2`)
// also work for functions that live in another file.
void parse_prescan(const char *file, const char *src, size_t len, int first_line);

// Parses one unit of source text into an S_BLOCK node holding its statements.
// Syntax errors are reported through diag_syntax() and do not return.
Node *parse_unit(const char *file, const char *src, size_t len, int first_line);
