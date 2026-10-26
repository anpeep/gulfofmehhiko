// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include "env.h"

// Declares the built-in functions (print, ...) in the given scope.
void builtins_install(Env *root);
