// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include <stdbool.h>

#include "env.h"

// Values declared with `const const const` or with the lifetime <Infinity>
// outlive the program. They are kept in a small tab-separated text file.

// `path` may be NULL, which disables persistence.
void persist_init(const char *path);

// Declares every saved variable in `root`.
void persist_load(Env *root);

// Remembers a value (only numbers, strings and booleans can be kept).
void persist_store(const char *name, const Value *v, bool can_reassign, bool can_mutate,
                   bool eternal, int priority);

// Writes the file if anything changed. Returns false if that failed.
bool persist_flush(void);
