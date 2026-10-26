// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "value.h"

typedef struct Var Var;
typedef struct Decl Decl;

// One declaration of a variable. A name can be declared many times: the
// declaration with the highest priority (number of '!') wins, and among
// equals the most recent one does.
struct Decl {
    Var *var;
    Value *val;
    bool can_reassign;
    bool can_mutate;
    bool eternal; // `const const const`: can never change, survives between runs
    int priority;
    long seq;
    long version;           // changes whenever the value does, for `next`
    const char *type_regex; // RegExp<...> type: pattern that string values must match
    const Node *hoist_node; // the declaration this one was hoisted from (negative lifetime)
    bool expired;
    bool has_step_expiry;
    long expire_step;
    bool has_time_expiry;
    double expire_time;
    Value **hist; // earlier values, for `previous`
    size_t nhist;
    size_t caphist;
};

typedef struct {
    Node *cond;
    Node *body;
    Env *env;
} Watcher;

struct Var {
    char *name;
    Decl **decls;
    size_t ndecls;
    size_t capdecls;
    Watcher *watchers; // `when` blocks watching this variable
    size_t nwatchers;
    size_t capwatchers;
};

struct Env {
    bool gc_mark; // used by the garbage collector (gc.c)
    Env *parent;
    Var **vars;
    size_t nvars;
    size_t capvars;
};

Env *env_new(Env *parent);
void env_set_step(long step); // statements executed so far, for lifetimes

Decl *env_declare(Env *e, const char *name, Value *val, bool can_reassign, bool can_mutate,
                  int priority);
Decl *env_lookup(Env *e, const char *name);            // searches parent scopes too
Decl *env_lookup_here(const Env *e, const char *name); // this scope only
Var *env_find_var(Env *e, const char *name);           // the Var behind env_lookup()
Decl *env_take_hoisted(const Env *e, const char *name, const Node *from); // see Decl.hoist_node

void env_destroy(Env *e); // frees a scope and its variables (not the Values in them)

Decl *var_current(Var *v); // the winning live declaration, or NULL

void decl_set_value(Decl *d, Value *v);
void var_add_watcher(Var *v, Node *cond, Node *body, Env *env);
