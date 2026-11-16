// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "builtins.h"

#include <stdio.h>

static Value *builtin_print(Value **args, size_t nargs) {
    for (size_t i = 0; i < nargs; i++) {
        if (i > 0) fputc(' ', stdout);
        fputs(value_to_string(args[i]), stdout);
    }
    fputc('\n', stdout);
    return v_undef();
}

void builtins_install(Env *root) {
    // Priority 0: any declaration written by the user wins over a built-in.
    env_declare(root, "print", v_builtin(builtin_print), false, false, 0);
}
