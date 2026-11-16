// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "rx.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unicode.h"
#include "util.h"

#ifndef MAX_STEPS
#define MAX_STEPS 3000000L // work allowed for one match (patterns can backtrack badly)
#endif
#define MAX_DEPTH 3000  // nesting of the matcher (it recurses once per step)
#define MAX_NESTING 200 // nesting of groups in a pattern
#define MAX_COUNT 1000  // largest {n} repetition count
#define MAX_GROUPS 99   // capturing groups in one pattern
#define MAX_NAME 31     // longest group name
#define MAX_PROP 80     // longest \p{...} name

typedef enum {
    R_CHAR,
    R_ANY,
    R_CLASS,
    R_GROUP,  // child: chain of R_ALT
    R_ALT,    // child: chain of nodes (one alternative)
    R_REPEAT, // child: the repeated node
    R_BOL,
    R_EOL,
    R_WORDB,
    R_NWORDB,
    R_LOOK,    // like R_GROUP, but does not consume anything (lookahead or lookbehind)
    R_BACKREF, // \1 .. \9, \k<name>
    R_ATOMIC,  // like R_GROUP, but once it has matched it is never matched differently
    R_COND,    // (?(1)yes|no): child: the yes and the no alternative
    R_CALL     // (?R) (?1) (?&name): match a group again, as a subroutine
} RType;

// Flags (?i) (?m) (?s) (?x), remembered by every node that they change.
enum { F_I = 1, F_M = 2, F_S = 4, F_X = 8 };

typedef struct Range Range;
struct Range {
    unsigned lo, hi;
    Range *next;
};

// A \p{...} or \P{...} member of a character class.
typedef struct Prop Prop;
struct Prop {
    const UniSet *set;
    bool negate;
    Prop *next;
};

typedef struct RNode RNode;
struct RNode {
    RType type;
    RNode *next;  // next node in the same sequence (or next alternative)
    RNode *child; // see RType
    unsigned cp;  // R_CHAR: the code point
    // R_CLASS: the members. ASCII is a bit table; above that there are ranges.
    unsigned char ascii[16];
    bool high_all; // every code point >= 128 is a member (\D \W \S)
    Range *ranges;
    Prop *props;           // R_CLASS: \p{...} members
    RNode *cond;           // R_COND: a lookaround used as the condition (else: group `index`)
    RNode *target;         // R_CALL: the group that is called (the whole pattern for (?R))
    const char *call_name; // R_CALL written with a name: it is turned into `index` at the end
    RNode *next_call;      // R_CALL: the next call in the pattern
    unsigned char flags;   // F_I, F_M, F_S in effect where the node was written
    int min, max;          // R_REPEAT (max < 0: no limit)
    bool lazy;
    bool negate; // R_CLASS: [^...]; R_LOOK: (?!...) or (?<!...)
    bool behind; // R_LOOK: lookbehind
    int index;   // R_GROUP: capture number (0: not capturing); R_BACKREF: the group
};

struct Rx {
    RNode *root;
    int ngroups;   // capturing groups in the pattern
    void **allocs; // everything allocated while compiling, so that rx_free() can release it
    size_t nallocs;
    size_t capallocs;
};

// ---------------------------------------------------------------- UTF-8

// Decodes the character at s. Bytes that are not valid UTF-8 count as themselves.
static unsigned decode(const char *s, const char *end, int *len) {
    const unsigned char c = (unsigned char)s[0];
    int n = c >= 0xF0 ? 4 : (c >= 0xE0 ? 3 : (c >= 0xC0 ? 2 : 0));
    if (c < 0x80 || c >= 0xF8 || n == 0 || s + n > end) {
        *len = 1;
        return c;
    }
    unsigned cp = c & (0x3Fu >> (n - 1));
    for (int i = 1; i < n; i++) {
        if (((unsigned char)s[i] & 0xC0) != 0x80) {
            *len = 1;
            return c;
        }
        cp = (cp << 6) | ((unsigned char)s[i] & 0x3Fu);
    }
    *len = n;
    return cp;
}

// ---------------------------------------------------------------- parsing

typedef struct {
    Rx *rx;
    const char *p;
    const char *end;
    char *err;
    size_t errsize;
    bool failed;
    int nesting;
    unsigned flags;                // (?i) (?m) (?s) (?x) in effect now
    bool keep_flags;               // the group just parsed was (?i): its flags stay on
    int ngroups;                   // capturing groups seen so far
    int max_backref;               // highest group number used by a back-reference
    char *names[MAX_GROUPS + 1];   // names of the groups (NULL: not named)
    RNode *groups[MAX_GROUPS + 1]; // the capturing groups, by number
    RNode *calls;                  // every (?R) (?1) ... in the pattern, to be resolved at the end
} Parser;

static void fail(Parser *ps, const char *what, char detail) {
    if (ps->failed) return;
    ps->failed = true;
    if (detail) {
        snprintf(ps->err, ps->errsize, "%s '%c'", what, detail);
    } else {
        snprintf(ps->err, ps->errsize, "%s", what);
    }
}

static void *ralloc(Parser *ps, size_t size) {
    void *p = mem_calloc(size);
    ps->rx->allocs =
        vec_grow(ps->rx->allocs, &ps->rx->capallocs, ps->rx->nallocs + 1, sizeof *ps->rx->allocs);
    ps->rx->allocs[ps->rx->nallocs++] = p;
    return p;
}

static RNode *new_node(Parser *ps, RType type) {
    RNode *n = ralloc(ps, sizeof *n);
    n->type = type;
    n->flags = (unsigned char)ps->flags;
    return n;
}

static void class_add_ascii(RNode *c, unsigned cp) {
    c->ascii[cp >> 3] |= (unsigned char)(1u << (cp & 7));
}

static void class_add_range(Parser *ps, RNode *c, unsigned lo, unsigned hi) {
    for (unsigned x = lo; x <= hi && x < 128; x++)
        class_add_ascii(c, x);
    if (hi >= 128) {
        Range *r = ralloc(ps, sizeof *r);
        r->lo = lo < 128 ? 128 : lo;
        r->hi = hi;
        r->next = c->ranges;
        c->ranges = r;
    }
}

// \d \w \s and their negations \D \W \S (the positive ones are ASCII only).
static void class_add_shorthand(RNode *c, char kind) {
    const bool negated = isupper((unsigned char)kind) != 0;
    for (unsigned x = 0; x < 128; x++) {
        bool in;
        switch (tolower((unsigned char)kind)) {
        case 'd':
            in = x >= '0' && x <= '9';
            break;
        case 'w':
            in = (x >= '0' && x <= '9') || (x >= 'a' && x <= 'z') || (x >= 'A' && x <= 'Z') ||
                 x == '_';
            break;
        default: // s
            in = x == ' ' || (x >= 9 && x <= 13);
            break;
        }
        if (in != negated) class_add_ascii(c, x);
    }
    if (negated) c->high_all = true;
}

// Is cp a member, not looking at case or at [^...]?
static bool class_raw(const RNode *c, unsigned cp) {
    bool in;
    if (cp < 128) {
        in = (c->ascii[cp >> 3] >> (cp & 7)) & 1u;
    } else {
        in = c->high_all;
        for (const Range *r = c->ranges; r && !in; r = r->next)
            in = cp >= r->lo && cp <= r->hi;
    }
    for (const Prop *p = c->props; p && !in; p = p->next)
        in = uni_has(p->set, cp) != p->negate;
    return in;
}

static bool class_has(const RNode *c, unsigned cp) {
    bool in = class_raw(c, cp);
    if (!in && (c->flags & F_I)) {
        // Case-insensitively, cp is a member if any character equal to it is.
        unsigned variants[UNI_MAX_VARIANTS];
        const int n = uni_case_variants(cp, variants);
        for (int i = 0; i < n && !in; i++)
            in = variants[i] != cp && class_raw(c, variants[i]);
    }
    return in != c->negate;
}

static void class_add_property(Parser *ps, RNode *c, const UniSet *set, bool negate) {
    // Case-insensitively, \p{Lu} \p{Ll} \p{Lt} all mean "a cased letter", as in PCRE.
    if (ps->flags & F_I) {
        bool ignored;
        const UniSet *cased = uni_find("lc", 2, &ignored);
        if (cased && (set == uni_find("lu", 2, &ignored) || set == uni_find("ll", 2, &ignored) ||
                      set == uni_find("lt", 2, &ignored))) {
            set = cased;
        }
    }
    Prop *p = ralloc(ps, sizeof *p);
    p->set = set;
    p->negate = negate;
    p->next = c->props;
    c->props = p;
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool read_hex(Parser *ps, int digits, unsigned *out) {
    unsigned v = 0;
    for (int i = 0; i < digits; i++) {
        int h = ps->p < ps->end ? hex_value(*ps->p) : -1;
        if (h < 0) return false;
        v = v * 16 + (unsigned)h;
        ps->p++;
    }
    *out = v;
    return true;
}

// Reads a group name up to `stop` (the character after it is consumed).
static bool read_name(Parser *ps, char stop, char *name) {
    size_t n = 0;
    while (ps->p < ps->end && *ps->p != stop) {
        char c = *ps->p;
        bool ok = c == '_' || isalpha((unsigned char)c) || (n > 0 && isdigit((unsigned char)c));
        if (!ok || n >= MAX_NAME) {
            fail(ps, "invalid group name", 0);
            return false;
        }
        name[n++] = c;
        ps->p++;
    }
    if (n == 0 || ps->p >= ps->end) {
        fail(ps, "invalid group name", 0);
        return false;
    }
    ps->p++; // the stop character
    name[n] = '\0';
    return true;
}

static int group_by_name(const Parser *ps, const char *name) {
    for (int i = 1; i <= ps->ngroups; i++) {
        if (ps->names[i] && strcmp(ps->names[i], name) == 0) return i;
    }
    return 0;
}

// A call of a group as a subroutine: (?R) (?1) (?-1) (?+1) (?&name) (?P>name).
// The group may come later in the pattern, so it is looked up when the pattern is finished.
static RNode *call_node(Parser *ps, int group, const char *name) {
    RNode *n = new_node(ps, R_CALL);
    n->index = group;
    if (name) {
        char *copy = ralloc(ps, strlen(name) + 1);
        strcpy(copy, name);
        n->call_name = copy;
    }
    n->next_call = ps->calls;
    ps->calls = n;
    return n;
}

static RNode *back_reference(Parser *ps, int group) {
    RNode *n = new_node(ps, R_BACKREF);
    n->index = group;
    if (group > ps->max_backref) ps->max_backref = group;
    return n;
}

enum { ESC_FAILED = 0, ESC_CHAR = 1, ESC_SET = 2, ESC_BOUNDARY = 3, ESC_BACKREF = 4 };

// Reads what follows a backslash. For ESC_CHAR the code point is in *cp, for
// ESC_SET the members are added to `cls`, for ESC_BOUNDARY *cp is 'b' or 'B',
// for ESC_BACKREF *cp is the group number.
static int parse_escape(Parser *ps, bool in_class, unsigned *cp, RNode *cls) {
    if (ps->p >= ps->end) {
        fail(ps, "the pattern ends with a backslash", 0);
        return ESC_FAILED;
    }
    int len;
    const unsigned c = decode(ps->p, ps->end, &len);
    ps->p += len;
    if (c >= 128) { // an escaped non-ASCII character is just itself
        *cp = c;
        return ESC_CHAR;
    }
    switch (c) {
    case 'd':
    case 'D':
    case 'w':
    case 'W':
    case 's':
    case 'S':
        class_add_shorthand(cls, (char)c);
        return ESC_SET;
    case 'n':
        *cp = '\n';
        return ESC_CHAR;
    case 'r':
        *cp = '\r';
        return ESC_CHAR;
    case 't':
        *cp = '\t';
        return ESC_CHAR;
    case 'f':
        *cp = '\f';
        return ESC_CHAR;
    case 'v':
        *cp = '\v';
        return ESC_CHAR;
    case '0':
        *cp = 0;
        return ESC_CHAR;
    case 'b':
    case 'B':
        if (in_class) {
            *cp = c == 'b' ? 8 : 'B';
            return ESC_CHAR;
        }
        *cp = c;
        return ESC_BOUNDARY;
    case 'x':
        if (!read_hex(ps, 2, cp)) {
            fail(ps, "bad \\x escape", 0);
            return ESC_FAILED;
        }
        return ESC_CHAR;
    case 'u': {
        if (ps->p < ps->end && *ps->p == '{') { // \u{1F600}
            ps->p++;
            unsigned v = 0;
            int digits = 0;
            while (ps->p < ps->end && hex_value(*ps->p) >= 0 && digits < 7) {
                v = v * 16 + (unsigned)hex_value(*ps->p++);
                digits++;
            }
            if (digits == 0 || ps->p >= ps->end || *ps->p != '}' || v > 0x10FFFF) {
                fail(ps, "bad \\u{...} escape", 0);
                return ESC_FAILED;
            }
            ps->p++;
            *cp = v;
            return ESC_CHAR;
        }
        if (!read_hex(ps, 4, cp)) {
            fail(ps, "bad \\u escape", 0);
            return ESC_FAILED;
        }
        // A surrogate pair \uD83D\uDE00 stands for one character.
        if (*cp >= 0xD800 && *cp <= 0xDBFF && ps->p + 1 < ps->end && ps->p[0] == '\\' &&
            ps->p[1] == 'u') {
            const char *save = ps->p;
            unsigned low;
            ps->p += 2;
            if (read_hex(ps, 4, &low) && low >= 0xDC00 && low <= 0xDFFF) {
                *cp = 0x10000 + ((*cp - 0xD800) << 10) + (low - 0xDC00);
            } else {
                ps->p = save;
            }
        }
        return ESC_CHAR;
    }
    case 'p':
    case 'P': { // \p{Lu}  \p{^Lu}  \P{Lu}  \pL  \p{Script=Greek}  \p{Greek}
        bool negate = c == 'P';
        char name[MAX_PROP + 1];
        size_t n = 0;
        if (ps->p < ps->end && *ps->p == '{') {
            ps->p++;
            if (ps->p < ps->end && *ps->p == '^') {
                negate = !negate;
                ps->p++;
            }
            while (ps->p < ps->end && *ps->p != '}' && n < MAX_PROP)
                name[n++] = *ps->p++;
            if (ps->p >= ps->end || *ps->p != '}') {
                fail(ps, "a \\p{...} property is not closed or is too long", 0);
                return ESC_FAILED;
            }
            ps->p++;
        } else if (ps->p < ps->end && isalpha((unsigned char)*ps->p)) {
            name[n++] = *ps->p++;
        } else {
            fail(ps, "\\p must be followed by a property name", 0);
            return ESC_FAILED;
        }
        name[n] = '\0';

        bool value_negates;
        const UniSet *set = uni_find(name, n, &value_negates);
        if (!set) {
            fail(ps, "unknown Unicode property", 0);
            return ESC_FAILED;
        }
        class_add_property(ps, cls, set, negate != value_negates);
        return ESC_SET;
    }
    case 'g': { // \g<name> or \g<1>: a back-reference, as in the Python regex package
        if (in_class) {
            *cp = 'g';
            return ESC_CHAR;
        }
        if (ps->p >= ps->end || *ps->p != '<') {
            fail(ps, "\\g must be followed by <name> or <number>", 0);
            return ESC_FAILED;
        }
        ps->p++;
        if (ps->p < ps->end && isdigit((unsigned char)*ps->p)) {
            long number = 0;
            while (ps->p < ps->end && isdigit((unsigned char)*ps->p) && number < 1000) {
                number = number * 10 + (*ps->p++ - '0');
            }
            if (ps->p >= ps->end || *ps->p != '>' || number == 0) {
                fail(ps, "bad group number in \\g<...>", 0);
                return ESC_FAILED;
            }
            ps->p++;
            *cp = (unsigned)number;
            return ESC_BACKREF;
        }
        char name[MAX_NAME + 1];
        if (!read_name(ps, '>', name)) return ESC_FAILED;
        const int group = group_by_name(ps, name);
        if (group == 0) {
            fail(ps, "a back-reference uses a group name that does not exist", 0);
            return ESC_FAILED;
        }
        *cp = (unsigned)group;
        return ESC_BACKREF;
    }
    case 'k': {
        if (in_class) {
            *cp = 'k';
            return ESC_CHAR;
        }
        if (ps->p >= ps->end || *ps->p != '<') {
            fail(ps, "\\k must be followed by <name>", 0);
            return ESC_FAILED;
        }
        ps->p++;
        char name[MAX_NAME + 1];
        if (!read_name(ps, '>', name)) return ESC_FAILED;
        int group = group_by_name(ps, name);
        if (group == 0) {
            fail(ps, "a back-reference uses a group name that does not exist", 0);
            return ESC_FAILED;
        }
        *cp = (unsigned)group;
        return ESC_BACKREF;
    }
    default:
        if (c >= '1' && c <= '9') {
            if (in_class) {
                fail(ps, "a back-reference cannot be used inside a character class", 0);
                return ESC_FAILED;
            }
            *cp = c - '0';
            return ESC_BACKREF;
        }
        if (isalpha((int)c)) {
            fail(ps, "unsupported escape \\", (char)c);
            return ESC_FAILED;
        }
        *cp = c; // an escaped punctuation character is just itself
        return ESC_CHAR;
    }
}

// One member of a character class: a character or a shorthand like \d.
static int class_atom(Parser *ps, unsigned *cp, RNode *cls) {
    int len;
    unsigned c = decode(ps->p, ps->end, &len);
    ps->p += len;
    if (c == '\\') return parse_escape(ps, true, cp, cls);
    *cp = c;
    return ESC_CHAR;
}

static RNode *parse_class(Parser *ps) { // just after the '['
    RNode *n = new_node(ps, R_CLASS);
    if (ps->p < ps->end && *ps->p == '^') {
        n->negate = true;
        ps->p++;
    }
    for (;;) {
        if (ps->p >= ps->end) {
            fail(ps, "missing ] at the end of a character class", 0);
            return n;
        }
        if (*ps->p == ']') {
            ps->p++;
            return n;
        }
        unsigned lo = 0;
        int kind = class_atom(ps, &lo, n);
        if (kind == ESC_FAILED) return n;
        if (kind == ESC_SET) continue;
        if (ps->p + 1 < ps->end && *ps->p == '-' && ps->p[1] != ']') {
            ps->p++;
            unsigned hi = 0;
            int kind2 = class_atom(ps, &hi, n);
            if (kind2 == ESC_FAILED) return n;
            if (kind2 == ESC_SET) { // [a-\d]: the '-' is just a dash
                class_add_range(ps, n, lo, lo);
                class_add_range(ps, n, '-', '-');
                continue;
            }
            if (hi < lo) {
                fail(ps, "range out of order in a character class", 0);
                return n;
            }
            class_add_range(ps, n, lo, hi);
        } else {
            class_add_range(ps, n, lo, lo);
        }
    }
}

static RNode *parse_alts(Parser *ps);

// A group that matches `alts`, attached to a new node of the given type.
static RNode *finish_group(Parser *ps, RNode *g) {
    if (++ps->nesting > MAX_NESTING) {
        fail(ps, "the pattern is nested too deeply", 0);
        return g;
    }
    g->child = parse_alts(ps);
    ps->nesting--;
    if (ps->failed) return g;
    if (ps->p >= ps->end || *ps->p != ')') {
        fail(ps, "missing ) in the pattern", 0);
    } else {
        ps->p++;
    }
    return g;
}

// A capturing group, optionally named. Groups are numbered by their opening bracket.
static RNode *capture_group(Parser *ps, const char *name) {
    RNode *g = new_node(ps, R_GROUP);
    if (ps->ngroups >= MAX_GROUPS) {
        fail(ps, "too many groups in the pattern", 0);
        return g;
    }
    if (name && group_by_name(ps, name) != 0) {
        fail(ps, "two groups have the same name", 0);
        return g;
    }
    g->index = ++ps->ngroups;
    ps->groups[g->index] = g;
    if (name) {
        ps->names[g->index] = ralloc(ps, strlen(name) + 1);
        strcpy(ps->names[g->index], name);
    }
    return finish_group(ps, g);
}

static RNode *parse_group(Parser *ps);

// (?i) (?-i) (?im-s): switch flags on or off for the rest of the enclosing group.
// (?i:...): switch them on for the group only.
static RNode *parse_flag_group(Parser *ps) { // at the '?'
    ps->p++;
    unsigned on = 0, off = 0;
    bool negative = false;
    while (ps->p < ps->end && *ps->p != ')' && *ps->p != ':') {
        const char ch = *ps->p++;
        if (ch == '-' && !negative) {
            negative = true;
            continue;
        }
        const unsigned flag =
            ch == 'i' ? F_I : (ch == 'm' ? F_M : (ch == 's' ? F_S : (ch == 'x' ? F_X : 0)));
        if (flag == 0) {
            fail(ps, "unsupported flag", ch);
            return new_node(ps, R_GROUP);
        }
        if (negative) {
            off |= flag;
        } else {
            on |= flag;
        }
    }
    if (ps->p >= ps->end) {
        fail(ps, "missing ) in the pattern", 0);
        return new_node(ps, R_GROUP);
    }
    if (on & off) {
        fail(ps, "a flag is both turned on and off", 0);
        return new_node(ps, R_GROUP);
    }
    ps->flags = (ps->flags | on) & ~off;
    if (*ps->p == ')') { // (?i): matches nothing, but the flags stay on
        ps->p++;
        ps->keep_flags = true;
        RNode *empty = new_node(ps, R_GROUP);
        empty->child = new_node(ps, R_ALT);
        return empty;
    }
    ps->p++; // the ':'
    return finish_group(ps, new_node(ps, R_GROUP));
}

// (?(1)yes|no)  (?(name)yes|no)  (?(?=x)yes|no): the "no" branch is optional.
static RNode *parse_conditional(Parser *ps) { // at the '?' of "?("
    ps->p += 2;
    RNode *cond = new_node(ps, R_COND);
    if (ps->p < ps->end && *ps->p == '?') {
        RNode *look = parse_group(ps);
        if (ps->failed) return cond;
        if (look->type != R_LOOK) {
            fail(ps, "unsupported condition in (?(...)...)", 0);
            return cond;
        }
        cond->cond = look;
    } else {
        char name[MAX_NAME + 1];
        size_t n = 0;
        while (ps->p < ps->end && *ps->p != ')' && n < MAX_NAME) {
            const char ch = *ps->p++;
            if (ch != '<' && ch != '>' && ch != '\'') name[n++] = ch;
        }
        name[n] = '\0';
        if (ps->p >= ps->end || *ps->p != ')' || n == 0) {
            fail(ps, "bad condition in (?(...)...)", 0);
            return cond;
        }
        ps->p++;
        bool numeric = true;
        for (size_t i = 0; i < n; i++)
            numeric = numeric && isdigit((unsigned char)name[i]);
        cond->index = numeric ? (int)strtol(name, NULL, 10) : group_by_name(ps, name);
        if (cond->index == 0 || cond->index > MAX_GROUPS) {
            fail(ps, "a condition refers to a group that does not exist", 0);
            return cond;
        }
        if (cond->index > ps->max_backref) ps->max_backref = cond->index;
    }
    finish_group(ps, cond);
    int branches = 0;
    for (const RNode *alt = cond->child; alt; alt = alt->next)
        branches++;
    if (!ps->failed && branches > 2) fail(ps, "a conditional can have at most two branches", 0);
    return cond;
}

static RNode *parse_group_inner(Parser *ps) { // just after the '('
    if (ps->p >= ps->end || *ps->p != '?') return capture_group(ps, NULL);

    const char kind = ps->p + 1 < ps->end ? ps->p[1] : 0;
    const char after = ps->p + 2 < ps->end ? ps->p[2] : 0;
    char name[MAX_NAME + 1];

    if (kind == ':') {
        ps->p += 2;
        return finish_group(ps, new_node(ps, R_GROUP));
    }
    if (kind == '>') { // atomic group
        ps->p += 2;
        return finish_group(ps, new_node(ps, R_ATOMIC));
    }
    if (kind == '=' || kind == '!') {
        RNode *g = new_node(ps, R_LOOK);
        g->negate = kind == '!';
        ps->p += 2;
        return finish_group(ps, g);
    }
    if (kind == '<' && (after == '=' || after == '!')) {
        RNode *g = new_node(ps, R_LOOK);
        g->behind = true;
        g->negate = after == '!';
        ps->p += 3;
        return finish_group(ps, g);
    }
    if (kind == '<') { // (?<name>...)
        ps->p += 2;
        if (!read_name(ps, '>', name)) return new_node(ps, R_GROUP);
        return capture_group(ps, name);
    }
    if (kind == 'P' && after == '<') { // (?P<name>...)
        ps->p += 3;
        if (!read_name(ps, '>', name)) return new_node(ps, R_GROUP);
        return capture_group(ps, name);
    }
    if (kind == 'P' && after == '=') { // (?P=name)
        ps->p += 3;
        if (!read_name(ps, ')', name)) return new_node(ps, R_GROUP);
        int group = group_by_name(ps, name);
        if (group == 0) {
            fail(ps, "a back-reference uses a group name that does not exist", 0);
            return new_node(ps, R_GROUP);
        }
        return back_reference(ps, group);
    }
    if (kind == 'R' && after == ')') { // (?R): the whole pattern again
        ps->p += 3;
        return call_node(ps, 0, NULL);
    }
    if (isdigit((unsigned char)kind) ||
        ((kind == '+' || kind == '-') && isdigit((unsigned char)after))) { // (?1) (?+1) (?-1)
        ps->p++;
        const char sign = *ps->p == '+' || *ps->p == '-' ? *ps->p++ : 0;
        long number = 0;
        while (ps->p < ps->end && isdigit((unsigned char)*ps->p) && number < 1000) {
            number = number * 10 + (*ps->p++ - '0');
        }
        if (ps->p >= ps->end || *ps->p != ')') {
            fail(ps, "bad group number in (?N)", 0);
            return new_node(ps, R_GROUP);
        }
        ps->p++;
        if (sign == '-') number = ps->ngroups - number + 1; // the n-th group counted back
        if (sign == '+') number = ps->ngroups + number;
        if (number < 0 || number > MAX_GROUPS) {
            fail(ps, "a call refers to a group that does not exist", 0);
            return new_node(ps, R_GROUP);
        }
        return call_node(ps, (int)number, NULL);
    }
    if (kind == '&' || (kind == 'P' && after == '>')) { // (?&name) (?P>name)
        char called[MAX_NAME + 1];
        ps->p += kind == '&' ? 2 : 3;
        if (!read_name(ps, ')', called)) return new_node(ps, R_GROUP);
        return call_node(ps, 0, called);
    }
    if (kind == '(') return parse_conditional(ps);
    if (kind == '-' || kind == 'i' || kind == 'm' || kind == 's' || kind == 'x') {
        return parse_flag_group(ps);
    }
    fail(ps, "unsupported group syntax (?", kind);
    return new_node(ps, R_GROUP);
}

// Flags set inside a group end with the group; only a bare (?i) leaves them on.
static RNode *parse_group(Parser *ps) {
    const unsigned outer = ps->flags;
    ps->keep_flags = false;
    RNode *g = parse_group_inner(ps);
    if (!ps->keep_flags) ps->flags = outer;
    ps->keep_flags = false;
    return g;
}

static RNode *parse_atom(Parser *ps) {
    int len;
    const unsigned c = decode(ps->p, ps->end, &len);
    ps->p += len;
    switch (c) {
    case '(':
        return parse_group(ps);
    case '[':
        return parse_class(ps);
    case '.':
        return new_node(ps, R_ANY);
    case '^':
        return new_node(ps, R_BOL);
    case '$':
        return new_node(ps, R_EOL);
    case '*':
    case '+':
    case '?':
        fail(ps, "nothing to repeat before", (char)c);
        return new_node(ps, R_CHAR);
    case '\\': {
        RNode *set = new_node(ps, R_CLASS);
        unsigned cp = 0;
        int kind = parse_escape(ps, false, &cp, set);
        if (kind == ESC_SET) return set;
        if (kind == ESC_BOUNDARY) return new_node(ps, cp == 'b' ? R_WORDB : R_NWORDB);
        if (kind == ESC_BACKREF) return back_reference(ps, (int)cp);
        RNode *n = new_node(ps, R_CHAR);
        n->cp = cp;
        return n;
    }
    default: {
        RNode *n = new_node(ps, R_CHAR);
        n->cp = c;
        return n;
    }
    }
}

// Reads {n}, {n,} or {n,m} at ps->p. Returns false (and reads nothing) when
// the brace is not a quantifier: then it is a plain character.
static bool parse_braces(Parser *ps, int *min, int *max) {
    const char *q = ps->p + 1;
    long lo = 0, hi = -1;
    if (q >= ps->end || !isdigit((unsigned char)*q)) return false;
    while (q < ps->end && isdigit((unsigned char)*q)) {
        lo = lo * 10 + (*q++ - '0');
        if (lo > 100000) lo = 100000;
    }
    if (q < ps->end && *q == '}') {
        hi = lo;
    } else if (q < ps->end && *q == ',') {
        q++;
        if (q < ps->end && *q == '}') {
            hi = -1;
        } else {
            if (q >= ps->end || !isdigit((unsigned char)*q)) return false;
            hi = 0;
            while (q < ps->end && isdigit((unsigned char)*q)) {
                hi = hi * 10 + (*q++ - '0');
                if (hi > 100000) hi = 100000;
            }
            if (q >= ps->end || *q != '}') return false;
        }
    } else {
        return false;
    }
    ps->p = q + 1;
    *min = (int)lo;
    *max = (int)hi;
    return true;
}

// With (?x), white space and # comments between the parts of a pattern are ignored.
static void skip_extended(Parser *ps) {
    if (!(ps->flags & F_X)) return;
    for (;;) {
        while (ps->p < ps->end && isspace((unsigned char)*ps->p))
            ps->p++;
        if (ps->p < ps->end && *ps->p == '#') {
            while (ps->p < ps->end && *ps->p != '\n')
                ps->p++;
            continue;
        }
        return;
    }
}

static RNode *parse_quant(Parser *ps, RNode *atom) {
    skip_extended(ps);
    if (ps->p >= ps->end) return atom;
    int min = 0, max = -1;
    char c = *ps->p;
    if (c == '*') {
        ps->p++;
    } else if (c == '+') {
        min = 1;
        ps->p++;
    } else if (c == '?') {
        max = 1;
        ps->p++;
    } else if (c != '{' || !parse_braces(ps, &min, &max)) {
        return atom;
    }
    if (min > MAX_COUNT || max > MAX_COUNT) {
        fail(ps, "a repetition count is too large", 0);
        return atom;
    }
    if (max >= 0 && min > max) {
        fail(ps, "the numbers in a {n,m} quantifier are out of order", 0);
        return atom;
    }
    RNode *r = new_node(ps, R_REPEAT);
    r->child = atom;
    r->min = min;
    r->max = max;
    if (ps->p < ps->end && *ps->p == '?') {
        r->lazy = true;
        ps->p++;
    } else if (ps->p < ps->end && *ps->p == '+') {
        // Possessive: a*+ is the same as (?>a*): it never gives characters back.
        ps->p++;
        RNode *alt = new_node(ps, R_ALT);
        alt->child = r;
        RNode *atomic = new_node(ps, R_ATOMIC);
        atomic->child = alt;
        return atomic;
    }
    return r;
}

static RNode *parse_seq(Parser *ps) {
    RNode *head = NULL;
    RNode **tail = &head;
    for (;;) {
        skip_extended(ps);
        if (ps->p >= ps->end || *ps->p == '|' || *ps->p == ')') break;
        RNode *atom = parse_quant(ps, parse_atom(ps));
        if (ps->failed) return head;
        *tail = atom;
        tail = &atom->next;
    }
    return head;
}

static RNode *parse_alts(Parser *ps) {
    RNode *first = NULL;
    RNode **tail = &first;
    for (;;) {
        RNode *alt = new_node(ps, R_ALT);
        alt->child = parse_seq(ps);
        *tail = alt;
        tail = &alt->next;
        if (ps->failed) return first;
        if (ps->p < ps->end && *ps->p == '|') {
            ps->p++;
            continue;
        }
        return first;
    }
}

Rx *rx_compile(const char *pattern, char *err, size_t errsize) {
    Rx *re = mem_calloc(sizeof *re);
    Parser ps = {
        .rx = re, .p = pattern, .end = pattern + strlen(pattern), .err = err, .errsize = errsize};
    if (errsize > 0) err[0] = '\0';

    re->root = new_node(&ps, R_GROUP);
    re->root->child = parse_alts(&ps);
    if (!ps.failed && ps.p < ps.end) fail(&ps, "unmatched ) in the pattern", 0);
    if (!ps.failed && ps.max_backref > ps.ngroups) {
        fail(&ps, "a back-reference refers to a group that does not exist", 0);
    }
    for (RNode *call = ps.calls; call && !ps.failed; call = call->next_call) {
        if (call->call_name) {
            call->index = group_by_name(&ps, call->call_name);
            if (call->index == 0) fail(&ps, "a call uses a group name that does not exist", 0);
        }
        if (call->index > ps.ngroups) fail(&ps, "a call refers to a group that does not exist", 0);
        call->target = call->index == 0 ? re->root : ps.groups[call->index];
    }
    if (ps.failed) {
        rx_free(re);
        return NULL;
    }
    re->ngroups = ps.ngroups;
    return re;
}

void rx_free(Rx *re) {
    if (!re) return;
    for (size_t i = 0; i < re->nallocs; i++)
        mem_free(re->allocs[i]);
    mem_free(re->allocs);
    mem_free(re);
}

// ---------------------------------------------------------------- matching
//
// Backtracking with continuations: "what is left to match after this" is a
// linked list of Cont records that lives on the C stack.

typedef struct Cont Cont;
struct Cont {
    enum { C_SEQ, C_LOOP, C_END, C_ACCEPT, C_GROUP_END, C_EXACT, C_ATOMIC_END, C_CALL_END } kind;
    const RNode *node; // C_SEQ: the next node; C_LOOP: the repeat; C_GROUP_END: the group
    int count;         // C_LOOP: iterations done
    const char *last;  // C_LOOP: where the last iteration started; C_GROUP_END: where the group
                       // started; C_EXACT: where the lookbehind has to end
    const Cont *next;
    const void *data; // C_CALL_END: what the capturing groups held when the call started
};

typedef struct {
    const char *start;
    const char *end;
    long steps;
    int depth;
    int ngroups;
    const char *atomic_end;                // where the last atomic group stopped
    const char *cap_start[MAX_GROUPS + 1]; // what each capturing group matched
    const char *cap_end[MAX_GROUPS + 1];   // (NULL: it has not matched)
} Ctx;

static int resume(Ctx *c, const Cont *k, const char *s);
static int match_node(Ctx *c, const RNode *n, const char *s, const Cont *k);

static int match_seq(Ctx *c, const RNode *n, const char *s, const Cont *k) {
    if (!n) return resume(c, k, s);
    Cont rest = {C_SEQ, n->next, 0, NULL, k, NULL};
    return match_node(c, n, s, &rest);
}

static int loop(Ctx *c, const RNode *rep, int count, const char *s, const char *prev,
                const Cont *k) {
    if (++c->steps > MAX_STEPS || c->depth >= MAX_DEPTH) return -1;
    c->depth++;
    int r = 0;
    if (count > 0 && s == prev) { // the last iteration matched nothing: stop looping
        r = resume(c, k, s);
    } else {
        const bool more = rep->max < 0 || count < rep->max;
        const bool enough = count >= rep->min;
        const Cont again = {C_LOOP, rep, count + 1, s, k, NULL};
        if (rep->lazy) {
            if (enough) r = resume(c, k, s);
            if (r == 0 && more) r = match_node(c, rep->child, s, &again);
        } else {
            if (more) r = match_node(c, rep->child, s, &again);
            if (r == 0 && enough) r = resume(c, k, s);
        }
    }
    c->depth--;
    return r;
}

static bool is_word_byte(char ch) {
    return isalnum((unsigned char)ch) || ch == '_';
}

// How many bytes at s repeat the text [from, to); -1 if they do not.
static long back_reference_length(const Ctx *c, const RNode *n, const char *from, const char *to,
                                  const char *s) {
    if (!(n->flags & F_I)) {
        const size_t len = (size_t)(to - from);
        return (size_t)(c->end - s) >= len && memcmp(from, s, len) == 0 ? (long)len : -1;
    }
    const char *a = from, *b = s;
    while (a < to) {
        if (b >= c->end) return -1;
        int la, lb;
        const unsigned ca = decode(a, to, &la), cb = decode(b, c->end, &lb);
        if (uni_fold(ca) != uni_fold(cb)) return -1;
        a += la;
        b += lb;
    }
    return (long)(b - s);
}

// What the capturing groups matched, saved so that it can be put back.
typedef struct {
    const char *start[MAX_GROUPS + 1];
    const char *end[MAX_GROUPS + 1];
} Captures;

static void save_captures(const Ctx *c, Captures *saved) {
    size_t bytes = (size_t)(c->ngroups + 1) * sizeof *saved->start;
    memcpy(saved->start, c->cap_start, bytes);
    memcpy(saved->end, c->cap_end, bytes);
}

static void restore_captures(Ctx *c, const Captures *saved) {
    size_t bytes = (size_t)(c->ngroups + 1) * sizeof *saved->start;
    memcpy(c->cap_start, saved->start, bytes);
    memcpy(c->cap_end, saved->end, bytes);
}

// These two have big local variables, so they are separate functions that are
// not inlined: only the (rare) active lookaround or atomic group pays for them.
#if defined(__GNUC__)
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

// Find the first way the group can match; then never try another one.
static NOINLINE int match_atomic(Ctx *c, const RNode *n, const char *s, const Cont *k) {
    const Cont done = {C_ATOMIC_END, NULL, 0, NULL, NULL, NULL};
    Captures saved;
    save_captures(c, &saved);

    int m = 0;
    for (const RNode *alt = n->child; alt && m == 0; alt = alt->next) {
        m = match_seq(c, alt->child, s, &done);
    }
    if (m <= 0) return m;

    int r = resume(c, k, c->atomic_end);
    if (r <= 0) restore_captures(c, &saved); // what follows failed: forget the captures
    return r;
}

// (?R) (?1) (?&name): match a group (or the whole pattern) again, then go on after the call.
// What the capturing groups hold is put back when the call returns, as in PCRE.
static NOINLINE int match_call(Ctx *c, const RNode *n, const char *s, const Cont *k) {
    const RNode *group = n->target;
    for (const Cont *p = k; p; p = p->next) {
        // The same call again, at the same place, would never end.
        if (p->kind == C_CALL_END && p->node == group && p->last == s) return 0;
    }

    Captures *at_call = mem_alloc(sizeof *at_call);
    save_captures(c, at_call);
    const Cont back = {C_CALL_END, group, 0, s, k, at_call};

    int r = 0;
    for (const RNode *alt = group->child; alt && r == 0; alt = alt->next) {
        r = match_seq(c, alt->child, s, &back);
    }
    mem_free(at_call);
    return r;
}

// (?(1)yes|no): which branch to take depends on a group, or on a lookaround.
static NOINLINE int match_cond(Ctx *c, const RNode *n, const char *s, const Cont *k) {
    bool yes;
    if (n->cond) {
        const Cont accept = {C_ACCEPT, NULL, 0, NULL, NULL, NULL};
        const int m = match_node(c, n->cond, s, &accept);
        if (m < 0) return m;
        yes = m > 0;
    } else {
        yes = c->cap_start[n->index] != NULL;
    }
    const RNode *branch = yes ? n->child : n->child->next;
    if (!branch) return resume(c, k, s); // no "no" branch: it matches the empty string
    return match_seq(c, branch->child, s, k);
}

// (?=x) (?!x) (?<=x) (?<!x). A positive lookaround keeps what its groups
// captured; a negative one never does.
static NOINLINE int match_look(Ctx *c, const RNode *n, const char *s, const Cont *k) {
    const Cont accept = {C_ACCEPT, NULL, 0, NULL, NULL, NULL};
    const Cont exact = {C_EXACT, NULL, 0, s, NULL, NULL};
    Captures saved;
    save_captures(c, &saved);

    int found = 0;
    for (const RNode *alt = n->child; alt && found == 0; alt = alt->next) {
        int m = 0;
        if (n->behind) {
            // Lookbehind: is there a start position from which the pattern
            // matches exactly up to here? (Only at character boundaries.)
            const char *t = s;
            for (;;) {
                m = match_seq(c, alt->child, t, &exact);
                if (m != 0 || t == c->start) break;
                do {
                    t--;
                } while (t > c->start && ((unsigned char)*t & 0xC0) == 0x80);
            }
        } else {
            m = match_seq(c, alt->child, s, &accept);
        }
        if (m < 0) return m;
        found = m;
    }

    if (n->negate) {
        restore_captures(c, &saved);
        return found ? 0 : resume(c, k, s);
    }
    if (!found) return 0;
    int r = resume(c, k, s);
    if (r <= 0) restore_captures(c, &saved);
    return r;
}

static int match_node(Ctx *c, const RNode *n, const char *s, const Cont *k) {
    if (++c->steps > MAX_STEPS || c->depth >= MAX_DEPTH) return -1;
    c->depth++;
    int r = 0;
    int len = 0;
    switch (n->type) {
    case R_CHAR:
        if (s < c->end) {
            const unsigned cp = decode(s, c->end, &len);
            if (cp == n->cp || ((n->flags & F_I) && uni_fold(cp) == uni_fold(n->cp))) {
                r = resume(c, k, s + len);
            }
        }
        break;
    case R_ANY:
        if (s < c->end) {
            unsigned cp = decode(s, c->end, &len);
            if ((n->flags & F_S) || (cp != '\n' && cp != '\r' && cp != 0x2028 && cp != 0x2029)) {
                r = resume(c, k, s + len);
            }
        }
        break;
    case R_CLASS:
        if (s < c->end && class_has(n, decode(s, c->end, &len))) r = resume(c, k, s + len);
        break;
    case R_BOL:
        if (s == c->start || ((n->flags & F_M) && s[-1] == '\n')) r = resume(c, k, s);
        break;
    case R_EOL:
        if (s == c->end || ((n->flags & F_M) && *s == '\n')) r = resume(c, k, s);
        break;
    case R_WORDB:
    case R_NWORDB: {
        bool before = s > c->start && is_word_byte(s[-1]);
        bool after = s < c->end && is_word_byte(*s);
        if ((before != after) == (n->type == R_WORDB)) r = resume(c, k, s);
        break;
    }
    case R_GROUP: {
        // A capturing group records what it matched once its alternative is done.
        const Cont closing = {C_GROUP_END, n, 0, s, k, NULL};
        const Cont *after = n->index > 0 ? &closing : k;
        for (const RNode *alt = n->child; alt && r == 0; alt = alt->next) {
            r = match_seq(c, alt->child, s, after);
        }
        break;
    }
    case R_ATOMIC:
        r = match_atomic(c, n, s, k);
        break;
    case R_COND:
        r = match_cond(c, n, s, k);
        break;
    case R_CALL:
        r = match_call(c, n, s, k);
        break;
    case R_BACKREF: {
        const char *from = c->cap_start[n->index];
        const char *to = c->cap_end[n->index];
        if (from) { // a group that has not matched makes the reference fail
            const long used = back_reference_length(c, n, from, to, s);
            if (used >= 0) r = resume(c, k, s + used);
        }
        break;
    }
    case R_LOOK:
        r = match_look(c, n, s, k);
        break;
    case R_REPEAT:
        r = loop(c, n, 0, s, NULL, k);
        break;
    case R_ALT:
        break; // only reached through its group
    }
    c->depth--;
    return r;
}

static int resume(Ctx *c, const Cont *k, const char *s) {
    switch (k->kind) {
    case C_SEQ:
        return match_seq(c, k->node, s, k->next);
    case C_LOOP:
        return loop(c, k->node, k->count, s, k->last, k->next);
    case C_END:
        return s == c->end ? 1 : 0;
    case C_ACCEPT:
        return 1;
    case C_EXACT:
        return s == k->last ? 1 : 0;
    case C_ATOMIC_END:
        c->atomic_end = s;
        return 1;
    case C_CALL_END: {
        // The call is over: the groups go back to what they held before it.
        Captures *inside = mem_alloc(sizeof *inside);
        save_captures(c, inside);
        restore_captures(c, k->data);
        const int r = resume(c, k->next, s);
        if (r <= 0) restore_captures(c, inside); // backtracking into the call
        mem_free(inside);
        return r;
    }
    case C_GROUP_END: {
        const int i = k->node->index;
        const char *old_start = c->cap_start[i];
        const char *old_end = c->cap_end[i];
        c->cap_start[i] = k->last;
        c->cap_end[i] = s;
        int r = resume(c, k->next, s);
        if (r <= 0) { // backtracking: forget what this group matched
            c->cap_start[i] = old_start;
            c->cap_end[i] = old_end;
        }
        return r;
    }
    }
    return 0;
}

int rx_matches(const Rx *re, const char *text) {
    Ctx c = {.start = text, .end = text + strlen(text), .ngroups = re->ngroups};
    const Cont end = {C_END, NULL, 0, NULL, NULL, NULL};
    return match_node(&c, re->root, text, &end);
}
