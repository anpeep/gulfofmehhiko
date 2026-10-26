// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include <setjmp.h>

#include "util.h"

// All diagnostics go to stderr. Errors do not return: they print a message
// and jump back to the handler installed with diag_set_handler(), which keeps
// the parser and the evaluator free of error-propagation boilerplate. All
// memory is owned by the region allocator in util.h, so nothing leaks.

void diag_set_handler(jmp_buf *jb);
void diag_set_location(const char *file, int line); // used by runtime errors
int diag_status(void);                              // exit code of the last error

void diag_warn(const char *file, int line, const char *fmt, ...) GOM_PRINTF(3, 4);
void diag_warn_here(const char *fmt, ...) GOM_PRINTF(1, 2); // at the current statement
_Noreturn void diag_syntax(const char *file, int line, const char *fmt, ...)
    GOM_PRINTF(3, 4) GOM_NORETURN;
_Noreturn void diag_runtime(const char *fmt, ...) GOM_PRINTF(1, 2) GOM_NORETURN;
