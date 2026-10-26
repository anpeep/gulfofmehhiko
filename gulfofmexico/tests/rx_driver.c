// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
//
// Test driver for the regular expression engine (see rx_fuzz.py). Reads lines of
// "PATTERN<TAB>TEXT" from stdin and prints, for each, 1 (match), 0 (no match),
// -1 (too complex) or E (the pattern does not compile). Both fields may contain
// %XX escapes (%0A for a newline, %09 for a tab, %25 for a percent sign).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rx.h"
#include "util.h"

static int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Decodes %XX escapes in place.
static void unescape(char *s) {
    char *out = s;
    while (*s) {
        if (s[0] == '%' && hex(s[1]) >= 0 && hex(s[2]) >= 0) {
            *out++ = (char)(hex(s[1]) * 16 + hex(s[2]));
            s += 3;
        } else {
            *out++ = *s++;
        }
    }
    *out = '\0';
}

int main(void) {
    char *line = NULL;
    size_t cap = 0;
    ssize_t got;

    while ((got = getline(&line, &cap, stdin)) != -1) {
        if (got > 0 && line[got - 1] == '\n') line[--got] = '\0';
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = '\0';
        unescape(line);
        unescape(tab + 1);

        char why[100];
        Rx *re = rx_compile(line, why, sizeof why);
        if (!re) {
            puts("E");
            continue;
        }
        printf("%d\n", rx_matches(re, tab + 1));
        rx_free(re);
    }
    free(line);
    mem_free_all();
    return 0;
}
