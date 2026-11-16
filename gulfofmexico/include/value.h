// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef struct Env Env;
typedef struct Node Node;
typedef struct Value Value;

typedef enum {
    V_UNDEF,
    V_NUM,
    V_STR,
    V_BOOL,
    V_ARR,
    V_OBJ,
    V_FUNC,
    V_CLASS,
    V_BUILTIN,
    V_SIGNAL
} VType;

// Booleans have one and a half bits: true, false and maybe.
typedef enum { TRI_FALSE, TRI_TRUE, TRI_MAYBE } Tri;

typedef Value *(*BuiltinFn)(Value **args, size_t nargs);

typedef struct Class {
    const char *name;
    Node *decl;
    Env *closure;
    bool instantiated; // a class may only ever have one instance
} Class;

struct Value {
    VType type;
    bool gc_mark; // used by the garbage collector (gc.c)
    union {
        double num;
        Tri tri;
        struct {
            char *data;
            size_t len;
            size_t cap;
            bool markup; // produced by a DBX element: inserted into other elements as it is
        } str;
        // Arrays start at index -1. Elements are stored as (key, value) pairs
        // sorted by key, so fractional indices simply slot in between.
        struct {
            double *keys;
            Value **vals;
            size_t len;
            size_t cap;
        } arr;
        // Objects (and class instances) are just a scope full of variables.
        struct {
            Env *scope;
            Value *cls; // the V_CLASS value it was made from, or NULL
        } obj;
        struct {
            Node *decl;
            Env *closure;
            bool tariff;
        } fn;
        Class cls; // V_CLASS
        BuiltinFn builtin;
        // A signal is one function that gets (no argument) and sets (one argument).
        struct {
            Value *val;
        } sig;
    } as;
};

Value *v_undef(void);
Value *v_num(double d);
Value *v_str(const char *s);
Value *v_strn(const char *s, size_t n);
Value *v_tri(Tri t);
Value *v_bool(bool b);
Value *v_arr(void);
Value *v_obj(Env *scope, Value *cls);
Value *v_func(Node *decl, Env *closure, bool tariff);
Value *v_class(const char *name, Node *decl, Env *closure);
Value *v_builtin(BuiltinFn fn);
Value *v_signal(Value *initial);

// Strings are mutable, so they are copied when stored in a variable.
Value *value_copy_prim(Value *v);
bool value_is_primitive(const Value *v);

bool value_to_number(const Value *v, double *out);
bool value_truthy(const Value *v);
char *value_to_string(const Value *v); // print() style
char *value_repr(const Value *v);      // strings are quoted

Value *arr_get(const Value *a, double key);
void arr_set(Value *a, double key, Value *v);
void arr_push(Value *a, Value *v);
Value *arr_pop(Value *a);

size_t str_length(const Value *s);                // characters, not bytes
Value *str_char_at(const Value *s, size_t index); // NULL if out of range
void str_append(Value *s, const char *text, size_t n);
Value *str_pop(Value *s);

// Frees a Value and the memory it owns (not the Values it points to).
void value_destroy(Value *v);

// `delete 3!` makes the value 3 impossible to create from then on.
void value_mark_deleted(const Value *v);
