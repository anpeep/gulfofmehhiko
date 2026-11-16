// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "exitcodes.h"

typedef union MemHeader {
    struct {
        union MemHeader *prev;
        union MemHeader *next;
    } link;
    // cppcheck-suppress unusedStructMember
    max_align_t align; // makes the header as aligned as any object
} MemHeader;

static MemHeader *mem_head = NULL;

static void out_of_memory(void) {
    fputs("gulfofmexico: out of memory\n", stderr);
    exit(GOM_EXIT_INTERNAL);
}

static void link_block(MemHeader *h) {
    h->link.prev = NULL;
    h->link.next = mem_head;
    if (mem_head) mem_head->link.prev = h;
    mem_head = h;
}

static void unlink_block(MemHeader *h) {
    if (h->link.prev) {
        h->link.prev->link.next = h->link.next;
    } else {
        mem_head = h->link.next;
    }
    if (h->link.next) h->link.next->link.prev = h->link.prev;
}

void *mem_alloc(size_t size) {
    MemHeader *h = malloc(sizeof *h + size);
    if (!h) out_of_memory();
    link_block(h);
    return h + 1;
}

void *mem_calloc(size_t size) {
    void *p = mem_alloc(size);
    memset(p, 0, size);
    return p;
}

void *mem_realloc(void *ptr, size_t size) {
    if (!ptr) return mem_alloc(size);
    MemHeader *old = (MemHeader *)ptr - 1;
    unlink_block(old);
    MemHeader *fresh = realloc(old, sizeof *fresh + size);
    if (!fresh) out_of_memory();
    link_block(fresh);
    return fresh + 1;
}

char *mem_strndup(const char *s, size_t n) {
    char *p = mem_alloc(n + 1);
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

char *mem_strdup(const char *s) {
    return mem_strndup(s, strlen(s));
}

void mem_free(void *ptr) {
    if (!ptr) return;
    MemHeader *h = (MemHeader *)ptr - 1;
    unlink_block(h);
    free(h);
}

void mem_free_all(void) {
    MemHeader *h = mem_head;
    while (h) {
        MemHeader *next = h->link.next;
        free(h);
        h = next;
    }
    mem_head = NULL;
}

void *vec_grow(void *items, size_t *cap, size_t need, size_t elem_size) {
    if (need <= *cap) return items;
    size_t ncap = *cap ? *cap : 4;
    while (ncap < need)
        ncap *= 2;
    items = mem_realloc(items, ncap * elem_size);
    *cap = ncap;
    return items;
}

void sb_init(StrBuf *sb) {
    sb->len = 0;
    sb->cap = 16;
    sb->data = mem_alloc(sb->cap);
    sb->data[0] = '\0';
}

void sb_append(StrBuf *sb, const char *s, size_t n) {
    sb->data = vec_grow(sb->data, &sb->cap, sb->len + n + 1, 1);
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

void sb_puts(StrBuf *sb, const char *s) {
    sb_append(sb, s, strlen(s));
}

void sb_putc(StrBuf *sb, char c) {
    sb_append(sb, &c, 1);
}

void sb_free(StrBuf *sb) {
    mem_free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

// Reads a clock. If it cannot be read, time stands still instead of being garbage.
static double read_clock(clockid_t clock, double scale) {
    struct timespec ts;
    if (clock_gettime(clock, &ts) != 0) return 0;
    return ((double)ts.tv_sec + (double)ts.tv_nsec / 1e9) * scale;
}

double now_seconds(void) {
    return read_clock(CLOCK_MONOTONIC, 1.0);
}

double wall_ms(void) {
    return read_clock(CLOCK_REALTIME, 1e3);
}
