// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "equality.h"

#include <math.h>
#include <string.h>
#include <strings.h>

static int eq_depth = 0;

static bool strict_equal(const Value *a, const Value *b);

static bool strict_equal_arrays(const Value *a, const Value *b) {
    if (a == b) return true;
    if (a->as.arr.len != b->as.arr.len) return false;
    if (eq_depth > 50) return false; // arrays that contain themselves
    eq_depth++;
    bool same = true;
    for (size_t i = 0; i < a->as.arr.len && same; i++) {
        same = a->as.arr.keys[i] == b->as.arr.keys[i] &&
               strict_equal(a->as.arr.vals[i], b->as.arr.vals[i]);
    }
    eq_depth--;
    return same;
}

static bool strict_equal(const Value *a, const Value *b) {
    if (a->type != b->type) return false;
    switch (a->type) {
    case V_UNDEF:
        return true;
    case V_NUM:
        return a->as.num == b->as.num;
    case V_STR:
        return a->as.str.len == b->as.str.len &&
               memcmp(a->as.str.data, b->as.str.data, a->as.str.len) == 0;
    case V_BOOL:
        return a->as.tri == b->as.tri;
    case V_ARR:
        return strict_equal_arrays(a, b);
    case V_OBJ:
        return a->as.obj.scope == b->as.obj.scope;
    case V_FUNC:
        return a == b;
    case V_CLASS:
        return a == b;
    case V_BUILTIN:
        return a->as.builtin == b->as.builtin;
    case V_SIGNAL:
        return a == b;
    }
    return false;
}

static bool same_text(const Value *a, const Value *b, bool ignore_case) {
    char *x = value_to_string(a);
    char *y = value_to_string(b);
    return ignore_case ? strcasecmp(x, y) == 0 : strcmp(x, y) == 0;
}

bool value_equals(int level, const Value *a, const Value *b) {
    if (level >= 3) return strict_equal(a, b);

    double x = 0, y = 0;
    bool nx = value_to_number(a, &x);
    bool ny = value_to_number(b, &y);

    if (level == 2) {
        if (a->type == b->type) return strict_equal(a, b);
        if (nx && ny) return x == y;
        return same_text(a, b, false);
    }

    if (nx && ny) return round(x) == round(y);
    return same_text(a, b, true);
}
