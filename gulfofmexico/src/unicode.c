// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "unicode.h"

#include <ctype.h>
#include <string.h>

#define MAX_NAME 80

// Lower case, without spaces, underscores and hyphens. Returns false if it is too long.
static bool normalise(const char *name, size_t len, char *out) {
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        const char c = name[i];
        if (c == '_' || c == '-' || c == ' ') continue;
        if (n >= MAX_NAME) return false;
        out[n++] = (char)tolower((unsigned char)c);
    }
    out[n] = '\0';
    return true;
}

static const UniBare *find_bare(const char *key) {
    size_t lo = 0, hi = uni_bare_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const int cmp = strcmp(uni_bare[mid].name, key);
        if (cmp == 0) return &uni_bare[mid];
        if (cmp < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return NULL;
}

static const UniProperty *find_property(const char *key, size_t len) {
    size_t lo = 0, hi = uni_property_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const int cmp = strncmp(uni_properties[mid].name, key, len);
        const int result = cmp != 0 ? cmp : (uni_properties[mid].name[len] != '\0' ? 1 : 0);
        if (result == 0) return &uni_properties[mid];
        if (result < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return NULL;
}

static const UniValue *find_value(const UniProperty *property, const char *key) {
    int lo = 0, hi = property->count;
    while (lo < hi) {
        const int mid = lo + (hi - lo) / 2;
        const int cmp = strcmp(property->values[mid].name, key);
        if (cmp == 0) return &property->values[mid];
        if (cmp < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return NULL;
}

const UniSet *uni_find(const char *name, size_t len, bool *negate) {
    *negate = false;
    char key[MAX_NAME + 1];
    if (!normalise(name, len, key)) return NULL;

    const char *separator = strpbrk(key, "=:");
    if (separator) { // Property=Value
        const UniProperty *property = find_property(key, (size_t)(separator - key));
        if (!property) return NULL;
        const UniValue *value = find_value(property, separator + 1);
        if (!value) return NULL;
        *negate = value->negate;
        return value->set;
    }

    const UniBare *bare = find_bare(key);
    if (!bare && key[0] == 'i' && key[1] == 's') bare = find_bare(key + 2); // \p{IsGreek}
    return bare ? bare->set : NULL;
}

bool uni_has(const UniSet *set, unsigned cp) {
    int lo = 0, hi = set->count;
    while (lo < hi) {
        const int mid = lo + (hi - lo) / 2;
        const UniRange *r = &set->ranges[mid];
        if (cp < r->lo) {
            hi = mid;
        } else if (cp > r->hi) {
            lo = mid + 1;
        } else {
            return true;
        }
    }
    return false;
}

// ---- case --------------------------------------------------------------------------------

unsigned uni_fold(unsigned cp) {
    // Characters that have no case and no relatives: digits, punctuation, ...
    if (cp < 128 && !isalpha((int)cp)) return cp;

    size_t lo = 0, hi = uni_fold_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (uni_fold_table[mid].a == cp) return uni_fold_table[mid].b;
        if (uni_fold_table[mid].a < cp) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return cp;
}

int uni_case_variants(unsigned cp, unsigned out[UNI_MAX_VARIANTS]) {
    const unsigned rep = uni_fold(cp);

    // The first entry of the class {rep, ...}.
    size_t lo = 0, hi = uni_orbit_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (uni_orbit_table[mid].a < rep) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    int n = 0;
    for (size_t i = lo; i < uni_orbit_count && uni_orbit_table[i].a == rep && n < UNI_MAX_VARIANTS;
         i++) {
        out[n++] = uni_orbit_table[i].b;
    }
    if (n == 0) out[n++] = cp; // a character without relatives
    return n;
}
