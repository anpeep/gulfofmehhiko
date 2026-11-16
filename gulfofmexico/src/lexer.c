// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "lexer.h"

#include <ctype.h>
#include <string.h>

#include "diag.h"
#include "util.h"

static bool lexer_quiet = false;

void lex_set_quiet(bool quiet) {
    lexer_quiet = quiet;
}

typedef struct {
    const char *file;
    const char *src;
    size_t len;
    size_t i;
    int line;
    Token *toks;
    size_t n;
    size_t cap;
    int spaces;
    bool nl;
} Lexer;

static bool is_inverted_bang(const Lexer *lx, size_t i) {
    return i + 1 < lx->len && (unsigned char)lx->src[i] == 0xC2 &&
           (unsigned char)lx->src[i + 1] == 0xA1;
}

static bool is_punct(char c) {
    return c != '\0' && strchr("()[]{},.:;+-*/^%=<>!?'\"", c) != NULL;
}

static bool is_op_char(char c) {
    return c != '\0' && strchr("()[]{},.:;+-*/^%=<>", c) != NULL;
}

static Token *push_token(Lexer *lx, TokType type, char *text, size_t off, size_t len, int line) {
    lx->toks = vec_grow(lx->toks, &lx->cap, lx->n + 1, sizeof *lx->toks);
    Token *t = &lx->toks[lx->n];
    memset(t, 0, sizeof *t);
    t->type = type;
    t->text = text;
    t->off = off;
    t->len = len;
    t->line = line;
    t->nl_before = lx->nl;
    t->spaces_before = lx->nl ? 0 : lx->spaces;
    if (lx->n > 0 && !lx->nl) lx->toks[lx->n - 1].spaces_after = lx->spaces;
    lx->n++;
    lx->spaces = 0;
    lx->nl = false;
    return t;
}

static char escape_char(char c) {
    switch (c) {
    case 'n':
        return '\n';
    case 't':
        return '\t';
    default:
        return c;
    }
}

// Strings can be delimited by any number of quote characters. A run of N
// quotes opens the string and the next run of N quotes closes it. Two quotes
// are the empty string. A one-quote string that is not closed before the end
// of the line is closed automatically (AQMI).
static void lex_string(Lexer *lx) {
    const char qc = lx->src[lx->i];
    const size_t start = lx->i;
    const int line0 = lx->line;

    size_t j = start;
    while (j < lx->len && lx->src[j] == qc)
        j++;
    const size_t q = j - start;

    if (q == 2) {
        push_token(lx, T_STR, mem_strdup(""), start, 2, line0);
        lx->i = j;
        return;
    }

    // An unclosed one-quote string ends at the end of the line, or just
    // before a trailing // comment.
    size_t stop = lx->len;
    if (q == 1) {
        size_t e = j;
        bool found = false;
        while (e < lx->len && lx->src[e] != '\n') {
            if (lx->src[e] == '\\' && e + 1 < lx->len) {
                e += 2;
                continue;
            }
            if (lx->src[e] == qc) {
                found = true;
                break;
            }
            e++;
        }
        if (!found) {
            for (size_t c = j; c + 1 < e; c++) {
                if (lx->src[c] == '/' && lx->src[c + 1] == '/' &&
                    (c == j || isspace((unsigned char)lx->src[c - 1]))) {
                    stop = c;
                    break;
                }
            }
        }
    }

    StrBuf sb;
    sb_init(&sb);
    bool closed = false;
    size_t k = j;
    while (k < stop) {
        char c = lx->src[k];
        if (c == qc) {
            size_t r = k;
            while (r < lx->len && lx->src[r] == qc)
                r++;
            if (r - k >= q) {
                closed = true;
                k += q;
                break;
            }
            sb_append(&sb, lx->src + k, r - k);
            k = r;
            continue;
        }
        if (c == '\n') {
            if (q == 1) break;
            lx->line++;
        }
        if (c == '\\' && k + 1 < lx->len) {
            sb_putc(&sb, escape_char(lx->src[k + 1]));
            k += 2;
            continue;
        }
        sb_putc(&sb, c);
        k++;
    }

    if (!closed) {
        while (sb.len > 0 && stop < lx->len && isspace((unsigned char)sb.data[sb.len - 1])) {
            sb.data[--sb.len] = '\0';
        }
        if (!lexer_quiet)
            diag_warn(lx->file, line0, "string was not closed; closed automatically (AQMI)");
    }
    push_token(lx, T_STR, sb.data, start, k - start, line0);
    lx->i = k;
}

static void lex_terminator(Lexer *lx) {
    const size_t start = lx->i;
    int count = 0;
    if (lx->src[start] == '!') {
        while (lx->i < lx->len && lx->src[lx->i] == '!') {
            lx->i++;
            count++;
        }
        Token *t = push_token(lx, T_TERM, mem_strdup("!"), start, lx->i - start, lx->line);
        t->prio = count;
    } else if (lx->src[start] == '?') {
        while (lx->i < lx->len && lx->src[lx->i] == '?')
            lx->i++;
        Token *t = push_token(lx, T_TERM, mem_strdup("?"), start, lx->i - start, lx->line);
        t->prio = 1;
        t->debug = true;
    } else {
        while (is_inverted_bang(lx, lx->i)) {
            lx->i += 2;
            count++;
        }
        Token *t = push_token(lx, T_TERM, mem_strdup("\xC2\xA1"), start, lx->i - start, lx->line);
        t->prio = -count;
    }
}

static void lex_operator(Lexer *lx) {
    const char *s = lx->src + lx->i;
    const size_t rem = lx->len - lx->i;
    const char c = s[0];
    size_t n = 1;

    if (c == '=') {
        while (n < rem && n < 4 && s[n] == '=')
            n++;
        if (n == 1 && rem > 1 && s[1] == '>') n = 2;
    } else if ((c == '<' || c == '>') && rem > 1 && s[1] == '=') {
        n = 2;
    } else if ((c == '+' || c == '-') && rem > 1 && (s[1] == c || s[1] == '=')) {
        n = 2;
    } else if ((c == '*' || c == '/') && rem > 1 && s[1] == '=') {
        n = 2;
    }

    push_token(lx, T_OP, mem_strndup(s, n), lx->i, n, lx->line);
    lx->i += n;
}

// RegExp<...>, Regex<...>, RegularExpression<...>: the pattern is raw text.
static bool is_regex_type_name(const char *w, size_t n) {
    const char *s = mem_strndup(w, n);
    size_t i = 0;
    if (n < 5 || strncmp(s, "Reg", 3) != 0) return false;
    i = 3;
    if (strncmp(s + i, "ular", 4) == 0) i += 4;
    if (i < n && (s[i] == 'e' || s[i] == 'E'))
        i++;
    else
        return false;
    if (i < n && s[i] == 'x')
        i++;
    else
        return false;
    if (i == n) return true;
    if (s[i] != 'p') return false;
    i++;
    if (i == n) return true;
    return n - i == 7 && strncmp(s + i, "ression", 7) == 0;
}

// Returns the index just past the closing '>' of `<...>` when what follows it
// is the `=` of the declaration, or 0 if this is not a regex type.
static size_t regex_type_end(const Lexer *lx, size_t open) {
    // A pattern may span lines ((?x) patterns have comments), but not a whole file.
    for (size_t k = open + 1; k < lx->len && k < open + 20000; k++) {
        if (lx->src[k] != '>') continue;
        size_t m = k + 1;
        while (m < lx->len && (lx->src[m] == ' ' || lx->src[m] == '\t'))
            m++;
        if (m < lx->len && lx->src[m] == '=' && !(m + 1 < lx->len && lx->src[m + 1] == '=')) {
            return k + 1;
        }
    }
    return 0;
}

// Anything that is not whitespace, punctuation or a terminator is part of a
// word. That includes digits, letters, emoji and every other Unicode character.
static void lex_word(Lexer *lx) {
    const size_t start = lx->i;
    const bool numlike = isdigit((unsigned char)lx->src[start]) != 0;
    size_t j = start;

    while (j < lx->len) {
        unsigned char d = (unsigned char)lx->src[j];
        if (d == ' ' || d == '\t' || d == '\r' || d == '\n') break;
        if (d == '.' && numlike && j + 1 < lx->len && isdigit((unsigned char)lx->src[j + 1])) {
            j++;
            continue;
        }
        // 1e-5 and 2.5e+3: the sign belongs to the exponent of a number.
        if (numlike && (d == '-' || d == '+') && j > start + 1 && j + 1 < lx->len &&
            (lx->src[j - 1] == 'e' || lx->src[j - 1] == 'E') &&
            (isdigit((unsigned char)lx->src[j - 2]) || lx->src[j - 2] == '.') &&
            isdigit((unsigned char)lx->src[j + 1])) {
            j++;
            continue;
        }
        if (is_punct((char)d) || is_inverted_bang(lx, j)) break;
        j++;
    }

    if (j == start) {
        diag_syntax(lx->file, lx->line, "unexpected character 0x%02x",
                    (unsigned)(unsigned char)lx->src[start]);
    }
    if (j < lx->len && lx->src[j] == '<' && is_regex_type_name(lx->src + start, j - start)) {
        size_t end = regex_type_end(lx, j);
        if (end != 0) j = end;
    }
    push_token(lx, T_WORD, mem_strndup(lx->src + start, j - start), start, j - start, lx->line);
    for (size_t k = start; k < j; k++) {
        if (lx->src[k] == '\n') lx->line++; // a pattern that spans lines
    }
    lx->i = j;
}

// Rich text: <b>name</b> and <i>name</i> are identifiers in their own right,
// different from plain `name`.
static bool try_rich_text(Lexer *lx) {
    const char *s = lx->src;
    const size_t i = lx->i;
    if (i + 3 >= lx->len || (s[i + 1] != 'b' && s[i + 1] != 'i') || s[i + 2] != '>') return false;

    const char tag = s[i + 1];
    size_t j = i + 3;
    while (j < lx->len && !isspace((unsigned char)s[j]) && s[j] != '<' && !is_punct(s[j]) &&
           !is_inverted_bang(lx, j)) {
        j++;
    }
    if (j == i + 3 || j + 3 >= lx->len) return false;
    if (s[j] != '<' || s[j + 1] != '/' || s[j + 2] != tag || s[j + 3] != '>') return false;

    const size_t end = j + 4;
    push_token(lx, T_WORD, mem_strndup(s + i, end - i), i, end - i, lx->line);
    lx->i = end;
    return true;
}

size_t lex_skip_braces(const char *s, size_t len, size_t i) {
    int depth = 0;
    char quote = 0;
    for (; i < len; i++) {
        char c = s[i];
        if (quote) {
            if (c == '\\' && i + 1 < len) {
                i++;
            } else if (c == quote) {
                quote = 0;
            }
        } else if (c == '"' || c == '\'' || c == '`') {
            quote = c;
        } else if (c == '{') {
            depth++;
        } else if (c == '}' && --depth == 0) {
            return i;
        }
    }
    return len;
}

// Returns the index just past the element that starts at s[i] == '<', or 0.
static size_t scan_element(const char *s, size_t len, size_t i) {
    size_t j = i + 1;
    while (j < len && (isalnum((unsigned char)s[j]) || s[j] == '-' || s[j] == '_' || s[j] == ':')) {
        j++;
    }
    if (j == i + 1) return 0;

    char quote = 0;
    for (; j < len; j++) {
        char c = s[j];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '{') { // attr={expression}
            j = lex_skip_braces(s, len, j);
        } else if (c == '>') {
            break;
        }
    }
    if (j >= len) return 0;
    if (s[j - 1] == '/') return j + 1; // <input />

    j++;
    while (j < len) {
        if (s[j] == '{') { // {expression} in the content
            j = lex_skip_braces(s, len, j);
            if (j >= len) return 0;
            j++;
            continue;
        }
        if (s[j] == '<' && j + 1 < len && s[j + 1] == '/') {
            while (j < len && s[j] != '>')
                j++;
            return j < len ? j + 1 : 0;
        }
        if (s[j] == '<' && j + 1 < len && isalpha((unsigned char)s[j + 1])) {
            size_t e = scan_element(s, len, j);
            if (e == 0) return 0;
            j = e;
            continue;
        }
        j++;
    }
    return 0;
}

// DBX (HTML inside the language) is only recognised where an expression
// can start, so that `a <b` is still a comparison.
static bool prev_allows_dbx(const Lexer *lx) {
    if (lx->n == 0 || lx->nl) return true; // the start of a statement or of a line
    const Token *p = &lx->toks[lx->n - 1];
    if (p->type == T_DBX || p->type == T_TERM) return true;
    if (p->type == T_WORD) return strcmp(p->text, "return") == 0;
    if (p->type != T_OP) return false;

    // Any operator or bracket after which an operand is expected.
    static const char *const before_operand[] = {
        "=", "==", "===", "====", "<", ">", "<=", ">=", "+",  "-",  "*",  "/",  "%",
        "^", ";",  "(",   "[",    "{", "}", ",",  ":",  "=>", "+=", "-=", "*=", "/="};
    for (size_t i = 0; i < sizeof before_operand / sizeof *before_operand; i++) {
        if (strcmp(p->text, before_operand[i]) == 0) return true;
    }
    return false;
}

static bool try_dbx(Lexer *lx) {
    if (lx->i + 1 >= lx->len || !isalpha((unsigned char)lx->src[lx->i + 1])) return false;
    if (!prev_allows_dbx(lx)) return false;
    size_t end = scan_element(lx->src, lx->len, lx->i);
    if (end == 0) return false;

    push_token(lx, T_DBX, mem_strndup(lx->src + lx->i, end - lx->i), lx->i, end - lx->i, lx->line);
    for (size_t k = lx->i; k < end; k++) {
        if (lx->src[k] == '\n') lx->line++;
    }
    lx->i = end;
    return true;
}

// Indentation must be a multiple of 3 spaces.
static void lint_indent(const Lexer *lx) {
    if (lx->spaces % 3 != 0 && !lexer_quiet) {
        diag_warn(lx->file, lx->line, "indent of %d spaces; indents must be 3 spaces long",
                  lx->spaces);
    }
}

Token *lex_unit(const char *file, const char *src, size_t len, int first_line, size_t *count) {
    Lexer lx = {.file = file, .src = src, .len = len, .line = first_line, .nl = true};
    bool line_start = true;

    while (lx.i < len) {
        const char c = src[lx.i];

        if (c == '\n') {
            lx.line++;
            lx.nl = true;
            lx.spaces = 0;
            lx.i++;
            line_start = true;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r') {
            lx.spaces++;
            lx.i++;
            continue;
        }
        if (c == '/' && lx.i + 1 < len && src[lx.i + 1] == '/') {
            while (lx.i < len && src[lx.i] != '\n')
                lx.i++;
            continue;
        }

        if (line_start) {
            lint_indent(&lx);
            line_start = false;
        }

        if (c == '<' && (try_rich_text(&lx) || try_dbx(&lx))) {
            continue;
        }

        if (c == '"' || c == '\'') {
            lex_string(&lx);
        } else if (c == '!' || c == '?' || is_inverted_bang(&lx, lx.i)) {
            lex_terminator(&lx);
        } else if (is_op_char(c)) {
            lex_operator(&lx);
        } else {
            lex_word(&lx);
        }
    }

    push_token(&lx, T_EOF, mem_strdup(""), len, 0, lx.line);
    *count = lx.n;
    return lx.toks;
}
