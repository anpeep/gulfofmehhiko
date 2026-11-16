// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include <stdbool.h>

#include "ast.h"
#include "options.h"

// Prepares the interpreter: global scope, built-ins, random seed.
void interp_init(const Options *opts);

// Runs one parsed unit (file). Runtime errors are reported through
// diag_runtime() and do not return.
void interp_run_unit(const char *unit_name, Node *program);

// Delivers the events that are still queued. Call after the last unit.
void interp_finish(void);

// Saves values that must outlive the program. Safe to call at any time.
// Returns false if they could not be saved.
bool interp_shutdown(void);
