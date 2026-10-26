// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "gc.h"

#include "util.h"

#define GC_MIN_THRESHOLD 20000 // objects that may exist before the first collection

enum { K_VALUE, K_ENV, K_RAW };

typedef struct {
    void *p;
    unsigned char kind;
} Ref;

static Ref *objs; // every Value and Env that exists
static size_t nobjs, capobjs;
static Ref *temps; // things kept alive by the statements that are running
static size_t ntemps, captemps;
static Ref *gray; // marked, but their children are not marked yet
static size_t ngray, capgray;
static size_t threshold = GC_MIN_THRESHOLD;
static bool stress = false;

static void push(Ref **arr, size_t *n, size_t *cap, void *p, unsigned char kind) {
    *arr = vec_grow(*arr, cap, *n + 1, sizeof **arr);
    (*arr)[(*n)++] = (Ref){p, kind};
}

void gc_track_value(Value *v) {
    push(&objs, &nobjs, &capobjs, v, K_VALUE);
    push(&temps, &ntemps, &captemps, v, K_VALUE);
}

void gc_track_env(Env *e) {
    push(&objs, &nobjs, &capobjs, e, K_ENV);
    push(&temps, &ntemps, &captemps, e, K_ENV);
}

void gc_note_value(Value *v) {
    if (v && v->type != V_UNDEF) push(&temps, &ntemps, &captemps, v, K_VALUE);
}

char *gc_scratch(char *buf) {
    push(&temps, &ntemps, &captemps, buf, K_RAW);
    return buf;
}

size_t gc_frame_begin(void) {
    return ntemps;
}

void gc_frame_end(size_t mark) {
    while (ntemps > mark) {
        Ref r = temps[--ntemps];
        if (r.kind == K_RAW) mem_free(r.p);
    }
}

void gc_mark_value(Value *v) {
    if (!v || v->type == V_UNDEF || v->gc_mark) return;
    v->gc_mark = true;
    push(&gray, &ngray, &capgray, v, K_VALUE);
}

void gc_mark_env(Env *e) {
    if (!e || e->gc_mark) return;
    e->gc_mark = true;
    push(&gray, &ngray, &capgray, e, K_ENV);
}

static void scan_value(Value *v) {
    switch (v->type) {
    case V_ARR:
        for (size_t i = 0; i < v->as.arr.len; i++)
            gc_mark_value(v->as.arr.vals[i]);
        break;
    case V_OBJ:
        gc_mark_env(v->as.obj.scope);
        gc_mark_value(v->as.obj.cls);
        break;
    case V_FUNC:
        gc_mark_env(v->as.fn.closure);
        break;
    case V_CLASS:
        gc_mark_env(v->as.cls.closure);
        break;
    case V_SIGNAL:
        gc_mark_value(v->as.sig.val);
        break;
    default:
        break;
    }
}

static void scan_env(Env *e) {
    gc_mark_env(e->parent);
    for (size_t i = 0; i < e->nvars; i++) {
        const Var *var = e->vars[i];
        for (size_t j = 0; j < var->ndecls; j++) {
            const Decl *d = var->decls[j];
            gc_mark_value(d->val);
            for (size_t k = 0; k < d->nhist; k++)
                gc_mark_value(d->hist[k]);
        }
        for (size_t j = 0; j < var->nwatchers; j++)
            gc_mark_env(var->watchers[j].env);
    }
}

static void drain(void) {
    while (ngray > 0) {
        Ref r = gray[--ngray];
        if (r.kind == K_VALUE) {
            scan_value(r.p);
        } else {
            scan_env(r.p);
        }
    }
}

static void sweep(void) {
    size_t keep = 0;
    for (size_t i = 0; i < nobjs; i++) {
        Ref r = objs[i];
        bool *mark = r.kind == K_VALUE ? &((Value *)r.p)->gc_mark : &((Env *)r.p)->gc_mark;
        if (*mark) {
            *mark = false;
            objs[keep++] = r;
        } else if (r.kind == K_VALUE) {
            value_destroy(r.p);
        } else {
            env_destroy(r.p);
        }
    }
    nobjs = keep;
}

bool gc_wanted(void) {
    return stress || nobjs >= threshold;
}

void gc_collect(GcRootsFn mark_roots) {
    mark_roots();
    for (size_t i = 0; i < ntemps; i++) {
        if (temps[i].kind == K_VALUE) gc_mark_value(temps[i].p);
        if (temps[i].kind == K_ENV) gc_mark_env(temps[i].p);
    }
    drain();
    sweep();
    threshold = nobjs * 2 > GC_MIN_THRESHOLD ? nobjs * 2 : GC_MIN_THRESHOLD;
}

void gc_set_stress(bool on) {
    stress = on;
}
