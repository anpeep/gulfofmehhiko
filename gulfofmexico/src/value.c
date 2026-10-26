// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "value.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ast.h"
#include "diag.h"
#include "env.h"
#include "equality.h"
#include "gc.h"
#include "util.h"

static Value undef_singleton = {.type = V_UNDEF};

// ---------------------------------------------------------------- deletion

static Value **deleted = NULL;
static size_t ndeleted = 0;
static size_t capdeleted = 0;

static Value *raw(VType type) {
    Value *v = mem_calloc(sizeof *v);
    v->type = type;
    gc_track_value(v);
    return v;
}

static Value *raw_strn(const char *s, size_t n) {
    Value *v = raw(V_STR);
    v->as.str.cap = n + 1;
    v->as.str.data = mem_alloc(v->as.str.cap);
    memcpy(v->as.str.data, s, n);
    v->as.str.data[n] = '\0';
    v->as.str.len = n;
    return v;
}

static Value *guard(Value *v) {
    for (size_t i = 0; i < ndeleted; i++) {
        if (value_equals(3, deleted[i], v)) {
            diag_runtime("%s has been deleted", value_repr(v));
        }
    }
    return v;
}

// Deleted values live as long as the program, so the collector does not
// know about them.
void value_mark_deleted(const Value *v) {
    Value *copy = mem_calloc(sizeof *copy);
    copy->type = v->type;
    if (v->type == V_STR) {
        copy->as.str.cap = v->as.str.len + 1;
        copy->as.str.data = mem_alloc(copy->as.str.cap);
        memcpy(copy->as.str.data, v->as.str.data, v->as.str.len + 1);
        copy->as.str.len = v->as.str.len;
    } else {
        copy->as = v->as;
    }
    deleted = vec_grow(deleted, &capdeleted, ndeleted + 1, sizeof *deleted);
    deleted[ndeleted++] = copy;
}

bool value_is_primitive(const Value *v) {
    return v->type == V_UNDEF || v->type == V_NUM || v->type == V_STR || v->type == V_BOOL;
}

// ---------------------------------------------------------------- constructors

Value *v_undef(void) {
    return &undef_singleton;
}

Value *v_num(double d) {
    Value *v = raw(V_NUM);
    v->as.num = d;
    return guard(v);
}

Value *v_strn(const char *s, size_t n) {
    return guard(raw_strn(s, n));
}

Value *v_str(const char *s) {
    return v_strn(s, strlen(s));
}

Value *v_tri(Tri t) {
    Value *v = raw(V_BOOL);
    v->as.tri = t;
    return guard(v);
}

Value *v_bool(bool b) {
    return v_tri(b ? TRI_TRUE : TRI_FALSE);
}

Value *v_arr(void) {
    return raw(V_ARR);
}

Value *v_obj(Env *scope, Value *cls) {
    Value *v = raw(V_OBJ);
    v->as.obj.scope = scope;
    v->as.obj.cls = cls;
    return v;
}

Value *v_func(Node *decl, Env *closure, bool tariff) {
    Value *v = raw(V_FUNC);
    v->as.fn.decl = decl;
    v->as.fn.closure = closure;
    v->as.fn.tariff = tariff;
    return v;
}

Value *v_class(const char *name, Node *decl, Env *closure) {
    Value *v = raw(V_CLASS);
    v->as.cls.name = name;
    v->as.cls.decl = decl;
    v->as.cls.closure = closure;
    return v;
}

Value *v_builtin(BuiltinFn fn) {
    Value *v = raw(V_BUILTIN);
    v->as.builtin = fn;
    return v;
}

Value *v_signal(Value *initial) {
    Value *v = raw(V_SIGNAL);
    v->as.sig.val = initial;
    return v;
}

Value *value_copy_prim(Value *v) {
    if (v->type == V_STR) {
        Value *copy = v_strn(v->as.str.data, v->as.str.len);
        copy->as.str.markup = v->as.str.markup;
        return copy;
    }
    return v;
}

// ---------------------------------------------------------------- conversion

bool value_to_number(const Value *v, double *out) {
    switch (v->type) {
    case V_NUM:
        *out = v->as.num;
        return true;
    case V_BOOL:
        *out = v->as.tri == TRI_TRUE ? 1.0 : (v->as.tri == TRI_FALSE ? 0.0 : 0.5);
        return true;
    case V_STR: {
        const char *s = v->as.str.data;
        while (*s == ' ' || *s == '\t')
            s++;
        if (!(*s == '-' || *s == '+' || *s == '.' || (*s >= '0' && *s <= '9'))) return false;
        char *end = NULL;
        double d = strtod(s, &end);
        if (end == s) return false;
        while (*end == ' ' || *end == '\t')
            end++;
        if (*end != '\0') return false;
        *out = d;
        return true;
    }
    default:
        return false;
    }
}

bool value_truthy(const Value *v) {
    switch (v->type) {
    case V_UNDEF:
        return false;
    case V_NUM:
        return v->as.num != 0;
    case V_STR:
        return v->as.str.len > 0;
    case V_BOOL:
        if (v->as.tri == TRI_MAYBE) return rand() % 2 == 0;
        return v->as.tri == TRI_TRUE;
    default:
        return true;
    }
}

static void format_number(StrBuf *sb, double d) {
    char buf[64];
    if (isnan(d)) {
        sb_puts(sb, "NaN");
    } else if (isinf(d)) {
        sb_puts(sb, d > 0 ? "Infinity" : "-Infinity");
    } else {
        if (d == 0) d = fabs(d); // -0 prints as 0
        if (d == floor(d) && fabs(d) < 1e15) {
            snprintf(buf, sizeof buf, "%.0f", d);
        } else {
            snprintf(buf, sizeof buf, "%.15g", d);
        }
        sb_puts(sb, buf);
    }
}

static void repr_into(StrBuf *sb, const Value *v, bool quote, int depth) {
    if (depth > 6) {
        sb_puts(sb, "...");
        return;
    }
    switch (v->type) {
    case V_UNDEF:
        sb_puts(sb, "undefined");
        break;
    case V_NUM:
        format_number(sb, v->as.num);
        break;
    case V_STR:
        if (quote) sb_putc(sb, '"');
        sb_append(sb, v->as.str.data, v->as.str.len);
        if (quote) sb_putc(sb, '"');
        break;
    case V_BOOL:
        sb_puts(sb, v->as.tri == TRI_TRUE ? "true" : (v->as.tri == TRI_FALSE ? "false" : "maybe"));
        break;
    case V_ARR:
        sb_putc(sb, '[');
        for (size_t i = 0; i < v->as.arr.len; i++) {
            if (i) sb_puts(sb, ", ");
            repr_into(sb, v->as.arr.vals[i], true, depth + 1);
        }
        sb_putc(sb, ']');
        break;
    case V_OBJ: {
        if (v->as.obj.cls) {
            sb_puts(sb, v->as.obj.cls->as.cls.name);
            sb_putc(sb, ' ');
        }
        sb_puts(sb, "{");
        bool first = true;
        const Env *scope = v->as.obj.scope;
        for (size_t i = 0; i < scope->nvars; i++) {
            const Decl *d = var_current(scope->vars[i]);
            if (!d) continue;
            sb_puts(sb, first ? " " : ", ");
            first = false;
            sb_puts(sb, scope->vars[i]->name);
            sb_puts(sb, ": ");
            repr_into(sb, d->val, true, depth + 1);
        }
        sb_puts(sb, first ? "}" : " }");
        break;
    }
    case V_FUNC:
        sb_puts(sb, "[function ");
        sb_puts(sb, v->as.fn.decl->text ? v->as.fn.decl->text : "");
        sb_putc(sb, ']');
        break;
    case V_CLASS:
        sb_puts(sb, "[class ");
        sb_puts(sb, v->as.cls.name);
        sb_putc(sb, ']');
        break;
    case V_BUILTIN:
        sb_puts(sb, "[builtin]");
        break;
    case V_SIGNAL:
        sb_puts(sb, "[signal ");
        repr_into(sb, v->as.sig.val, true, depth + 1);
        sb_putc(sb, ']');
        break;
    }
}

// The returned text is scratch: it is freed at the end of the current statement.
char *value_to_string(const Value *v) {
    StrBuf sb;
    sb_init(&sb);
    repr_into(&sb, v, false, 0);
    return gc_scratch(sb.data);
}

char *value_repr(const Value *v) {
    StrBuf sb;
    sb_init(&sb);
    repr_into(&sb, v, true, 0);
    return gc_scratch(sb.data);
}

void value_destroy(Value *v) {
    if (v->type == V_STR) {
        mem_free(v->as.str.data);
    } else if (v->type == V_ARR) {
        mem_free(v->as.arr.keys);
        mem_free(v->as.arr.vals);
    }
    mem_free(v);
}

// ---------------------------------------------------------------- arrays

// Index of the first element whose key is >= `key`.
static size_t arr_lower_bound(const Value *a, double key) {
    size_t lo = 0, hi = a->as.arr.len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (a->as.arr.keys[mid] < key) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

Value *arr_get(const Value *a, double key) {
    size_t i = arr_lower_bound(a, key);
    if (i < a->as.arr.len && a->as.arr.keys[i] == key) return a->as.arr.vals[i];
    return NULL;
}

void arr_set(Value *a, double key, Value *v) {
    size_t i = arr_lower_bound(a, key);
    if (i < a->as.arr.len && a->as.arr.keys[i] == key) {
        a->as.arr.vals[i] = v;
        return;
    }
    size_t need = a->as.arr.len + 1;
    size_t cap = a->as.arr.cap;
    a->as.arr.keys = vec_grow(a->as.arr.keys, &cap, need, sizeof *a->as.arr.keys);
    cap = a->as.arr.cap;
    a->as.arr.vals = vec_grow(a->as.arr.vals, &cap, need, sizeof *a->as.arr.vals);
    a->as.arr.cap = cap;
    size_t tail = a->as.arr.len - i;
    memmove(a->as.arr.keys + i + 1, a->as.arr.keys + i, tail * sizeof *a->as.arr.keys);
    memmove(a->as.arr.vals + i + 1, a->as.arr.vals + i, tail * sizeof *a->as.arr.vals);
    a->as.arr.keys[i] = key;
    a->as.arr.vals[i] = v;
    a->as.arr.len++;
}

void arr_push(Value *a, Value *v) {
    double key = a->as.arr.len == 0 ? -1.0 : floor(a->as.arr.keys[a->as.arr.len - 1]) + 1.0;
    arr_set(a, key, v);
}

Value *arr_pop(Value *a) {
    if (a->as.arr.len == 0) return v_undef();
    return a->as.arr.vals[--a->as.arr.len];
}

// ---------------------------------------------------------------- strings

void str_append(Value *s, const char *text, size_t n) {
    s->as.str.data = vec_grow(s->as.str.data, &s->as.str.cap, s->as.str.len + n + 1, 1);
    memcpy(s->as.str.data + s->as.str.len, text, n);
    s->as.str.len += n;
    s->as.str.data[s->as.str.len] = '\0';
}

// Strings hold UTF-8. A character is a lead byte followed by its continuation
// bytes (10xxxxxx), so counting the bytes that are not continuations counts characters.
static bool is_continuation(char c) {
    return ((unsigned char)c & 0xC0) == 0x80;
}

size_t str_length(const Value *s) {
    size_t count = 0;
    for (size_t i = 0; i < s->as.str.len; i++) {
        if (!is_continuation(s->as.str.data[i])) count++;
    }
    return count;
}

Value *str_char_at(const Value *s, size_t index) {
    const char *data = s->as.str.data;
    const size_t len = s->as.str.len;
    size_t i = 0;
    for (size_t seen = 0; i < len; i++) {
        if (is_continuation(data[i])) continue;
        if (seen++ == index) {
            size_t end = i + 1;
            while (end < len && is_continuation(data[end]))
                end++;
            return v_strn(data + i, end - i);
        }
    }
    return NULL;
}

// Removes the last UTF-8 character.
Value *str_pop(Value *s) {
    if (s->as.str.len == 0) return v_undef();
    size_t end = s->as.str.len;
    size_t start = end - 1;
    while (start > 0 && ((unsigned char)s->as.str.data[start] & 0xC0) == 0x80)
        start--;
    Value *popped = v_strn(s->as.str.data + start, end - start);
    s->as.str.len = start;
    s->as.str.data[start] = '\0';
    return popped;
}
