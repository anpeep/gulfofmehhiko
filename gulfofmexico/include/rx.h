// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include <stddef.h>

// A small backtracking regular expression engine for RegExp<...> types.
// It understands the Perl/JavaScript syntax used in practice:
//   - groups: (...)  (?:...)  named (?<name>...) and (?P<name>...)  atomic (?>...)
//   - back-references \1 .. \9, \g<1>, \g<name>, \k<name> and (?P=name)
//   - alternation |, character classes [a-z\d], . \d \w \s \D \W \S \b \B
//   - escapes \n \r \t \f \v \0 \xHH \uHHHH \u{H...}
//   - quantifiers * + ? {n} {n,} {n,m}, lazy (add ?) and possessive (add +)
//   - anchors ^ $ and lookahead (?=...) (?!...), lookbehind (?<=...) (?<!...)
//   - flags (?i) (?m) (?s) (?x), also off (?-i) and scoped (?i:...)
//   - Unicode properties \p{L} \p{Lu} \p{Nd} \p{Greek} \p{Script=Han} \P{...} \pL
//   - conditionals (?(1)yes|no) (?(name)yes|no) (?(?=x)yes|no)
//   - recursion and subroutine calls (?R) (?1) (?-1) (?+1) (?&name) (?P>name)
// `$` matches only at the very end of the text (as in JavaScript; Python and Perl also match
// it before a final newline), and `.` does not match \n, \r, U+2028 and U+2029.
// Text is UTF-8 and is matched one character (code point) at a time; \d \w and \s only match
// ASCII. A back-reference to a group that has not matched fails.
// \p{...} knows every property in unicode_data.c (all of the Python `regex` package: general
// categories, scripts, blocks, binary properties, ...). Case-insensitive matching uses
// Unicode simple case folding. Not supported: flags other than i m s x, \\p{...} names that the
// `regex` package does not know.
typedef struct Rx Rx;

// Returns NULL and fills `err` when the pattern is invalid or unsupported.
Rx *rx_compile(const char *pattern, char *err, size_t errsize);

// Does the pattern match the whole text? 1: yes, 0: no, -1: too complex to tell.
int rx_matches(const Rx *re, const char *text);

void rx_free(Rx *re);
