// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include <stddef.h>

#if defined(__GNUC__)
#define GOM_PRINTF(fmt, args) __attribute__((format(printf, fmt, args)))
#define GOM_NORETURN __attribute__((noreturn))
#else
#define GOM_PRINTF(fmt, args)
#define GOM_NORETURN
#endif

// Region allocator: every block is registered in a list so that mem_free_all()
// can release everything at once. This also makes it safe to abandon the
// interpreter in the middle of an error (see diag.h).
void *mem_alloc(size_t size);
void *mem_calloc(size_t size);
void *mem_realloc(void *ptr, size_t size);
char *mem_strdup(const char *s);
char *mem_strndup(const char *s, size_t n);
void mem_free(void *ptr); // frees one block early (NULL is fine)
void mem_free_all(void);

// Grows `items` (capacity *cap) so that at least `need` elements fit.
void *vec_grow(void *items, size_t *cap, size_t need, size_t elem_size);

// A growable, always NUL-terminated string buffer.
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

void sb_init(StrBuf *sb);
void sb_append(StrBuf *sb, const char *s, size_t n);
void sb_puts(StrBuf *sb, const char *s);
void sb_putc(StrBuf *sb, char c);
void sb_free(StrBuf *sb);

double now_seconds(void); // monotonic clock
double wall_ms(void);     // wall clock, milliseconds since the Unix epoch
