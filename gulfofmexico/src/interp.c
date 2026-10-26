// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "interp.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "builtins.h"
#include "diag.h"
#include "env.h"
#include "equality.h"
#include "gc.h"
#include "persist.h"
#include "rx.h"
#include "util.h"
#include "value.h"

#define STEP_LIMIT 20000000L
#define DEPTH_LIMIT 800
#define EVAL_DEPTH_LIMIT 4000

typedef struct {
    char *target;
    char *name;
    Value *val;
} Export;

typedef struct {
    char *type;
    Value *fn;
} Listener;

typedef struct {
    char *type;
    char *key; // may be NULL
} Event;

// An async function call: its lines are run one at a time, taking turns
// with the main program and with each other.
typedef struct {
    Node *blk;  // body block, or
    Node *expr; // body expression
    size_t i;
    Env *env;
    bool done;
} Task;

static struct {
    Env *root;
    Env *unit_env; // scope of the unit being run
    const char *unit;
    long step;
    int depth;
    int watch_depth;
    int eval_depth;
    int tariff; // > 0 while running tariffed (imported) code
    bool no_tariff;
    bool returning;
    bool reverse_req;
    Value *retval;
    Value *last; // value of the statement that just ran, for '?'
    double date_offset_ms;
    Export *exports;
    size_t nexports;
    size_t capexports;
    Task *tasks;
    size_t ntasks;
    size_t captasks;
    Node *main_block; // the top-level block of the unit being run
    Listener *listeners;
    size_t nlisteners;
    size_t caplisteners;
    Event *events; // the queue of events the "browser" will deliver
    size_t nevents;
    size_t capevents;
    size_t next_event;
    Value **frames; // requestAnimationFrame callbacks waiting for the next frame
    size_t nframes;
    size_t capframes;
    bool ready;
} S;

static Value *eval(Node *n, Env *env);
static Value *eval_node(Node *n, Env *env);
static void hoist(Node *block, Env *env);
static void exec_assign(Node *n, Env *env);
static void check_regex(const char *pattern, const char *name, const Value *v);
static void check_semantic_name(const char *name, const Value *v);
static void exec(Node *n, Env *env);
static void exec_block(Node *blk, Env *env, bool new_scope);
static Value *call_value(Value *f, Value **args, size_t nargs);

// ---------------------------------------------------------------- async tasks

static void spawn_task(Node *decl, Env *env) {
    if (S.ntasks >= 100000) diag_runtime("Too many async functions are running");
    S.tasks = vec_grow(S.tasks, &S.captasks, S.ntasks + 1, sizeof *S.tasks);
    Task *t = &S.tasks[S.ntasks++];
    memset(t, 0, sizeof *t);
    if (decl->expr_body) {
        t->expr = decl->a;
    } else {
        t->blk = decl->a;
    }
    t->env = env;
}

static bool tasks_pending(void) {
    for (size_t i = 0; i < S.ntasks; i++) {
        if (!S.tasks[i].done) return true;
    }
    return false;
}

// Gives every running async function one turn (one line).
static void run_tasks_once(void) {
    const size_t count = S.ntasks; // functions started during this round wait for the next
    for (size_t i = 0; i < count; i++) {
        if (S.tasks[i].done) continue;
        Task t = S.tasks[i]; // the array may move while a line runs
        if (t.expr) {
            S.tasks[i].done = true;
            eval(t.expr, t.env);
            continue;
        }
        if (t.i >= t.blk->n) {
            S.tasks[i].done = true;
            continue;
        }
        S.tasks[i].i++;
        exec(t.blk->list[t.i], t.env);
        S.reverse_req = false;
        if (S.returning) {
            S.returning = false;
            S.retval = NULL;
            S.tasks[i].done = true;
        } else if (S.tasks[i].i >= t.blk->n) {
            S.tasks[i].done = true;
        }
    }

    size_t keep = 0; // forget the functions that have finished
    for (size_t i = 0; i < S.ntasks; i++) {
        if (!S.tasks[i].done) S.tasks[keep++] = S.tasks[i];
    }
    S.ntasks = keep;
}

// ---------------------------------------------------------------- events

// There is no browser here. Events come from --event / --events, are queued
// in order, and are delivered when the program waits for them (`await next`)
// or, at the latest, when the program has finished.

static void queue_event(const char *spec) {
    const char *colon = strchr(spec, ':');
    S.events = vec_grow(S.events, &S.capevents, S.nevents + 1, sizeof *S.events);
    Event *e = &S.events[S.nevents++];
    if (colon) {
        e->type = mem_strndup(spec, (size_t)(colon - spec));
        e->key = mem_strdup(colon + 1);
    } else {
        e->type = mem_strdup(spec);
        e->key = NULL;
    }
}

static void load_events(const Options *opts) {
    for (size_t i = 0; i < opts->nevent_specs; i++)
        queue_event(opts->event_specs[i]);
    if (!opts->events_file) return;

    FILE *f = fopen(opts->events_file, "r");
    if (!f) {
        perror(opts->events_file);
        return;
    }
    char *line = NULL;
    size_t cap = 0;
    ssize_t got;
    while ((got = getline(&line, &cap, f)) != -1) {
        while (got > 0 && (line[got - 1] == '\n' || line[got - 1] == '\r'))
            line[--got] = '\0';
        if (got > 0 && line[0] != '#') queue_event(line);
    }
    free(line); // allocated by getline(), not by util.c
    fclose(f);
}

static Value *builtin_add_event_listener(Value **args, size_t nargs) {
    if (nargs < 2 || args[0]->type != V_STR || (args[1]->type != V_FUNC)) {
        diag_runtime("addEventListener needs an event name and a function");
    }
    S.listeners = vec_grow(S.listeners, &S.caplisteners, S.nlisteners + 1, sizeof *S.listeners);
    S.listeners[S.nlisteners++] = (Listener){mem_strdup(args[0]->as.str.data), args[1]};
    return v_undef();
}

static Value *builtin_request_animation_frame(Value **args, size_t nargs) {
    if (nargs < 1 || args[0]->type != V_FUNC) {
        diag_runtime("requestAnimationFrame needs a function");
    }
    S.frames = vec_grow(S.frames, &S.capframes, S.nframes + 1, sizeof *S.frames);
    S.frames[S.nframes++] = args[0];
    return v_undef();
}

// Delivers the next queued event to its listeners, then runs one animation
// frame. Returns false if there are no events left.
static bool dispatch_next_event(void) {
    if (S.next_event >= S.nevents) return false;
    Event ev = S.events[S.next_event++];

    Env *scope = env_new(NULL);
    env_declare(scope, "type", v_str(ev.type), true, true, 1);
    if (ev.key) env_declare(scope, "key", v_str(ev.key), true, true, 1);
    Value *arg = v_obj(scope, NULL);

    const size_t count = S.nlisteners; // listeners added meanwhile wait for the next event
    for (size_t i = 0; i < count; i++) {
        if (strcmp(S.listeners[i].type, ev.type) == 0) {
            call_value(S.listeners[i].fn, &arg, 1);
        }
    }

    const size_t nframes = S.nframes; // callbacks added during the frame wait for the next one
    for (size_t i = 0; i < nframes; i++)
        call_value(S.frames[i], NULL, 0);
    if (nframes > 0) {
        memmove(S.frames, S.frames + nframes, (S.nframes - nframes) * sizeof *S.frames);
        S.nframes -= nframes;
    }

    run_tasks_once();
    return true;
}

static bool changed_since(const Decl *d, long version) {
    return d->version != version; // events and async functions change it meanwhile
}

// `next x`: wait until x changes, delivering events (and giving async
// functions their turns) in the meantime.
static Value *wait_for_change(const Decl *d, const char *name) {
    const long seen = d->version;
    while (!changed_since(d, seen)) {
        if (dispatch_next_event()) continue;
        if (tasks_pending()) {
            run_tasks_once();
            continue;
        }
        diag_runtime("Nothing will ever change '%s': there are no more events", name);
    }
    return d->val;
}

// ---------------------------------------------------------------- keywords

static const char *const keyword_names[] = {
    "const",   "var", "if",       "else",     "when",    "return", "class",  "className", "delete",
    "reverse", "new", "function", "previous", "current", "next",   "export", "import"};
#define NKEYWORDS (sizeof keyword_names / sizeof *keyword_names)
static bool keyword_off[NKEYWORDS];

static int keyword_index(const char *name) {
    for (size_t i = 0; i < NKEYWORDS; i++) {
        if (strcmp(keyword_names[i], name) == 0) return (int)i;
    }
    return -1;
}

static void keyword_check(const char *kw) {
    if (!kw) return;
    int i = keyword_index(kw);
    if (i >= 0 && keyword_off[i]) diag_runtime("%s was deleted", kw);
}

// ---------------------------------------------------------------- words

static const struct {
    const char *name;
    double value;
} number_names[] = {
    {"zero", 0},     {"one", 1},      {"two", 2},        {"three", 3},     {"four", 4},
    {"five", 5},     {"six", 6},      {"seven", 7},      {"eight", 8},     {"nine", 9},
    {"ten", 10},     {"eleven", 11},  {"twelve", 12},    {"thirteen", 13}, {"fourteen", 14},
    {"fifteen", 15}, {"sixteen", 16}, {"seventeen", 17}, {"eighteen", 18}, {"nineteen", 19},
    {"twenty", 20},  {"thirty", 30},  {"forty", 40},     {"fifty", 50},    {"sixty", 60},
    {"seventy", 70}, {"eighty", 80},  {"ninety", 90},    {"hundred", 100}, {"thousand", 1000},
};

// What a word means when no variable has that name: a constant, a number
// (written out in digits or in English), or - failing all that - itself, as
// a string. This is why strings do not need quotes.
static Value *word_value(const char *w) {
    if (strcasecmp(w, "true") == 0) return v_tri(TRI_TRUE);
    if (strcasecmp(w, "false") == 0) return v_tri(TRI_FALSE);
    if (strcasecmp(w, "maybe") == 0) return v_tri(TRI_MAYBE);
    if (strcmp(w, "undefined") == 0) return v_undef();

    for (size_t i = 0; i < sizeof number_names / sizeof *number_names; i++) {
        if (strcasecmp(w, number_names[i].name) == 0) return v_num(number_names[i].value);
    }

    if (isdigit((unsigned char)w[0]) || w[0] == '.') {
        char *end = NULL;
        double d = strtod(w, &end);
        if (end != w && *end == '\0') return v_num(d);
    }
    return v_str(w);
}

// ---------------------------------------------------------------- helpers

static const char *decl_kind(const Decl *d) {
    if (d->can_reassign) return d->can_mutate ? "var var" : "var const";
    return d->can_mutate ? "const var" : "const const";
}

static void notify(Decl *d) {
    if (!d) return;
    d->version++; // edited in place (push, a[i] = x): `next` should notice too
    if (S.watch_depth > 8) return;
    Var *v = d->var;
    for (size_t i = 0; i < v->nwatchers; i++) {
        Watcher w = v->watchers[i];
        S.watch_depth++;
        if (value_truthy(eval(w.cond, w.env))) exec_block(w.body, w.env, true);
        S.watch_depth--;
    }
}

static Decl *root_decl(Node *t, Env *env) {
    while (t->kind == N_INDEX || t->kind == N_MEMBER)
        t = t->a;
    return t->kind == N_WORD ? env_lookup(env, t->text) : NULL;
}

static void require_mutable(const Decl *d) {
    if (d && !d->can_mutate) {
        diag_runtime("Cannot edit '%s': it is a %s", d->var->name, decl_kind(d));
    }
}

static Value *member_get(const Value *obj, const char *name) {
    if (obj->type == V_OBJ) {
        Decl *d = env_lookup_here(obj->as.obj.scope, name);
        return d ? d->val : v_undef();
    }
    if (strcmp(name, "length") == 0) {
        if (obj->type == V_ARR) return v_num((double)obj->as.arr.len);
        if (obj->type == V_STR) return v_num((double)str_length(obj));
    }
    return v_undef();
}

static void member_set(Value *obj, const char *name, Value *v) {
    if (obj->type != V_OBJ)
        diag_runtime("Cannot set '%s' on something that is not an object", name);
    Decl *d = env_lookup_here(obj->as.obj.scope, name);
    if (d) {
        decl_set_value(d, v);
    } else {
        env_declare(obj->as.obj.scope, name, v, true, true, 1);
    }
}

static bool is_date_now(const Node *c, Env *env) {
    return c->kind == N_CALL && c->a->kind == N_MEMBER && c->a->a->kind == N_WORD &&
           strcmp(c->a->a->text, "Date") == 0 && strcmp(c->a->text, "now") == 0 &&
           !env_lookup(env, "Date");
}

static Value *apply_binary(Op op, const Value *a, const Value *b) {
    double x = 0, y = 0;
    switch (op) {
    case OP_ADD:
        if (a->type == V_STR || b->type == V_STR || a->type == V_ARR || b->type == V_ARR) {
            StrBuf sb;
            sb_init(&sb);
            sb_puts(&sb, value_to_string(a));
            sb_puts(&sb, value_to_string(b));
            Value *joined = v_strn(sb.data, sb.len);
            sb_free(&sb);
            return joined;
        }
        if (value_to_number(a, &x) && value_to_number(b, &y)) return v_num(x + y);
        return v_undef();
    case OP_SUB:
    case OP_MUL:
    case OP_DIV:
    case OP_POW:
    case OP_MOD:
        if (!value_to_number(a, &x) || !value_to_number(b, &y)) return v_undef();
        if (op == OP_SUB) return v_num(x - y);
        if (op == OP_MUL) return v_num(x * y);
        if (op == OP_POW) return v_num(pow(x, y));
        if (y == 0) return v_undef(); // division by zero is undefined
        return v_num(op == OP_DIV ? x / y : fmod(x, y));
    case OP_LT:
    case OP_GT:
    case OP_LE:
    case OP_GE: {
        int cmp;
        if (value_to_number(a, &x) && value_to_number(b, &y)) {
            cmp = x < y ? -1 : (x > y ? 1 : 0);
        } else {
            cmp = strcmp(value_to_string(a), value_to_string(b));
        }
        if (op == OP_LT) return v_bool(cmp < 0);
        if (op == OP_GT) return v_bool(cmp > 0);
        if (op == OP_LE) return v_bool(cmp <= 0);
        return v_bool(cmp >= 0);
    }
    case OP_EQ1:
        return v_bool(value_equals(1, a, b));
    case OP_EQ2:
        return v_bool(value_equals(2, a, b));
    case OP_EQ3:
        return v_bool(value_equals(3, a, b));
    default:
        diag_runtime("unsupported operator");
    }
}

// `====` compares identity: two literals are identical when they are equal,
// two variables are identical when they are the same variable, and a
// literal is never identical to a variable.
static bool classify(const Node *x, Env *env, Decl **decl) {
    *decl = NULL;
    if (x->kind == N_STR) return true;
    if (x->kind == N_WORD) {
        *decl = env_lookup(env, x->text);
        return true;
    }
    return false;
}

static Value *eval_identical(Node *n, Env *env) {
    Decl *da, *db;
    bool ca = classify(n->a, env, &da);
    bool cb = classify(n->b, env, &db);
    const Value *a = eval(n->a, env);
    const Value *b = eval(n->b, env);
    if (ca && cb) {
        if (da && db && da != db) { // two variables: identical if they hold the very same object
            const bool shared =
                a == b && (a->type == V_ARR || a->type == V_OBJ || a->type == V_FUNC ||
                           a->type == V_CLASS || a->type == V_SIGNAL);
            return v_bool(shared);
        }
        if (da || db) return v_bool(da == db);
        return v_bool(value_equals(3, a, b));
    }
    bool ref = a->type == V_ARR || a->type == V_OBJ || a->type == V_FUNC || a->type == V_CLASS;
    return v_bool(ref && a == b);
}

// String is just Char[], and Int is just Digit[].
static const char *type_name(Node *x, Env *env, char *buf, size_t size) {
    static const char *const names[] = {"String", "Int", "Int9", "Int99", "Char", "Digit", "Float"};
    if (x->kind == N_INDEX && !x->b && x->a->kind == N_WORD) {
        snprintf(buf, size, "%s[]", x->a->text);
        return buf;
    }
    if (x->kind == N_WORD && !env_lookup(env, x->text)) {
        for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
            if (strcmp(x->text, names[i]) != 0) continue;
            if (i == 0) return "Char[]";
            if (i == 1) return "Digit[]";
            return x->text;
        }
    }
    return NULL;
}

static Value *eval_type_equality(Node *n, Env *env) {
    char b1[64], b2[64];
    const char *x = type_name(n->a, env, b1, sizeof b1);
    const char *y = type_name(n->b, env, b2, sizeof b2);
    if (!x || !y) return NULL;
    return v_bool(strcmp(x, y) == 0);
}

// ---------------------------------------------------------------- targets

static void store_target(Node *t, Value *v, Env *env, bool reassign) {
    v = value_copy_prim(v);
    switch (t->kind) {
    case N_WORD: {
        Decl *d = env_lookup(env, t->text);
        if (!d) diag_runtime("'%s' is not a variable", t->text);
        if (reassign ? !d->can_reassign : !d->can_mutate) {
            diag_runtime("Cannot %s '%s': it is a %s", reassign ? "re-assign" : "edit", t->text,
                         decl_kind(d));
        }
        check_regex(d->type_regex, t->text, v);
        check_semantic_name(t->text, v);
        decl_set_value(d, v);
        S.last = v;
        notify(d);
        return;
    }
    case N_INDEX:
    case N_MEMBER: {
        if (t->kind == N_INDEX && !t->b) diag_runtime("Cannot assign to a type");
        Decl *root = root_decl(t, env);
        require_mutable(root);
        Value *c = eval(t->a, env);
        if (t->kind == N_MEMBER) {
            member_set(c, t->text, v);
        } else {
            const Value *k = eval(t->b, env);
            if (c->type == V_ARR) {
                double key;
                if (!value_to_number(k, &key)) diag_runtime("Array indexes must be numbers");
                arr_set(c, key, v);
            } else if (c->type == V_OBJ) {
                member_set(c, value_to_string(k), v);
            } else {
                diag_runtime("This value cannot be edited by index");
            }
        }
        S.last = v;
        notify(root);
        return;
    }
    default:
        diag_runtime("Cannot assign to this expression");
    }
}

static void exec_assign(Node *n, Env *env) {
    Node *t = n->a;
    Value *rhs = eval(n->b, env);

    if (is_date_now(t, env)) {
        const Value *cur = v_num(floor(wall_ms() + S.date_offset_ms));
        Value *next = n->op == OP_SET ? rhs : apply_binary(n->op, cur, rhs);
        double ms;
        if (!value_to_number(next, &ms)) diag_runtime("Date.now() needs a number");
        S.date_offset_ms = ms - wall_ms();
        S.last = next;
        return;
    }
    if (t->kind == N_CALL) diag_runtime("Cannot assign to a function call");

    if (n->op == OP_SET) {
        if (t->kind == N_WORD && !env_lookup(env, t->text)) {
            // Not a variable, so this was an equality test all along.
            S.last = v_bool(value_equals(1, eval(t, env), rhs));
            return;
        }
        store_target(t, rhs, env, true);
        return;
    }
    store_target(t, apply_binary(n->op, eval(t, env), rhs), env, false);
}

// ---------------------------------------------------------------- calls

static Value **eval_args(Node *n, Env *env) {
    size_t argc = n->n;
    Value **args = argc ? mem_alloc(argc * sizeof *args) : NULL;
    for (size_t i = 0; i < argc; i++)
        args[i] = eval(n->list[i], env);
    return args;
}

static Value *call_method(Value *obj, const char *name, Value **args, size_t argc, Decl *root) {
    if (strcmp(name, "push") == 0) {
        require_mutable(root);
        for (size_t i = 0; i < argc; i++) {
            if (obj->type == V_ARR) {
                arr_push(obj, value_copy_prim(args[i]));
            } else {
                const char *s = value_to_string(args[i]);
                str_append(obj, s, strlen(s));
            }
        }
        notify(root);
        return v_num(obj->type == V_ARR ? (double)obj->as.arr.len : (double)str_length(obj));
    }
    if (strcmp(name, "pop") == 0) {
        require_mutable(root);
        Value *r = obj->type == V_ARR ? arr_pop(obj) : str_pop(obj);
        notify(root);
        return r;
    }
    diag_runtime("There is no method '%s'", name);
}

static Value *eval_call(Node *n, Env *env) {
    diag_set_location(S.unit, n->line);
    Node *callee = n->a;
    Value **args;

    if (callee->kind == N_MEMBER) {
        if (is_date_now(n, env)) return v_num(floor(wall_ms() + S.date_offset_ms));
        Value *obj = eval(callee->a, env);
        args = eval_args(n, env);
        Value *result;
        if (obj->type == V_ARR || obj->type == V_STR) {
            result = call_method(obj, callee->text, args, n->n, root_decl(callee->a, env));
        } else {
            result = call_value(member_get(obj, callee->text), args, n->n);
        }
        mem_free(args);
        return result;
    }

    Value *f = eval(callee, env);
    args = eval_args(n, env);
    Value *result = call_value(f, args, n->n);
    mem_free(args);
    return result;
}

static void sleep_seconds(double s) {
    if (s <= 0) return;
    if (s > 3600) s = 3600; // never sleep for more than an hour
    struct timespec ts = {(time_t)s, (long)((s - floor(s)) * 1e9)};
    nanosleep(&ts, NULL);
}

static Value *call_value(Value *f, Value **args, size_t nargs) {
    if (f->type == V_BUILTIN) return f->as.builtin(args, nargs);
    if (f->type == V_SIGNAL) {
        // One function both sets (with an argument) and gets (without).
        if (nargs > 0) f->as.sig.val = value_copy_prim(args[0]);
        return f->as.sig.val;
    }
    if (f->type == V_STR) { // an undefined name evaluates to itself
        diag_runtime("'%s' is not a function (it is not defined, or it is defined further down)",
                     f->as.str.data);
    }
    if (f->type != V_FUNC) diag_runtime("%s is not a function", value_repr(f));

    if (++S.depth > DEPTH_LIMIT) diag_runtime("Too many nested calls");
    Node *decl = f->as.fn.decl;
    Env *fenv = env_new(f->as.fn.closure);
    for (size_t i = 0; i < decl->n; i++) {
        Value *arg = i < nargs ? value_copy_prim(args[i]) : v_undef();
        env_declare(fenv, decl->list[i]->text, arg, true, true, 1);
    }

    if (decl->is_async) {
        spawn_task(decl, fenv);
        S.depth--;
        return v_undef();
    }

    const bool tariff = f->as.fn.tariff && !S.no_tariff;
    const double t0 = now_seconds();
    if (tariff) S.tariff++;

    Value *result;
    if (decl->expr_body) {
        result = eval(decl->a, fenv);
    } else {
        S.returning = false;
        hoist(decl->a, fenv);
        exec_block(decl->a, fenv, false);
        result = S.returning ? S.retval : v_undef();
        S.returning = false;
        S.retval = NULL;
    }

    if (tariff) {
        S.tariff--;
        sleep_seconds((now_seconds() - t0) * 0.25); // imports run 25% slower
    }
    S.depth--;
    return result;
}

// ---------------------------------------------------------------- expressions

static Value *eval_index(Node *n, Env *env) {
    if (!n->b) { // `Char[]`: the name of an array type
        StrBuf sb;
        sb_init(&sb);
        sb_puts(&sb, n->a->kind == N_WORD ? n->a->text : "?");
        sb_puts(&sb, "[]");
        Value *name = v_strn(sb.data, sb.len);
        sb_free(&sb);
        return name;
    }
    const Value *c = eval(n->a, env);
    const Value *k = eval(n->b, env);
    double key;
    switch (c->type) {
    case V_ARR: {
        if (!value_to_number(k, &key)) return v_undef();
        Value *v = arr_get(c, key);
        return v ? v : v_undef();
    }
    case V_STR: {
        if (!value_to_number(k, &key)) return v_undef();
        const double pos = key + 1; // strings start at -1 too
        if (pos < 0 || pos >= (double)c->as.str.len || pos != floor(pos)) return v_undef();
        Value *ch = str_char_at(c, (size_t)pos);
        return ch ? ch : v_undef();
    }
    case V_OBJ:
        return member_get(c, value_to_string(k));
    default:
        return v_undef();
    }
}

static Value *eval_new(Node *n, Env *env) {
    keyword_check(n->kw);
    diag_set_location(S.unit, n->line);
    Decl *d = env_lookup(env, n->text);
    if (!d) diag_runtime("'%s' is not defined", n->text);
    Value *class_value = d->val;
    if (class_value->type != V_CLASS) diag_runtime("'%s' is not a class", n->text);
    Class *cls = &class_value->as.cls;
    if (cls->instantiated) diag_runtime("Can't have more than one '%s' instance!", cls->name);
    cls->instantiated = true;

    Env *scope = env_new(cls->closure);
    exec_block(cls->decl->a, scope, false);
    return v_obj(scope, class_value);
}

static Value *eval_incdec(Node *n, Env *env) {
    Node *t = n->a;
    if (t->kind == N_WORD && !env_lookup(env, t->text)) {
        diag_runtime("'%s' is not a variable", t->text);
    }
    Value *old = eval(t, env);
    double x;
    if (!value_to_number(old, &x)) diag_runtime("Only numbers can be incremented");
    Value *next = v_num(n->op == OP_INC ? x + 1 : x - 1);
    store_target(t, next, env, false);
    return old;
}

// Wraps eval_node() so that absurdly deep expressions are an error and not a crash.
static Value *eval(Node *n, Env *env) {
    if (++S.eval_depth > EVAL_DEPTH_LIMIT) diag_runtime("This expression is too deeply nested");
    Value *v = eval_node(n, env);
    S.eval_depth--;
    gc_note_value(v); // a result must outlive the statements that produced it
    return v;
}

// DBX escapes what it inserts, like JSX: text and attribute values cannot
// inject markup. The exceptions are results of other DBX elements (strings
// marked `markup`) and arrays of them, which are what you nest.
static void html_escape_into(StrBuf *sb, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        switch (s[i]) {
        case '&':
            sb_puts(sb, "&amp;");
            break;
        case '<':
            sb_puts(sb, "&lt;");
            break;
        case '>':
            sb_puts(sb, "&gt;");
            break;
        case '"':
            sb_puts(sb, "&quot;");
            break;
        case '\'':
            sb_puts(sb, "&#39;");
            break;
        default:
            sb_putc(sb, s[i]);
        }
    }
}

static void dbx_value_into(StrBuf *sb, Value *v, bool attribute) {
    if (!attribute && v->type == V_ARR) {
        for (size_t i = 0; i < v->as.arr.len; i++)
            dbx_value_into(sb, v->as.arr.vals[i], false);
        return;
    }
    if (!attribute && v->type == V_STR && v->as.str.markup) {
        sb_append(sb, v->as.str.data, v->as.str.len);
        return;
    }
    const char *text = value_to_string(v);
    html_escape_into(sb, text, strlen(text));
}

static Value *eval_node(Node *n, Env *env) {
    switch (n->kind) {
    case N_WORD: {
        Decl *d = env_lookup(env, n->text);
        return d ? d->val : word_value(n->text);
    }
    case N_STR:
        return v_str(n->text);
    case N_INTERP: {
        StrBuf sb;
        sb_init(&sb);
        for (size_t i = 0; i < n->n; i++) {
            Node *part = n->list[i];
            if (part->kind == N_STR) {
                sb_puts(&sb, part->text);
            } else {
                sb_puts(&sb, value_to_string(eval(part, env)));
            }
        }
        Value *text = v_strn(sb.data, sb.len);
        text->as.str.markup = n->is_dbx;
        sb_free(&sb);
        return text;
    }
    case N_ARRAY: {
        Value *a = v_arr();
        for (size_t i = 0; i < n->n; i++)
            arr_push(a, value_copy_prim(eval(n->list[i], env)));
        return a;
    }
    case N_OBJECT: {
        Env *scope = env_new(NULL);
        for (size_t i = 0; i + 1 < n->n; i += 2) {
            Value *v = value_copy_prim(eval(n->list[i + 1], env));
            env_declare(scope, n->list[i]->text, v, true, true, 1);
        }
        return v_obj(scope, NULL);
    }
    case N_UNARY: {
        Value *v = eval(n->a, env);
        if (n->op == OP_NOT) {
            if (v->type == V_BOOL && v->as.tri == TRI_MAYBE) return v;
            return v_bool(!value_truthy(v));
        }
        double x;
        if (!value_to_number(v, &x)) return v_undef();
        return v_num(-x);
    }
    case N_LAMBDA:
        return v_func(n, env, false);
    case N_HTML: {
        StrBuf sb;
        sb_init(&sb);
        dbx_value_into(&sb, eval(n->a, env), n->is_attr);
        Value *escaped = v_strn(sb.data, sb.len);
        sb_free(&sb);
        return escaped;
    }
    case S_ASSIGN: // the body of `(e) => x = e`
        S.last = NULL;
        exec_assign(n, env);
        return S.last ? S.last : v_undef();
    case N_BINARY:
        if (n->op >= OP_EQ1 && n->op <= OP_EQ3) {
            Value *types = eval_type_equality(n, env);
            if (types) return types;
        }
        if (n->op == OP_EQ4) return eval_identical(n, env);
        return apply_binary(n->op, eval(n->a, env), eval(n->b, env));
    case N_CALL:
        return eval_call(n, env);
    case N_INDEX:
        return eval_index(n, env);
    case N_MEMBER:
        return member_get(eval(n->a, env), n->text);
    case N_NEW:
        return eval_new(n, env);
    case N_PREV: {
        keyword_check(n->kw);
        Decl *d = env_lookup(env, n->a->text);
        if (!d) diag_runtime("'%s' is not a variable", n->a->text);
        if (strcmp(n->text, "current") == 0) return d->val;
        if (strcmp(n->text, "next") == 0) return wait_for_change(d, n->a->text);
        return d->nhist ? d->hist[d->nhist - 1] : v_undef();
    }
    case N_POSTFIX:
        return eval_incdec(n, env);
    default:
        diag_runtime("This is not an expression");
    }
}

// ---------------------------------------------------------------- statements

static void collect_watched(Node *n, Env *env, Node *cond, Node *body, int *count) {
    if (!n) return;
    if (n->kind == N_WORD) {
        Var *v = env_find_var(env, n->text);
        if (v) {
            var_add_watcher(v, cond, body, env);
            (*count)++;
        }
    }
    collect_watched(n->a, env, cond, body, count);
    collect_watched(n->b, env, cond, body, count);
    for (size_t i = 0; i < n->n; i++)
        collect_watched(n->list[i], env, cond, body, count);
}

// Takes a value apart into the names of a pattern. Every part of a signal
// is the signal itself, so you can split it as much as you like.
static void bind_pattern(Node *pat, Value *v, Env *target, const Node *decl) {
    if (pat->kind == N_WORD) {
        env_declare(target, pat->text, value_copy_prim(v), decl->can_reassign, decl->can_mutate,
                    decl->priority);
        return;
    }
    for (size_t i = 0; i < pat->n; i++) {
        Value *part = v_undef();
        if (v->type == V_SIGNAL) {
            part = v;
        } else if (v->type == V_ARR) {
            Value *e = arr_get(v, (double)i - 1); // arrays start at -1
            if (e) part = e;
        }
        bind_pattern(pat->list[i], part, target, decl);
    }
}

// Semantic naming: sName holds a string, iAge an integer, fScore a number and
// bHappy a boolean (optionally after g_). A value that does not fit gets a
// warning on stderr; the program still runs.
static void check_semantic_name(const char *name, const Value *v) {
    if (strncmp(name, "g_", 2) == 0) name += 2;
    const char kind = name[0];
    if (!strchr("sifb", kind) || kind == '\0' || !isupper((unsigned char)name[1])) return;

    const char *expected = NULL;
    switch (kind) {
    case 's':
        if (v->type != V_STR) expected = "a string";
        break;
    case 'i':
        if (v->type != V_NUM || v->as.num != floor(v->as.num)) expected = "an integer";
        break;
    case 'f':
        if (v->type != V_NUM) expected = "a number";
        break;
    default: // 'b'
        if (v->type != V_BOOL) expected = "a boolean";
        break;
    }
    if (expected) {
        diag_warn_here("'%s' is named like %s but holds %s", name, expected, value_repr(v));
    }
}

// RegExp<...> types narrow string values: the whole string must match.
static void check_regex(const char *pattern, const char *name, const Value *v) {
    if (!pattern || v->type != V_STR) return;
    char why[100];
    Rx *re = rx_compile(pattern, why, sizeof why);
    if (!re) diag_runtime("Invalid regular expression in the type of '%s': %s", name, why);
    int matched = rx_matches(re, v->as.str.data);
    rx_free(re);
    if (matched < 0) {
        diag_runtime("The regular expression in the type of '%s' is too complex to check", name);
    }
    if (matched == 0) diag_runtime("%s does not match the type of '%s'", value_repr(v), name);
}

static void exec_decl(Node *n, Env *env) {
    Decl *hoisted = env_take_hoisted(env, n->text ? n->text : "", n);
    if (hoisted) {
        // A negative lifetime: the variable already existed before this line
        // and disappears now that it has been created.
        hoisted->expired = true;
        return;
    }
    Value *v = value_copy_prim(eval(n->a, env));
    S.last = v;
    if (n->b) {
        bind_pattern(n->b, v, env, n);
        return;
    }
    if (!n->text) return; // (a declaration has either a name or a pattern)
    check_regex(n->text2, n->text, v);
    check_semantic_name(n->text, v);

    // const const const and g_names are global.
    const bool global = n->eternal || strncmp(n->text, "g_", 2) == 0;
    Env *target = global ? S.root : env;

    const Decl *old = target == S.root ? env_lookup_here(S.root, n->text) : NULL;
    if (old && old->eternal) {
        if (n->eternal && value_equals(3, old->val, v)) return; // same again: fine
        diag_runtime("'%s' is a const const const and can never change", n->text);
    }

    Decl *d = env_declare(target, n->text, v, n->can_reassign, n->can_mutate, n->priority);
    d->eternal = n->eternal;
    d->type_regex = n->text2;

    if (n->life_kind == LIFE_LINES && n->life_val >= 0) {
        d->has_step_expiry = true;
        // A lifetime of 1e30 lines is just "for ever"; do not overflow a long.
        const double lines = n->life_val < 1e12 ? n->life_val : 1e12;
        d->expire_step = S.step + (long)lines;
    } else if (n->life_kind == LIFE_SECONDS) {
        d->has_time_expiry = true;
        d->expire_time = now_seconds() + n->life_val;
    }
    if (n->eternal || n->life_kind == LIFE_FOREVER) {
        persist_store(n->text, v, n->can_reassign, n->can_mutate, n->eternal, n->priority);
    }
}

static bool unit_matches(const char *target, const char *unit) {
    if (strcmp(target, unit) == 0) return true;
    const char *a = strrchr(target, '/');
    const char *b = strrchr(unit, '/');
    return strcmp(a ? a + 1 : target, b ? b + 1 : unit) == 0;
}

static void exec_export(Node *n, Env *env) {
    Decl *d = env_lookup(env, n->text);
    if (!d) diag_runtime("Cannot export '%s': it is not a variable", n->text);
    const Export entry = {n->text2, n->text, d->val};
    S.exports = vec_grow(S.exports, &S.capexports, S.nexports + 1, sizeof *S.exports);
    S.exports[S.nexports++] = entry;
}

static void exec_import(Node *n, Env *env) {
    for (size_t i = S.nexports; i-- > 0;) {
        Export *e = &S.exports[i];
        if (strcmp(e->name, n->text) != 0 || !unit_matches(e->target, S.unit)) continue;
        Value *v = e->val;
        if (v->type == V_FUNC) {
            // The tariff: imported code runs slower and loses lines.
            v = v_func(v->as.fn.decl, v->as.fn.closure, true);
        }
        env_declare(env, n->text, v, false, false, n->priority);
        S.last = v;
        return;
    }
    diag_runtime("Nothing called '%s' was exported to %s", n->text, S.unit);
}

static void exec_body(Node *blk, Env *env) {
    exec_block(blk, env, true);
}

// Everything the program can still reach, for the garbage collector. (What the
// running statements are using is kept alive separately, see gc.h.)
static void mark_roots(void) {
    gc_mark_env(S.root);
    gc_mark_env(S.unit_env);
    gc_mark_value(S.retval);
    gc_mark_value(S.last);
    for (size_t i = 0; i < S.ntasks; i++)
        gc_mark_env(S.tasks[i].env);
    for (size_t i = 0; i < S.nlisteners; i++)
        gc_mark_value(S.listeners[i].fn);
    for (size_t i = 0; i < S.nframes; i++)
        gc_mark_value(S.frames[i]);
    for (size_t i = 0; i < S.nexports; i++)
        gc_mark_value(S.exports[i].val);
}

static void exec(Node *n, Env *env) {
    if (++S.step > STEP_LIMIT) diag_runtime("Program ran for too long");
    if (gc_wanted()) gc_collect(mark_roots);
    const size_t frame = gc_frame_begin();
    env_set_step(S.step);
    diag_set_location(S.unit, n->line);
    keyword_check(n->kw);
    S.last = NULL;

    switch (n->kind) {
    case S_DECL:
        exec_decl(n, env);
        break;
    case S_FUNC: {
        Value *f = v_func(n, env, false);
        env_declare(env, n->text, f, false, false, n->priority);
        S.last = f;
        break;
    }
    case S_CLASS: {
        Value *c = v_class(n->text, n, env);
        env_declare(env, n->text, c, false, false, n->priority);
        S.last = c;
        break;
    }
    case S_IF:
        if (value_truthy(eval(n->a, env))) {
            exec_body(n->b, env);
        } else if (n->c) {
            if (n->c->kind == S_IF) {
                exec(n->c, env);
            } else {
                exec_body(n->c, env);
            }
        }
        break;
    case S_WHEN: {
        int count = 0;
        collect_watched(n->a, env, n->a, n->b, &count);
        if (count == 0) diag_runtime("'when' needs a variable to watch");
        break;
    }
    case S_RETURN:
        S.retval = n->a ? eval(n->a, env) : v_undef();
        S.returning = true;
        break;
    case S_DELETE:
        if (n->text) {
            int i = keyword_index(n->text);
            if (i >= 0) keyword_off[i] = true;
        } else {
            const Value *v = eval(n->a, env);
            if (!value_is_primitive(v)) diag_runtime("Only primitive values can be deleted");
            value_mark_deleted(v);
        }
        break;
    case S_REVERSE:
        S.reverse_req = true;
        break;
    case S_BLOCK:
        exec_block(n, env, true);
        break;
    case S_EXPR:
        S.last = eval(n->a, env);
        break;
    case S_ASSIGN:
        exec_assign(n, env);
        break;
    case S_EXPORT:
        exec_export(n, env);
        break;
    case S_IMPORT:
        exec_import(n, env);
        break;
    default:
        diag_runtime("This is not a statement");
    }

    if (n->debug) {
        const char *shown = S.last ? value_repr(S.last) : mem_strdup("(no value)");
        fflush(stdout);
        fprintf(stderr, "[debug] %s:%d: %.*s => %s\n", S.unit, n->line, (int)n->srclen,
                n->src ? n->src : "", shown);
    }
    gc_frame_end(frame);
}

static void exec_block(Node *blk, Env *env, bool new_scope) {
    Env *e = new_scope ? env_new(env) : env;
    long i = 0;
    int dir = 1;
    const long n = (long)blk->n;

    while (i >= 0 && i < n) {
        if (S.tariff > 0 && rand() % 4 == 0) {
            i += dir; // tariffed code loses lines
            continue;
        }
        exec(blk->list[i], e);
        if (S.returning) return;
        if (S.reverse_req) {
            S.reverse_req = false;
            dir = -dir;
        }
        if (blk == S.main_block) run_tasks_once(); // async functions take turns with us
        i += dir;
    }
}

// Variables with a negative lifetime exist before the line that creates them.
static void hoist(Node *block, Env *env) {
    for (size_t i = 0; i < block->n; i++) {
        Node *s = block->list[i];
        if (s->kind == S_DECL && s->life_kind == LIFE_LINES && s->life_val < 0) {
            diag_set_location(S.unit, s->line);
            Value *v = value_copy_prim(eval(s->a, env));
            Decl *d = env_declare(env, s->text, v, s->can_reassign, s->can_mutate, s->priority);
            d->hoist_node = s;
        }
    }
}

// The `use` function makes a signal.
static Value *builtin_use(Value **args, size_t nargs) {
    return v_signal(nargs > 0 ? value_copy_prim(args[0]) : v_undef());
}

static const char *state_path_for(const Options *opts) {
    if (opts->no_persist) return NULL;
    if (opts->state_path) return opts->state_path;
    const char *env = getenv("GOM_STATE_FILE");
    if (env && *env) return env;
    const char *home = getenv("HOME");
    if (!home || !*home) return NULL;
    size_t len = strlen(home) + 32;
    char *path = mem_alloc(len);
    snprintf(path, len, "%s/.gulfofmexico_state", home);
    return path;
}

void interp_init(const Options *opts) {
    memset(&S, 0, sizeof S);
    memset(keyword_off, 0, sizeof keyword_off);
    S.no_tariff = opts->no_tariff;
    S.unit = "<init>";
    gc_set_stress(opts->gc_stress);
    srand(opts->has_seed ? opts->seed : (unsigned)time(NULL));
    S.root = env_new(NULL);
    builtins_install(S.root);
    env_declare(S.root, "use", v_builtin(builtin_use), false, false, 0);
    env_declare(S.root, "addEventListener", v_builtin(builtin_add_event_listener), false, false, 0);
    env_declare(S.root, "requestAnimationFrame", v_builtin(builtin_request_animation_frame), false,
                false, 0);
    load_events(opts);

    persist_init(state_path_for(opts));
    persist_load(S.root);
    S.ready = true;
}

void interp_run_unit(const char *unit_name, Node *program) {
    S.unit = unit_name;
    S.returning = false;
    S.reverse_req = false;
    S.main_block = program;
    Env *env = env_new(S.root);
    S.unit_env = env;
    hoist(program, env);
    exec_block(program, env, false);
    while (tasks_pending())
        run_tasks_once(); // let async functions finish
    S.main_block = NULL;
}

void interp_finish(void) {
    // The page stays open: deliver whatever events are left, and let async
    // functions finish.
    while (dispatch_next_event()) {
    }
    while (tasks_pending())
        run_tasks_once();
}

bool interp_shutdown(void) {
    return !S.ready || persist_flush();
}
