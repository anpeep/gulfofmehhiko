// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "source.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "util.h"

static bool is_blank(const char *s, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (!isspace((unsigned char)s[i])) return false;
    }
    return true;
}

static bool is_separator(const char *line, size_t len) {
    size_t n = 0;
    while (n < len && line[n] == '=')
        n++;
    return n >= 5;
}

// Returns the file name from a separator line, or NULL if there is none.
static char *separator_name(const char *line, size_t len) {
    size_t i = 0;
    while (i < len && line[i] == '=')
        i++;
    while (i < len && isspace((unsigned char)line[i]))
        i++;
    size_t start = i;
    while (i < len && line[i] != '=' && !isspace((unsigned char)line[i]))
        i++;
    return i > start ? mem_strndup(line + start, i - start) : NULL;
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

typedef struct {
    Unit *units;
    size_t n;
    size_t cap;
    const char *fallback;
} UnitList;

static void add_unit(UnitList *ul, char *name, const char *text, size_t len, int first_line,
                     bool keep_blank) {
    if (!keep_blank && is_blank(text, len)) return;

    if (!name) {
        if (ul->n == 0) {
            name = mem_strdup(ul->fallback);
        } else {
            char buf[256];
            snprintf(buf, sizeof buf, "%s#%zu", ul->fallback, ul->n + 1);
            name = mem_strdup(buf);
        }
    }
    ul->units = vec_grow(ul->units, &ul->cap, ul->n + 1, sizeof *ul->units);
    ul->units[ul->n++] = (Unit){name, text, len, first_line};
}

Unit *source_split(const char *path, const char *text, size_t len, size_t *count) {
    UnitList ul = {.fallback = base_name(path)};
    size_t start = 0;
    int start_line = 1;
    int line = 1;
    char *pending = NULL;

    size_t i = 0;
    while (i <= len) {
        size_t eol = i;
        while (eol < len && text[eol] != '\n')
            eol++;

        if (is_separator(text + i, eol - i)) {
            add_unit(&ul, pending, text + start, i - start, start_line, false);
            pending = separator_name(text + i, eol - i);
            start = eol < len ? eol + 1 : len;
            start_line = line + 1;
        }
        i = eol + 1;
        line++;
    }
    if (start <= len) add_unit(&ul, pending, text + start, len - start, start_line, ul.n == 0);

    *count = ul.n;
    return ul.units;
}
