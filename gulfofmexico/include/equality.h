// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include "value.h"

// Gulf of Mexico has four levels of equality. This implements the first
// three (`=`, `==`, `===`); `====` also depends on where values come from
// and is handled by the interpreter.
//   1: very loose (numbers are rounded, text ignores case)
//   2: loose (types are converted)
//   3: strict (same type, same value)
bool value_equals(int level, const Value *a, const Value *b);
