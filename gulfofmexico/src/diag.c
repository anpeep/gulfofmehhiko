// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "diag.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "exitcodes.h"

static jmp_buf *handler = NULL;
static const char *cur_file = "<unknown>";
static int cur_line = 0;
static int status = GOM_EXIT_OK;

void diag_set_handler(jmp_buf *jb) {
    handler = jb;
}

void diag_set_location(const char *file, int line) {
    cur_file = file;
    cur_line = line;
}

int diag_status(void) {
    return status;
}

static void report(const char *file, int line, const char *kind, const char *fmt, va_list ap) {
    fflush(stdout); // keep stdout and stderr in a sensible order
    fprintf(stderr, "%s:%d: %s: ", file, line, kind);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
}

static _Noreturn void fail(int code) {
    status = code;
    if (handler) longjmp(*handler, 1);
    exit(code);
}

void diag_warn(const char *file, int line, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    report(file, line, "warning", fmt, ap);
    va_end(ap);
}

void diag_warn_here(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    report(cur_file, cur_line, "warning", fmt, ap);
    va_end(ap);
}

void diag_syntax(const char *file, int line, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    report(file, line, "syntax error", fmt, ap);
    va_end(ap);
    fail(GOM_EXIT_SYNTAX);
}

void diag_runtime(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    report(cur_file, cur_line, "runtime error", fmt, ap);
    va_end(ap);
    fail(GOM_EXIT_RUNTIME);
}
