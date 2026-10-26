// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "parser.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "diag.h"
#include "lexer.h"
#include "rx.h"
#include "util.h"

#define MAX_NEST 600 // deepest nesting of expressions and blocks we accept
#define ARITY_UNKNOWN (-2)
#define ARITY_VARIADIC (-1)

typedef struct {
    const char *name;
    int arity;
} FuncInfo;

typedef struct {
    FuncInfo *items;
    size_t n;
    size_t cap;
} FuncTable;

// The functions of *every* unit (file) of the program, so that a function
// imported from another file can be called without parentheses too.
static FuncTable global_funcs;

typedef struct {
    const char *file;
    const char *src;
    Token *t;
    size_t n;
    size_t pos;
    int depth;        // > 0 while inside (), [] or an object literal: newlines are ignored
    FuncTable *funcs; // functions of this unit, for calls written without parentheses
    int abi_line;     // line of the last "missing bracket" warning, to avoid repeating it
    int nest;         // current nesting depth, to fail cleanly instead of overflowing the stack
} Parser;

static Node *parse_expr(Parser *p, int min_bp);
static Node *parse_expr_from(Parser *p, Node *left, int min_bp);
static Node *parse_statement(Parser *p);
static Node *parse_block(Parser *p);
static Op assign_op(const Token *t);
static bool is_assignable(const Node *n);

static void enter(Parser *p) {
    if (++p->nest > MAX_NEST) {
        diag_syntax(p->file, p->t[p->pos].line, "code is nested too deeply");
    }
}

// ---------------------------------------------------------------- tokens

static Token *peek(Parser *p) {
    return &p->t[p->pos];
}

static Token *peek_at(Parser *p, size_t k) {
    size_t i = p->pos + k;
    if (i >= p->n) i = p->n - 1;
    return &p->t[i];
}

static Token *advance(Parser *p) {
    Token *t = &p->t[p->pos];
    if (t->type != T_EOF) p->pos++;
    return t;
}

static bool is_op(const Token *t, const char *s) {
    return t->type == T_OP && strcmp(t->text, s) == 0;
}

static bool is_word(const Token *t, const char *s) {
    return t->type == T_WORD && strcmp(t->text, s) == 0;
}

static const char *describe(const Token *t) {
    if (t->type == T_EOF) return "end of file";
    return t->text;
}

static void expect_op(Parser *p, const char *op) {
    const Token *t = peek(p);
    if (!is_op(t, op)) {
        diag_syntax(p->file, t->line, "expected '%s' but found '%s'", op, describe(t));
    }
    advance(p);
}

// Where a closing bracket may be missing: the end of the file, of the
// statement or of the line.
static bool may_close_here(const Parser *p, const Token *t) {
    (void)p;
    return t->type == T_EOF || t->type == T_TERM || t->nl_before || is_op(t, "}");
}

// A missing closing bracket is inserted for you (ABI).
static void expect_close(Parser *p, const char *op) {
    const Token *t = peek(p);
    if (is_op(t, op)) {
        advance(p);
    } else if (may_close_here(p, t)) {
        if (p->abi_line != t->line) {
            diag_warn(p->file, t->line, "missing '%s' inserted automatically (ABI)", op);
            p->abi_line = t->line;
        }
    } else {
        diag_syntax(p->file, t->line, "expected '%s' but found '%s'", op, describe(t));
    }
}

// Parentheses do nothing in Gulf of Mexico: they are whitespace.
static void skip_parens(Parser *p) {
    while (is_op(peek(p), "(") || is_op(peek(p), ")"))
        advance(p);
}

// ---------------------------------------------------------------- functions

static bool is_function_keyword(const char *w) {
    // Any non-empty subsequence of "function" counts: f, fn, fun, func, ...
    const char *f = "function";
    size_t k = 0;
    for (; *f && w[k]; f++) {
        if (w[k] == *f) k++;
    }
    return w[0] != '\0' && w[k] == '\0';
}

static bool is_keyword_name(const char *w) {
    static const char *const names[] = {"const",  "var",      "if",        "else",    "when",
                                        "return", "class",    "className", "delete",  "reverse",
                                        "new",    "function", "previous",  "current", "next",
                                        "export", "import",   "async"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        if (strcmp(w, names[i]) == 0) return true;
    }
    return false;
}

static void add_func(FuncTable *t, const char *name, int arity) {
    for (size_t i = 0; i < t->n; i++) {
        if (strcmp(t->items[i].name, name) == 0) {
            t->items[i].arity = arity;
            return;
        }
    }
    t->items = vec_grow(t->items, &t->cap, t->n + 1, sizeof *t->items);
    t->items[t->n++] = (FuncInfo){mem_strdup(name), arity};
}

static int table_arity(const FuncTable *t, const char *name) {
    for (size_t i = 0; i < t->n; i++) {
        if (strcmp(t->items[i].name, name) == 0) return t->items[i].arity;
    }
    return ARITY_UNKNOWN;
}

// The functions that are built in, then this unit's own, then the other units'.
static int func_arity(const Parser *p, const char *name) {
    if (strcmp(name, "print") == 0) return ARITY_VARIADIC;
    if (strcmp(name, "use") == 0 || strcmp(name, "requestAnimationFrame") == 0) return 1;
    if (strcmp(name, "addEventListener") == 0) return 2;
    int arity = table_arity(p->funcs, name);
    return arity != ARITY_UNKNOWN ? arity : table_arity(&global_funcs, name);
}

// Finds every `function name(a, b)` up front, so that `add 3, 2` knows that
// add takes two arguments, even if it is declared further down.
static void prescan_functions(const Parser *p, FuncTable *into) {
    for (size_t i = 0; i + 2 < p->n; i++) {
        size_t j = i;
        if (is_word(&p->t[j], "async")) j++;
        const Token *kw = &p->t[j];
        if (kw->type != T_WORD || !is_function_keyword(kw->text)) continue;
        if (j + 2 >= p->n || p->t[j + 1].type != T_WORD || !is_op(&p->t[j + 2], "(")) continue;

        int arity = 0;
        size_t k = j + 3;
        if (k < p->n && !is_op(&p->t[k], ")")) arity = 1;
        for (; k < p->n && !is_op(&p->t[k], ")") && p->t[k].type != T_EOF; k++) {
            if (is_op(&p->t[k], ",")) arity++;
        }
        add_func(into, p->t[j + 1].text, arity);
    }
}

// ---------------------------------------------------------------- strings

static size_t currency_len(const char *s) {
    static const char *const symbols[] = {
        "$",           "\xC2\xA3", "\xC2\xA5", "\xE2\x82\xAC", "\xE2\x82\xB9", "\xE2\x82\xA9",
        "\xE2\x82\xBD"};
    for (size_t i = 0; i < sizeof symbols / sizeof *symbols; i++) {
        size_t l = strlen(symbols[i]);
        if (strncmp(s, symbols[i], l) == 0) return l;
    }
    return 0;
}

// {player$name}: a currency symbol in the middle of the braces sits in the
// decimal-separator position, and works as member access.
static bool has_inner_currency(const char *s, size_t len) {
    for (size_t i = 1; i + 1 < len; i++) {
        size_t cl = currency_len(s + i);
        if (cl > 0 && i + cl < len && !isspace((unsigned char)s[i - 1]) &&
            !isspace((unsigned char)s[i + cl])) {
            return true;
        }
    }
    return false;
}

// Parses `copy` (len bytes) as one expression.
static Node *parse_source(const Parser *p, char *copy, size_t len, int line) {
    size_t n = 0;
    Token *toks = lex_unit(p->file, copy, len, line, &n);
    Parser sub = {.file = p->file,
                  .src = copy,
                  .t = toks,
                  .n = n,
                  .pos = 0,
                  .depth = 1,
                  .funcs = p->funcs,
                  .abi_line = -1,
                  .nest = p->nest};
    Node *e = parse_expr(&sub, 0);
    if (peek(&sub)->type != T_EOF) {
        diag_syntax(p->file, line, "unexpected '%s' inside {...}", describe(peek(&sub)));
    }
    return e;
}

// The expression inside a string's {...}; a currency symbol in the middle
// of the braces works as member access: {player$name}.
static Node *parse_embedded(const Parser *p, const char *text, size_t len, int line) {
    while (len > 0 && isspace((unsigned char)text[0])) { // ${ name } is fine too
        text++;
        len--;
    }
    StrBuf fixed;
    sb_init(&fixed);
    for (size_t i = 0; i < len;) {
        size_t cl = currency_len(text + i);
        if (cl > 0) {
            sb_putc(&fixed, '.');
            i += cl;
        } else {
            sb_putc(&fixed, text[i++]);
        }
    }
    return parse_source(p, fixed.data, fixed.len, line);
}

static void flush_literal(Node *interp, StrBuf *lit, int line) {
    if (lit->len == 0) return;
    Node *s = node_new(N_STR, line);
    s->text = mem_strndup(lit->data, lit->len);
    node_push(interp, s);
    sb_init(lit);
}

// Interpolation: ${x}, £{x}, ¥{x}, {x}€ ... any currency symbol directly
// before or after the braces.
static Node *string_node(const Parser *p, const Token *tok) {
    const char *s = tok->text;
    const size_t len = strlen(s);
    Node *interp = node_new(N_INTERP, tok->line);
    StrBuf lit;
    sb_init(&lit);
    bool any = false;

    size_t i = 0;
    while (i < len) {
        size_t cl = currency_len(s + i);
        size_t open = (size_t)-1;
        if (cl > 0 && s[i + cl] == '{') {
            open = i + cl;
        } else if (s[i] == '{') {
            open = i;
        }
        if (open != (size_t)-1) {
            const char *close = strchr(s + open + 1, '}');
            if (close) {
                size_t cpos = (size_t)(close - s);
                size_t end = cpos + 1;
                bool ok = open != i;
                if (!ok) {
                    size_t after = currency_len(s + end);
                    if (after > 0) {
                        ok = true;
                        end += after;
                    } else if (has_inner_currency(s + open + 1, cpos - open - 1)) {
                        ok = true;
                    }
                }
                if (ok) {
                    flush_literal(interp, &lit, tok->line);
                    node_push(interp, parse_embedded(p, s + open + 1, cpos - open - 1, tok->line));
                    any = true;
                    i = end;
                    continue;
                }
            }
        }
        sb_putc(&lit, s[i]);
        i++;
    }

    if (!any) {
        Node *plain = node_new(N_STR, tok->line);
        plain->text = mem_strdup(s);
        return plain;
    }
    flush_literal(interp, &lit, tok->line);
    return interp;
}

// ---------------------------------------------------------------- DBX

// Turns an embedded element into pieces of text and {expressions}. `class` and
// `className` are keywords of the language and may not be used as attributes;
// `htmlClassName` becomes `class`. An attribute written as attr={x} gets quotes.
static void dbx_expression(const Parser *p, Node *interp, StrBuf *lit, const Token *t,
                           const char *text, size_t len, bool quote_it) {
    if (quote_it) sb_putc(lit, '"');
    flush_literal(interp, lit, t->line);
    Node *html = node_new(N_HTML, t->line); // the value is escaped when it is inserted
    html->a = parse_source(p, mem_strndup(text, len), len, t->line);
    html->is_attr = quote_it;
    node_push(interp, html);
    if (quote_it) sb_putc(lit, '"');
}

static void dbx_element(const Parser *p, Node *interp, StrBuf *lit, const Token *t) {
    const char *s = t->text;
    const size_t len = strlen(s);
    bool in_tag = false;
    char quote = 0;

    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (c == '{' && !quote) {
            size_t close = lex_skip_braces(s, len, i);
            if (close < len) {
                bool attribute = in_tag && lit->len > 0 && lit->data[lit->len - 1] == '=';
                dbx_expression(p, interp, lit, t, s + i + 1, close - i - 1, attribute);
                i = close;
                continue;
            }
        }
        if (!in_tag) {
            if (c == '<') in_tag = true;
            sb_putc(lit, c);
            continue;
        }
        if (quote) {
            if (c == quote) quote = 0;
            sb_putc(lit, c);
            continue;
        }
        if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            in_tag = false;
        } else if (i > 0 && isspace((unsigned char)s[i - 1])) {
            if (strncmp(s + i, "htmlClassName=", 14) == 0) {
                sb_puts(lit, "class=");
                i += 13;
                continue;
            }
            if (strncmp(s + i, "className=", 10) == 0 || strncmp(s + i, "class=", 6) == 0) {
                diag_syntax(p->file, t->line,
                            "'class' and 'className' are keywords and cannot be used in DBX; "
                            "use htmlClassName instead");
            }
        }
        sb_putc(lit, c);
    }
}

// ---------------------------------------------------------------- expressions

static Node *parse_primary(Parser *p);

static void parse_args(Parser *p, Node *call) {
    p->depth++;
    if (peek(p)->type == T_EOF) {
        // AI: incomplete code is handed over to the (imaginary) maintainers.
        diag_warn(p->file, peek(p)->line, "incomplete code was queued for Lu Wilson (AI)");
    }
    while (!is_op(peek(p), ")") && peek(p)->type != T_EOF) {
        node_push(call, parse_expr(p, 0));
        if (is_op(peek(p), ",")) {
            advance(p);
        } else if (!is_op(peek(p), ")") && !may_close_here(p, peek(p))) {
            diag_syntax(p->file, peek(p)->line, "expected ',' or ')' but found '%s'",
                        describe(peek(p)));
        } else {
            break;
        }
    }
    expect_close(p, ")");
    p->depth--;
}

static bool is_arg_start(const Token *t) {
    if (t->type == T_STR) return true;
    return t->type == T_WORD && !is_keyword_name(t->text);
}

// Is a call written without parentheses coming up: `add 3, 2` or `add)3, 2(`?
static bool juxtaposed_call_ahead(Parser *p) {
    const Token *t = peek(p);
    if (t->nl_before && p->depth == 0) return false;
    if (is_op(t, "(")) return false; // an ordinary call

    size_t k = 0;
    if (is_op(t, ")")) {
        if (p->depth > 0) return false; // that bracket belongs to an enclosing group
        while (is_op(peek_at(p, k), ")") || is_op(peek_at(p, k), "("))
            k++;
        if (peek_at(p, k)->nl_before) return false;
    }
    return is_arg_start(peek_at(p, k));
}

// The number of arguments a function takes tells us where its call ends,
// so that `add 3, add 5, 6` means add(3, add(5, 6)).
static Node *parse_juxtaposed(Parser *p, Node *callee, int arity) {
    Node *call = node_new(N_CALL, callee->line);
    call->a = callee;
    skip_parens(p);
    for (int i = 0; arity == ARITY_VARIADIC || i < arity; i++) {
        node_push(call, parse_expr(p, 0));
        if (!is_op(peek(p), ",")) break;
        advance(p);
    }
    return call;
}

static bool is_callable(const Node *e) {
    if (e->kind == N_WORD) return !isdigit((unsigned char)e->text[0]);
    return e->kind == N_MEMBER || e->kind == N_CALL || e->kind == N_INDEX;
}

static Node *parse_postfix(Parser *p) {
    Node *e = parse_primary(p);

    if (e->kind == N_WORD) {
        int arity = func_arity(p, e->text);
        if (arity != ARITY_UNKNOWN && juxtaposed_call_ahead(p)) {
            // The call ends where its arguments end; a bracket after it is
            // just whitespace, not another call.
            return parse_juxtaposed(p, e, arity);
        }
    }

    for (;;) {
        Token *t = peek(p);
        if (t->nl_before && p->depth == 0) break;

        if (is_op(t, "(") && is_callable(e)) {
            advance(p);
            Node *call = node_new(N_CALL, t->line);
            call->a = e;
            parse_args(p, call);
            e = call;
        } else if (is_op(t, "[")) {
            advance(p);
            p->depth++;
            Node *idx = node_new(N_INDEX, t->line);
            idx->a = e;
            if (is_op(peek(p), "]")) {
                idx->b = NULL; // `Char[]`: an array type
            } else {
                idx->b = parse_expr(p, 0);
            }
            expect_close(p, "]");
            p->depth--;
            e = idx;
        } else if (is_op(t, ".")) {
            advance(p);
            Token *name = peek(p);
            if (name->type != T_WORD) {
                diag_syntax(p->file, name->line, "expected a member name after '.'");
            }
            advance(p);
            Node *m = node_new(N_MEMBER, t->line);
            m->a = e;
            m->text = name->text;
            e = m;
        } else if (is_op(t, "++") || is_op(t, "--")) {
            advance(p);
            Node *post = node_new(N_POSTFIX, t->line);
            post->op = t->text[0] == '+' ? OP_INC : OP_DEC;
            post->a = e;
            e = post;
        } else {
            break;
        }
    }
    return e;
}

static Node *parse_unary(Parser *p) {
    Token *t = peek(p);
    if (is_word(t, "await") && !peek_at(p, 1)->nl_before &&
        (peek_at(p, 1)->type == T_WORD || peek_at(p, 1)->type == T_STR ||
         is_op(peek_at(p, 1), "("))) {
        advance(p); // `await x` is just x: waiting happens inside `next`
        return parse_unary(p);
    }
    if (is_op(t, ";") || is_op(t, "-")) {
        advance(p);
        Node *u = node_new(N_UNARY, t->line);
        u->op = t->text[0] == ';' ? OP_NOT : OP_NEG;
        enter(p);
        u->a = parse_unary(p);
        p->nest--;
        return u;
    }
    return parse_postfix(p);
}

static Node *parse_array(Parser *p, const Token *open) {
    Node *arr = node_new(N_ARRAY, open->line);
    p->depth++;
    while (!is_op(peek(p), "]") && peek(p)->type != T_EOF) {
        node_push(arr, parse_expr(p, 0));
        if (is_op(peek(p), ",")) {
            advance(p);
        } else if (!is_op(peek(p), "]") && !may_close_here(p, peek(p))) {
            diag_syntax(p->file, peek(p)->line, "expected ',' or ']' but found '%s'",
                        describe(peek(p)));
        } else {
            break;
        }
    }
    expect_close(p, "]");
    p->depth--;
    return arr;
}

static Node *parse_object(Parser *p, const Token *open) {
    Node *obj = node_new(N_OBJECT, open->line);
    p->depth++;
    while (!is_op(peek(p), "}") && peek(p)->type != T_EOF) {
        Token *key = advance(p);
        if (key->type != T_WORD && key->type != T_STR) {
            diag_syntax(p->file, key->line, "expected an object key but found '%s'", describe(key));
        }
        Node *k = node_new(N_STR, key->line);
        k->text = key->text;
        node_push(obj, k);
        expect_op(p, ":");
        node_push(obj, parse_expr(p, 0));
        if (is_op(peek(p), ",")) advance(p);
    }
    if (is_op(peek(p), "}")) {
        advance(p);
    } else {
        diag_warn(p->file, peek(p)->line, "missing '}' inserted automatically (ABI)");
    }
    p->depth--;
    return obj;
}

// After the '(': is this `a, b) =>`, the start of a lambda?
static bool lambda_ahead(Parser *p) {
    size_t k = 0;
    for (;;) {
        const Token *t = peek_at(p, k);
        if (is_op(t, ")")) break;
        if (t->type != T_WORD && !is_op(t, ",")) return false;
        k++;
    }
    return is_op(peek_at(p, k + 1), "=>");
}

// The right-hand side of an assignment, or the body of `(e) => x = e`. It may
// be an assignment itself, so `x = y = 3` sets both.
static Node *parse_assign_value(Parser *p) {
    const Token *first = peek(p);
    if (first->type == T_WORD || first->type == T_STR) {
        Node *lhs = parse_postfix(p);
        Op aop = assign_op(peek(p));
        if (aop != OP_NONE && is_assignable(lhs)) {
            advance(p);
            Node *a = node_new(S_ASSIGN, first->line);
            a->op = aop;
            a->a = lhs;
            a->b = parse_assign_value(p);
            return a;
        }
        return parse_expr_from(p, lhs, 0);
    }
    return parse_expr(p, 0);
}

static Node *parse_lambda(Parser *p, const Token *open) {
    Node *n = node_new(N_LAMBDA, open->line);
    n->text = mem_strdup("lambda");
    while (!is_op(peek(p), ")")) {
        Token *param = advance(p);
        if (param->type == T_WORD) {
            Node *w = node_new(N_WORD, param->line);
            w->text = param->text;
            node_push(n, w);
        }
    }
    advance(p); // ')'
    expect_op(p, "=>");
    if (is_op(peek(p), "{")) {
        n->a = parse_block(p);
    } else {
        n->expr_body = true;
        n->a = parse_assign_value(p);
    }
    return n;
}

static Node *parse_primary(Parser *p) {
    Token *t = advance(p);

    switch (t->type) {
    case T_STR:
        return string_node(p, t);

    case T_DBX: {
        Node *interp = node_new(N_INTERP, t->line);
        interp->is_dbx = true;
        StrBuf lit;
        sb_init(&lit);
        dbx_element(p, interp, &lit, t);
        while (peek(p)->type == T_DBX) { // siblings: <label>..</label> <input />
            sb_putc(&lit, '\n');
            dbx_element(p, interp, &lit, advance(p));
        }
        flush_literal(interp, &lit, t->line);
        return interp;
    }

    case T_WORD: {
        if (strcmp(t->text, "new") == 0 && peek(p)->type == T_WORD) {
            Node *n = node_new(N_NEW, t->line);
            n->kw = "new";
            n->text = advance(p)->text;
            if (is_op(peek(p), "(")) {
                advance(p);
                parse_args(p, n);
            }
            return n;
        }
        if ((strcmp(t->text, "previous") == 0 || strcmp(t->text, "current") == 0 ||
             strcmp(t->text, "next") == 0) &&
            peek(p)->type == T_WORD && !peek(p)->nl_before) {
            Node *n = node_new(N_PREV, t->line);
            n->kw = t->text;
            n->text = t->text;
            Token *name = advance(p);
            n->a = node_new(N_WORD, name->line);
            n->a->text = name->text;
            return n;
        }
        Node *w = node_new(N_WORD, t->line);
        w->text = t->text;
        return w;
    }

    case T_OP:
        if (strcmp(t->text, "(") == 0) {
            if (lambda_ahead(p)) return parse_lambda(p, t);
            p->depth++;
            Node *e = parse_expr(p, 0);
            expect_close(p, ")");
            p->depth--;
            return e;
        }
        if (strcmp(t->text, "[") == 0) return parse_array(p, t);
        if (strcmp(t->text, "{") == 0) return parse_object(p, t);
        diag_syntax(p->file, t->line, "unexpected '%s'", t->text);

    case T_EOF: {
        diag_warn(p->file, t->line, "incomplete code was queued for Lu Wilson (AI)");
        Node *w = node_new(N_WORD, t->line);
        w->text = mem_strdup("undefined");
        return w;
    }

    case T_TERM:
        diag_syntax(p->file, t->line, "unexpected '%s'", t->text);
    }
    diag_syntax(p->file, t->line, "unexpected token");
}

// Operator spacing decides precedence: the fewer spaces around an operator,
// the tighter it binds. Ties are resolved with the usual precedence.
static Op binary_op(const Token *t, int *std) {
    if (t->type != T_OP) return OP_NONE;
    const char *s = t->text;
    if (strcmp(s, "^") == 0) {
        *std = 14;
        return OP_POW;
    }
    if (strcmp(s, "*") == 0) {
        *std = 12;
        return OP_MUL;
    }
    if (strcmp(s, "/") == 0) {
        *std = 12;
        return OP_DIV;
    }
    if (strcmp(s, "%") == 0) {
        *std = 12;
        return OP_MOD;
    }
    if (strcmp(s, "+") == 0) {
        *std = 10;
        return OP_ADD;
    }
    if (strcmp(s, "-") == 0) {
        *std = 10;
        return OP_SUB;
    }
    if (strcmp(s, "<") == 0) {
        *std = 8;
        return OP_LT;
    }
    if (strcmp(s, ">") == 0) {
        *std = 8;
        return OP_GT;
    }
    if (strcmp(s, "<=") == 0) {
        *std = 8;
        return OP_LE;
    }
    if (strcmp(s, ">=") == 0) {
        *std = 8;
        return OP_GE;
    }
    if (strcmp(s, "=") == 0) {
        *std = 6;
        return OP_EQ1;
    }
    if (strcmp(s, "==") == 0) {
        *std = 6;
        return OP_EQ2;
    }
    if (strcmp(s, "===") == 0) {
        *std = 6;
        return OP_EQ3;
    }
    if (strcmp(s, "====") == 0) {
        *std = 6;
        return OP_EQ4;
    }
    return OP_NONE;
}

static Node *parse_expr_from(Parser *p, Node *left, int min_bp) {
    for (;;) {
        const Token *t = peek(p);
        if (t->nl_before && p->depth == 0) break;
        int std = 0;
        Op op = binary_op(t, &std);
        if (op == OP_NONE) break;

        int spaces = t->spaces_before + t->spaces_after;
        if (spaces > 50) spaces = 50;
        int bp = (60 - spaces) * 16 + std;
        if (bp < min_bp) break;

        advance(p);
        Node *right = parse_expr(p, op == OP_POW ? bp : bp + 1);
        Node *n = node_new(N_BINARY, t->line);
        n->op = op;
        n->a = left;
        n->b = right;
        left = n;
    }
    return left;
}

static Node *parse_expr(Parser *p, int min_bp) {
    enter(p);
    Node *e = parse_expr_from(p, parse_unary(p), min_bp);
    p->nest--;
    return e;
}

// ---------------------------------------------------------------- statements

// A statement ends with one or more '!' (priority), '?' (debug) or '¡'
// (negative priority). When it is missing, it is inserted for you (AEMI).
// Stray parentheses before the end are just whitespace.
static void end_stmt(Parser *p, Node *n) {
    skip_parens(p);
    const Token *t = peek(p);
    if (t->type == T_TERM) {
        n->priority = t->prio;
        n->debug = t->debug;
        advance(p);
    } else if (t->type == T_EOF || t->nl_before || is_op(t, "}")) {
        n->priority = 1;
    } else {
        diag_syntax(p->file, t->line, "expected '!' at the end of the statement but found '%s'",
                    describe(t));
    }
}

static bool is_decl_start(Parser *p) {
    const Token *a = peek(p);
    const Token *b = peek_at(p, 1);
    return (is_word(a, "const") || is_word(a, "var")) && (is_word(b, "const") || is_word(b, "var"));
}

static void parse_lifetime(Parser *p, Node *n) {
    advance(p); // '<'
    bool negative = false;
    if (is_op(peek(p), "-")) {
        negative = true;
        advance(p);
    }
    Token *t = advance(p);
    if (t->type != T_WORD) {
        diag_syntax(p->file, t->line, "expected a lifetime such as <2>, <20s> or <Infinity>");
    }
    if (strcmp(t->text, "Infinity") == 0) {
        n->life_kind = LIFE_FOREVER;
    } else {
        char *end = NULL;
        double v = strtod(t->text, &end);
        if (end == t->text) {
            diag_syntax(p->file, t->line, "invalid lifetime '%s'", t->text);
        }
        if (*end == '\0') {
            n->life_kind = LIFE_LINES;
            n->life_val = negative ? -v : v;
        } else {
            n->life_kind = LIFE_SECONDS;
            if (negative) {
                diag_syntax(p->file, t->line, "a negative lifetime has to be counted in lines");
            }
            if (strcmp(end, "s") == 0) {
                n->life_val = v;
            } else if (strcmp(end, "ms") == 0) {
                n->life_val = v / 1000.0;
            } else if (strcmp(end, "m") == 0) {
                n->life_val = v * 60.0;
            } else if (strcmp(end, "h") == 0) {
                n->life_val = v * 3600.0;
            } else {
                diag_syntax(p->file, t->line, "unknown lifetime unit '%s'", end);
            }
        }
    }
    if (!is_op(peek(p), ">")) {
        diag_syntax(p->file, peek(p)->line, "expected '>' after the lifetime");
    }
    advance(p);
}

// [a, [b, c]]: names to take apart an array (or a signal) into.
static Node *parse_pattern(Parser *p) {
    const Token *open = advance(p); // '['
    Node *pat = node_new(N_ARRAY, open->line);
    while (!is_op(peek(p), "]") && peek(p)->type != T_EOF) {
        if (is_op(peek(p), "[")) {
            node_push(pat, parse_pattern(p));
        } else {
            Token *name = advance(p);
            if (name->type != T_WORD) {
                diag_syntax(p->file, name->line, "expected a name but found '%s'", describe(name));
            }
            Node *w = node_new(N_WORD, name->line);
            w->text = name->text;
            node_push(pat, w);
        }
        if (is_op(peek(p), ",")) advance(p);
    }
    expect_close(p, "]");
    return pat;
}

static Node *parse_decl(Parser *p) {
    Token *first = advance(p);
    Token *second = advance(p);
    Node *n = node_new(S_DECL, first->line);
    n->kw = first->text;
    n->can_reassign = strcmp(first->text, "var") == 0;
    n->can_mutate = strcmp(second->text, "var") == 0;

    if (is_word(peek(p), "const") && peek_at(p, 1)->type != T_OP) {
        advance(p);
        n->eternal = true; // const const const: global, immutable, forever
    }

    if (is_op(peek(p), "[")) {
        n->b = parse_pattern(p);
    } else {
        Token *name = advance(p);
        if (name->type != T_WORD && name->type != T_STR) {
            diag_syntax(p->file, name->line, "expected a variable name but found '%s'",
                        describe(name));
        }
        n->text = name->text;

        const Token *t = peek(p);
        if (is_op(t, "<") && t->spaces_before == 0) parse_lifetime(p, n);
    }

    if (is_op(peek(p), ":")) { // type annotations are parsed, and mostly ignored
        advance(p);
        while (!is_op(peek(p), "=") && peek(p)->type != T_TERM && peek(p)->type != T_EOF) {
            Token *ty = advance(p);
            const char *lt = ty->type == T_WORD && strncmp(ty->text, "Reg", 3) == 0
                                 ? strchr(ty->text, '<')
                                 : NULL;
            size_t tl = strlen(ty->text);
            if (lt && ty->text[tl - 1] == '>') {
                n->text2 = mem_strndup(lt + 1, (size_t)(ty->text + tl - 1 - (lt + 1)));
                char why[100];
                Rx *re = rx_compile(n->text2, why, sizeof why);
                if (!re) {
                    diag_syntax(p->file, ty->line,
                                "invalid regular expression in the type of '%s': %s",
                                n->text ? n->text : "?", why);
                }
                rx_free(re);
            }
        }
    }

    expect_op(p, "=");
    n->a = parse_expr(p, 0);
    end_stmt(p, n);
    return n;
}

static Node *parse_function(Parser *p) {
    const Token *kw = advance(p);
    Token *name = advance(p);
    Node *n = node_new(S_FUNC, kw->line);
    n->kw = "function";
    n->text = name->text;

    expect_op(p, "(");
    while (!is_op(peek(p), ")") && peek(p)->type != T_EOF) {
        Token *param = advance(p);
        if (param->type != T_WORD) {
            diag_syntax(p->file, param->line, "expected a parameter name but found '%s'",
                        describe(param));
        }
        Node *w = node_new(N_WORD, param->line);
        w->text = param->text;
        node_push(n, w);
        if (is_op(peek(p), ":")) { // parameter type annotation: ignored
            while (!is_op(peek(p), ",") && !is_op(peek(p), ")") && peek(p)->type != T_EOF) {
                advance(p);
            }
        }
        if (is_op(peek(p), ",")) advance(p);
    }
    expect_close(p, ")");
    expect_op(p, "=>");

    if (is_op(peek(p), "{")) {
        n->a = parse_block(p);
    } else {
        n->expr_body = true;
        n->a = parse_expr(p, 0);
        end_stmt(p, n);
    }
    return n;
}

static Node *parse_body(Parser *p) {
    if (is_op(peek(p), "{")) return parse_block(p);
    Node *blk = node_new(S_BLOCK, peek(p)->line);
    node_push(blk, parse_statement(p));
    return blk;
}

static Node *parse_if(Parser *p) {
    const Token *kw = advance(p);
    Node *n = node_new(S_IF, kw->line);
    n->kw = "if";
    n->a = parse_expr(p, 0);
    n->b = parse_body(p);
    if (is_word(peek(p), "else")) {
        advance(p);
        if (is_word(peek(p), "if")) {
            n->c = parse_if(p);
        } else {
            n->c = parse_body(p);
        }
    }
    return n;
}

static Node *parse_when(Parser *p) {
    const Token *kw = advance(p);
    Node *n = node_new(S_WHEN, kw->line);
    n->kw = "when";
    n->a = parse_expr(p, 0);
    n->b = parse_body(p);
    return n;
}

static Node *parse_return(Parser *p) {
    const Token *kw = advance(p);
    Node *n = node_new(S_RETURN, kw->line);
    n->kw = "return";
    const Token *t = peek(p);
    if (t->type != T_TERM && t->type != T_EOF && !t->nl_before && !is_op(t, "}")) {
        n->a = parse_expr(p, 0);
    }
    end_stmt(p, n);
    return n;
}

static Node *parse_delete(Parser *p) {
    const Token *kw = advance(p);
    Node *n = node_new(S_DELETE, kw->line);
    n->kw = "delete";
    Token *t = peek(p);
    if (t->type == T_WORD && is_keyword_name(t->text)) {
        n->text = t->text;
        advance(p);
    } else {
        n->a = parse_expr(p, 0);
    }
    end_stmt(p, n);
    return n;
}

static Node *parse_class(Parser *p) {
    const Token *kw = advance(p);
    Node *n = node_new(S_CLASS, kw->line);
    n->kw = kw->text;
    Token *name = advance(p);
    if (name->type != T_WORD) {
        diag_syntax(p->file, name->line, "expected a class name but found '%s'", describe(name));
    }
    n->text = name->text;
    n->a = parse_block(p);
    return n;
}

static Node *parse_export(Parser *p) {
    const Token *kw = advance(p);
    Node *n = node_new(S_EXPORT, kw->line);
    n->kw = "export";
    Token *name = advance(p);
    if (name->type != T_WORD) {
        diag_syntax(p->file, name->line, "expected a name to export");
    }
    n->text = name->text;
    if (!is_word(peek(p), "to")) {
        diag_syntax(p->file, peek(p)->line, "expected 'to' after the exported name");
    }
    advance(p);
    Token *target = advance(p);
    if (target->type != T_STR && target->type != T_WORD) {
        diag_syntax(p->file, target->line, "expected a file name after 'to'");
    }
    n->text2 = target->text;
    end_stmt(p, n);
    return n;
}

static Node *parse_import(Parser *p) {
    const Token *kw = advance(p);
    Node *n = node_new(S_IMPORT, kw->line);
    n->kw = "import";
    Token *name = advance(p);
    if (name->type != T_WORD) {
        diag_syntax(p->file, name->line, "expected a name to import");
    }
    n->text = name->text;
    end_stmt(p, n);
    return n;
}

static Op assign_op(const Token *t) {
    if (t->type != T_OP) return OP_NONE;
    if (strcmp(t->text, "=") == 0) return OP_SET;
    if (strcmp(t->text, "+=") == 0) return OP_ADD;
    if (strcmp(t->text, "-=") == 0) return OP_SUB;
    if (strcmp(t->text, "*=") == 0) return OP_MUL;
    if (strcmp(t->text, "/=") == 0) return OP_DIV;
    return OP_NONE;
}

static bool is_assignable(const Node *n) {
    return n->kind == N_WORD || n->kind == N_INDEX || n->kind == N_MEMBER || n->kind == N_CALL;
}

// `a = b` is an assignment when `a` is a variable and an equality test
// otherwise; the interpreter decides, because variables can be named 3.
static Node *parse_simple(Parser *p) {
    const Token *first = peek(p);
    Node *lhs = NULL;
    if ((first->type == T_WORD && !is_word(first, "await")) || first->type == T_STR ||
        is_op(first, "(")) {
        lhs = parse_postfix(p);
        Op aop = assign_op(peek(p));
        if (aop != OP_NONE && !peek(p)->nl_before && is_assignable(lhs)) {
            advance(p);
            Node *n = node_new(S_ASSIGN, first->line);
            n->op = aop;
            n->a = lhs;
            n->b = parse_assign_value(p);
            end_stmt(p, n);
            return n;
        }
    }
    Node *n = node_new(S_EXPR, first->line);
    n->a = lhs ? parse_expr_from(p, lhs, 0) : parse_expr(p, 0);
    end_stmt(p, n);
    return n;
}

static Node *parse_block(Parser *p) {
    const Token *open = peek(p);
    expect_op(p, "{");
    Node *blk = node_new(S_BLOCK, open->line);
    int saved = p->depth;
    p->depth = 0;
    while (!is_op(peek(p), "}") && peek(p)->type != T_EOF) {
        node_push(blk, parse_statement(p));
    }
    if (is_op(peek(p), "}")) {
        advance(p);
    } else {
        diag_warn(p->file, peek(p)->line, "missing '}' inserted automatically (ABI)");
    }
    p->depth = saved;
    return blk;
}

static Node *parse_statement_inner(Parser *p) {
    Token *t = peek(p);

    if (is_op(t, "{")) return parse_block(p);
    if (t->type == T_TERM) {
        diag_syntax(p->file, t->line, "unexpected '%s'", t->text);
    }

    if (t->type == T_WORD) {
        const char *w = t->text;
        if (is_decl_start(p)) return parse_decl(p);
        if (strcmp(w, "if") == 0) return parse_if(p);
        if (strcmp(w, "when") == 0) return parse_when(p);
        if (strcmp(w, "return") == 0) return parse_return(p);
        if (strcmp(w, "delete") == 0) return parse_delete(p);
        if (strcmp(w, "class") == 0 || strcmp(w, "className") == 0) return parse_class(p);
        if (strcmp(w, "export") == 0) return parse_export(p);
        if (strcmp(w, "import") == 0 && peek_at(p, 1)->type == T_WORD) return parse_import(p);
        if (strcmp(w, "reverse") == 0 && peek_at(p, 1)->type == T_TERM) {
            Node *n = node_new(S_REVERSE, t->line);
            n->kw = "reverse";
            advance(p);
            end_stmt(p, n);
            return n;
        }
        if (strcmp(w, "async") == 0 && peek_at(p, 1)->type == T_WORD &&
            is_function_keyword(peek_at(p, 1)->text) && peek_at(p, 2)->type == T_WORD &&
            is_op(peek_at(p, 3), "(")) {
            advance(p);
            Node *n = parse_function(p);
            n->is_async = true;
            return n;
        }
        if (is_function_keyword(w) && peek_at(p, 1)->type == T_WORD && is_op(peek_at(p, 2), "(")) {
            return parse_function(p);
        }
    }
    return parse_simple(p);
}

static Node *parse_statement(Parser *p) {
    size_t start = p->pos;
    const Token *first = peek(p);
    enter(p);
    Node *n = parse_statement_inner(p);
    p->nest--;

    if (p->pos > start) {
        const Token *last = &p->t[p->pos - 1];
        if (last->type == T_TERM && p->pos - 1 > start) last = &p->t[p->pos - 2];
        if (last->off + last->len > first->off) {
            n->src = p->src + first->off;
            n->srclen = last->off + last->len - first->off;
        }
    }
    return n;
}

void parse_prescan(const char *file, const char *src, size_t len, int first_line) {
    size_t n = 0;
    lex_set_quiet(true); // the real parse will report the warnings
    Token *toks = lex_unit(file, src, len, first_line, &n);
    lex_set_quiet(false);
    Parser p = {
        .file = file, .src = src, .t = toks, .n = n, .funcs = &global_funcs, .abi_line = -1};
    prescan_functions(&p, &global_funcs);
}

Node *parse_unit(const char *file, const char *src, size_t len, int first_line) {
    size_t n = 0;
    Token *toks = lex_unit(file, src, len, first_line, &n);
    FuncTable local = {0};
    Parser p = {.file = file,
                .src = src,
                .t = toks,
                .n = n,
                .pos = 0,
                .depth = 0,
                .abi_line = -1,
                .funcs = &local};
    prescan_functions(&p, &local);

    Node *prog = node_new(S_BLOCK, first_line);
    while (peek(&p)->type != T_EOF) {
        size_t before = p.pos;
        if (is_op(peek(&p), "}")) {
            diag_syntax(file, peek(&p)->line, "unexpected '}'");
        }
        node_push(prog, parse_statement(&p));
        if (p.pos == before) {
            diag_syntax(file, peek(&p)->line, "unexpected '%s'", describe(peek(&p)));
        }
    }
    return prog;
}
