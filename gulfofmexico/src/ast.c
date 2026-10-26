// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "ast.h"

#include "util.h"

Node *node_new(NodeKind kind, int line) {
    Node *n = mem_calloc(sizeof *n);
    n->kind = kind;
    n->line = line;
    n->priority = 1;
    return n;
}

void node_push(Node *parent, Node *child) {
    parent->list = vec_grow(parent->list, &parent->cap, parent->n + 1, sizeof *parent->list);
    parent->list[parent->n++] = child;
}
