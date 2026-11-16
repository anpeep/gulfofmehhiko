// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "env.h"

#include <string.h>

#include "gc.h"
#include "util.h"

static Var *find_var(const Env *e, const char *name);

static long current_step = 0;
static long seq_counter = 0;

void env_set_step(long step) {
    current_step = step;
}

Env *env_new(Env *parent) {
    Env *e = mem_calloc(sizeof *e);
    e->parent = parent;
    gc_track_env(e);
    return e;
}

void env_destroy(Env *e) {
    for (size_t i = 0; i < e->nvars; i++) {
        Var *v = e->vars[i];
        for (size_t j = 0; j < v->ndecls; j++) {
            mem_free(v->decls[j]->hist);
            mem_free(v->decls[j]);
        }
        mem_free(v->decls);
        mem_free(v->watchers);
        mem_free(v->name);
        mem_free(v);
    }
    mem_free(e->vars);
    mem_free(e);
}

Decl *env_take_hoisted(const Env *e, const char *name, const Node *from) {
    Var *v = find_var(e, name);
    if (!v) return NULL;
    for (size_t i = 0; i < v->ndecls; i++) {
        if (v->decls[i]->hoist_node == from && !v->decls[i]->expired) return v->decls[i];
    }
    return NULL;
}

static Var *find_var(const Env *e, const char *name) {
    for (size_t i = 0; i < e->nvars; i++) {
        if (strcmp(e->vars[i]->name, name) == 0) return e->vars[i];
    }
    return NULL;
}

static bool decl_alive(const Decl *d) {
    if (d->expired) return false;
    if (d->has_step_expiry && current_step > d->expire_step) return false;
    if (d->has_time_expiry && now_seconds() >= d->expire_time) return false;
    return true;
}

Decl *var_current(Var *v) {
    Decl *best = NULL;
    for (size_t i = 0; i < v->ndecls; i++) {
        Decl *d = v->decls[i];
        if (!decl_alive(d)) continue;
        if (!best || d->priority > best->priority ||
            (d->priority == best->priority && d->seq > best->seq)) {
            best = d;
        }
    }
    return best;
}

Decl *env_declare(Env *e, const char *name, Value *val, bool can_reassign, bool can_mutate,
                  int priority) {
    Var *v = find_var(e, name);
    if (!v) {
        v = mem_calloc(sizeof *v);
        v->name = mem_strdup(name);
        e->vars = vec_grow(e->vars, &e->capvars, e->nvars + 1, sizeof *e->vars);
        e->vars[e->nvars++] = v;
    }
    Decl *d = mem_calloc(sizeof *d);
    d->var = v;
    d->val = val;
    d->can_reassign = can_reassign;
    d->can_mutate = can_mutate;
    d->priority = priority;
    d->seq = ++seq_counter;
    v->decls = vec_grow(v->decls, &v->capdecls, v->ndecls + 1, sizeof *v->decls);
    v->decls[v->ndecls++] = d;
    return d;
}

Decl *env_lookup_here(const Env *e, const char *name) {
    Var *v = find_var(e, name);
    return v ? var_current(v) : NULL;
}

Decl *env_lookup(Env *e, const char *name) {
    for (Env *c = e; c; c = c->parent) {
        Decl *d = env_lookup_here(c, name);
        if (d) return d;
    }
    return NULL;
}

Var *env_find_var(Env *e, const char *name) {
    Decl *d = env_lookup(e, name);
    return d ? d->var : NULL;
}

void decl_set_value(Decl *d, Value *v) {
    d->hist = vec_grow(d->hist, &d->caphist, d->nhist + 1, sizeof *d->hist);
    d->hist[d->nhist++] = d->val;
    d->val = v;
    d->version++;
}

void var_add_watcher(Var *v, Node *cond, Node *body, Env *env) {
    v->watchers = vec_grow(v->watchers, &v->capwatchers, v->nwatchers + 1, sizeof *v->watchers);
    v->watchers[v->nwatchers++] = (Watcher){cond, body, env};
}
