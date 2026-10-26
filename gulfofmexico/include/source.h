// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include <stddef.h>

// A program can hold several "files", separated by lines of five or more '='
// characters, optionally with a name: ======= add.gom =======
typedef struct {
    char *name;
    const char *text; // points into the original buffer
    size_t len;
    int first_line;
} Unit;

Unit *source_split(const char *path, const char *text, size_t len, size_t *count);
