#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Written with assistance from Claude (Anthropic); reviewed by the author.
"""Checks the Unicode tables of the regular expression engine against the `regex` Python package.

* Property names: random `\\p{Property=Value}` and `\\p{Name}` expressions, with random characters.
  They cover every property, value and alias that is in the tables.
* Case: for characters of the case classes and random characters, `(?i)x` against `y` in four
  forms (a character, `[x]`, `[^x]` and a back-reference).

Usage:  python3 tests/rx_unicode_audit.py SEED COUNT RX_DRIVER      (run by `make test-rx`)
Needs `pip install regex`; without it the script says so and succeeds.
"""
import random
import re
import subprocess
import sys

try:
    import regex
    import regex._regex as regex_internals
except ImportError:
    regex = None


def escape(text):
    return text.replace('%', '%25').replace('\n', '%0A').replace('\t', '%09').replace('\r', '%0D')


def sample_code_point(rng):
    r = rng.random()
    if r < 0.3:
        cp = rng.randint(0x20, 0x24F)
    elif r < 0.6:
        cp = rng.randint(0x250, 0x2FFF)
    elif r < 0.85:
        cp = rng.randint(0x3000, 0xFFFF)
    else:
        cp = rng.randint(0x10000, 0x10FFFF)
    return 0x61 if 0xD800 <= cp <= 0xDFFF else cp


def run_driver(driver, cases):
    stdin = ''.join(f'{escape(p)}\t{escape(t)}\n' for p, t in cases).encode('utf8')
    out = subprocess.run([driver], input=stdin, capture_output=True, timeout=280).stdout
    return out.decode('utf8').split('\n')


def audit_properties(rng, count, driver):
    properties = regex_internals.get_properties()
    names = list(properties.items())
    table = open('src/unicode_data.c', encoding='utf8').read()
    bare_section = table.split('const UniBare uni_bare[]')[1].split('};')[0]
    bare = re.findall(r'^    \{"([^"]+)", &s\d+\},$', bare_section, re.M)

    cases = []
    for _ in range(count):
        property_name, (_, values) = rng.choice(names)
        value = rng.choice(list(values))
        if value.startswith('-'):
            continue
        pattern = r'\p{%s=%s}' % (property_name, value)
        cases += [(pattern, chr(sample_code_point(rng))) for _ in range(8)]
    for _ in range(count):
        pattern = r'\p{%s}' % rng.choice(bare)
        cases += [(pattern, chr(sample_code_point(rng))) for _ in range(8)]

    problems = 0
    for (pattern, text), got in zip(cases, run_driver(driver, cases)):
        try:
            want = '1' if regex.fullmatch(pattern, text) else '0'
        except regex.error:
            continue
        if got != want:
            problems += 1
            if problems <= 8:
                print(f'PROPERTY MISMATCH {pattern} U+{ord(text):04X} engine={got} oracle={want}')
    print(f'properties: {len(cases)} checks, {problems} mismatches ({len(bare)} bare names, '
          f'{len(names)} property names)')
    return problems


def audit_case(rng, count, driver):
    table = open('src/unicode_data.c', encoding='utf8').read().split('const UniFold uni_orbit_table[]')[1]
    classes = {}
    for rep, member in re.findall(r'\{0x([0-9A-F]+), 0x([0-9A-F]+)\}', table):
        classes.setdefault(int(rep, 16), []).append(int(member, 16))
    members = [m for group in classes.values() for m in group]
    class_of = {m: rep for rep, group in classes.items() for m in group}

    def pick():
        return rng.choice(members) if rng.random() < 0.7 else sample_code_point(rng)

    cases = []
    for _ in range(count):
        x = pick()
        r = rng.random()
        if r < 0.6 and x in class_of:
            y = rng.choice(classes[class_of[x]])
        elif r < 0.8:
            y = pick()
        else:
            y = sample_code_point(rng)
        if x == 0 or y == 0:
            continue
        X, Y = chr(x), chr(y)
        form = rng.randrange(4)
        pattern = ['(?i)' + regex.escape(X), '(?i)[' + regex.escape(X) + ']',
                   '(?i)[^' + regex.escape(X) + ']', '(?i)(' + regex.escape(X) + ')\\1'][form]
        cases.append((pattern, Y if form < 3 else X + Y))

    problems = matches = 0
    for (pattern, text), got in zip(cases, run_driver(driver, cases)):
        want = '1' if regex.fullmatch(pattern, text) else '0'
        matches += got == '1'
        if got != want:
            problems += 1
            if problems <= 8:
                print(f'CASE MISMATCH {pattern!a} {text!a} engine={got} oracle={want}')
    print(f'case: {len(cases)} checks ({matches} matches), {problems} mismatches, '
          f'{len(classes)} case classes')
    return problems


def main():
    if regex is None:
        print('the `regex` package is not installed: skipping the Unicode audit (pip install regex)')
        return 0
    seed = int(sys.argv[1]) if len(sys.argv) > 1 else 1
    count = int(sys.argv[2]) if len(sys.argv) > 2 else 1000
    driver = sys.argv[3] if len(sys.argv) > 3 else './rx-driver'
    rng = random.Random(seed)
    problems = audit_properties(rng, count, driver) + audit_case(rng, count * 4, driver)
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
