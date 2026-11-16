// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "persist.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

enum { FLAG_REASSIGN = 1, FLAG_MUTATE = 2, FLAG_ETERNAL = 4 };

typedef struct {
    char *name;
    char type; // 'n' number, 's' string, 'b' boolean
    char *text;
    unsigned flags;
    int priority;
} Entry;

static char *state_path = NULL;
static Entry *entries = NULL;
static size_t nentries = 0;
static size_t capentries = 0;
static bool dirty = false;

void persist_init(const char *path) {
    state_path = path ? mem_strdup(path) : NULL;
}

static char *escape(const char *s) {
    StrBuf sb;
    sb_init(&sb);
    for (; *s; s++) {
        switch (*s) {
        case '\\':
            sb_puts(&sb, "\\\\");
            break;
        case '\t':
            sb_puts(&sb, "\\t");
            break;
        case '\n':
            sb_puts(&sb, "\\n");
            break;
        case '\r':
            sb_puts(&sb, "\\r");
            break;
        default:
            sb_putc(&sb, *s);
        }
    }
    return sb.data;
}

static char *unescape(const char *s) {
    StrBuf sb;
    sb_init(&sb);
    for (; *s; s++) {
        if (*s == '\\' && s[1]) {
            s++;
            sb_putc(&sb, *s == 't' ? '\t' : (*s == 'n' ? '\n' : (*s == 'r' ? '\r' : *s)));
        } else {
            sb_putc(&sb, *s);
        }
    }
    return sb.data;
}

static void put_entry(const char *name, char type, const char *text, unsigned flags, int priority) {
    for (size_t i = 0; i < nentries; i++) {
        if (strcmp(entries[i].name, name) == 0) {
            entries[i].type = type;
            entries[i].text = mem_strdup(text);
            entries[i].flags = flags;
            entries[i].priority = priority;
            return;
        }
    }
    entries = vec_grow(entries, &capentries, nentries + 1, sizeof *entries);
    entries[nentries++] = (Entry){mem_strdup(name), type, mem_strdup(text), flags, priority};
}

void persist_store(const char *name, const Value *v, bool can_reassign, bool can_mutate,
                   bool eternal, int priority) {
    if (!state_path) return;

    char type;
    if (v->type == V_NUM) {
        type = 'n';
    } else if (v->type == V_STR) {
        type = 's';
    } else if (v->type == V_BOOL) {
        type = 'b';
    } else {
        fprintf(stderr,
                "warning: '%s' cannot be kept between runs (only numbers, strings and "
                "booleans can)\n",
                name);
        return;
    }
    unsigned flags = (can_reassign ? FLAG_REASSIGN : 0) | (can_mutate ? FLAG_MUTATE : 0) |
                     (eternal ? FLAG_ETERNAL : 0);
    char number[40];
    const char *text = value_to_string(v);
    if (type == 'n') { // 17 digits are enough to get the same double back
        snprintf(number, sizeof number, "%.17g", v->as.num);
        text = number;
    }
    put_entry(name, type, text, flags, priority);
    dirty = true;
}

void persist_load(Env *root) {
    if (!state_path) return;
    FILE *f = fopen(state_path, "r");
    if (!f) return; // no state yet

    char *line = NULL;
    size_t cap = 0;
    ssize_t got;
    while ((got = getline(&line, &cap, f)) != -1) {
        if (got > 0 && line[got - 1] == '\n') line[got - 1] = '\0';

        char *fields[5];
        char *cur = line;
        int n = 0;
        while (n < 5) {
            fields[n++] = cur;
            char *tab = strchr(cur, '\t');
            if (!tab) break;
            *tab = '\0';
            cur = tab + 1;
        }
        if (n != 5 || fields[2][0] == '\0') {
            fprintf(stderr, "warning: %s: ignoring a malformed line\n", state_path);
            continue;
        }

        unsigned flags = (unsigned)strtoul(fields[0], NULL, 10);
        int priority = (int)strtol(fields[1], NULL, 10);
        char type = fields[2][0];
        const char *name = unescape(fields[3]);
        const char *text = unescape(fields[4]);

        Value *v;
        if (type == 'n') {
            v = v_num(strtod(text, NULL));
        } else if (type == 's') {
            v = v_str(text);
        } else if (type == 'b') {
            v = v_tri(strcmp(text, "true") == 0
                          ? TRI_TRUE
                          : (strcmp(text, "maybe") == 0 ? TRI_MAYBE : TRI_FALSE));
        } else {
            fprintf(stderr, "warning: %s: unknown value type '%c'\n", state_path, type);
            continue;
        }

        Decl *d = env_declare(root, name, v, (flags & FLAG_REASSIGN) != 0,
                              (flags & FLAG_MUTATE) != 0, priority);
        d->eternal = (flags & FLAG_ETERNAL) != 0;
        put_entry(name, type, text, flags, priority);
    }
    free(line); // allocated by getline(), not by util.c
    fclose(f);
}

bool persist_flush(void) {
    if (!state_path || !dirty) return true;

    size_t len = strlen(state_path) + 5;
    char *tmp = mem_alloc(len);
    snprintf(tmp, len, "%s.tmp", state_path);

    FILE *f = fopen(tmp, "w");
    if (!f) {
        perror(tmp);
        return false;
    }
    for (size_t i = 0; i < nentries; i++) {
        const Entry *e = &entries[i];
        fprintf(f, "%u\t%d\t%c\t%s\t%s\n", e->flags, e->priority, e->type, escape(e->name),
                escape(e->text));
    }
    if (ferror(f) || fclose(f) != 0 || rename(tmp, state_path) != 0) {
        perror(state_path);
        (void)remove(tmp);
        return false;
    }
    dirty = false;
    return true;
}
