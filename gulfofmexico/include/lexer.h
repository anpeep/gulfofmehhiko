// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "token.h"

// While quiet, the lexer does not print warnings (used for the pre-scan).
void lex_set_quiet(bool quiet);

// Splits one unit of source text into tokens. The returned array always ends
// with a T_EOF token. `first_line` is the line number of the first line.
// s[i] is a '{': returns the index of the matching '}' (or len if there is none).
// Nested braces and quoted text inside are skipped.
size_t lex_skip_braces(const char *s, size_t len, size_t i);

Token *lex_unit(const char *file, const char *src, size_t len, int first_line, size_t *count);
