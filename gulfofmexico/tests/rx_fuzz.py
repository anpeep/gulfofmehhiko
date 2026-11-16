#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Written with assistance from Claude (Anthropic); reviewed by the author.
"""Compares the regular expression engine (src/rx.c) with Python.

Random patterns and strings are given to the engine and to Python; any difference in
"does the pattern match the whole string?" is reported. Run it with `make test-rx`.

* Ordinary patterns (groups, back-references, lookaround, possessive quantifiers, ...) are
  compared with Python's `re` module.
* Patterns with inline flags (?i) (?m) (?s) (?x), \\p{...} properties, conditionals (?(1)a|b)
  and recursion (?R) (?1) (?&name) are compared with the third-party `regex` package (pip install regex). Without
  it, that part is skipped.

Quirks of the oracles that are worked around: Python's \\d \\w \\s are Unicode-aware (so
`re` runs with re.ASCII, like this engine); Python 3.12 gets `(a+){3}+` wrong (a possessive
quantifier is compared with the equivalent atomic group `(?>...)`).
"""
import random
import re
import subprocess
import sys

try:
    import regex
except ImportError:
    regex = None

ATOMS = ['a', 'b', 'c', '.', r'\d', r'\w', r'\s', r'\D', r'\W', r'\S', '[ab]', '[^a]', '[a-c]',
         r'\.', 'x', '1', '-', 'é', '日', '[é日]', '[^é]', '[^é日a]', r'\u00e9', r'\u65e5',
         r'[\u65e5a]', '[a-é]', '[é-日]', r'\xe9', r'\é', r'\x61']
SIMPLE = ['a', 'b', '.', r'\d', '[ab]', '[^a]', 'é', '日', r'\W']
TEXT_CHARS = 'abc1x-. é日\t'

# For the `regex` package: no \d \w \s \b (their meaning differs there), but \p{...}.
UNI_ATOMS = ['a', 'A', 'b', 'é', 'É', '日', 'Σ', 'σ', '.', '[aé]', '[^é]', '[a-é]', '[Σa]', '1', '-',
             r'\p{L}', r'\p{Lu}', r'\p{Ll}', r'\P{L}', r'\p{Nd}', r'\p{Greek}', r'\p{Han}', r'\pL',
             r'\p{^Lu}', r'[\p{Lu}1]', r'[^\p{L}]', r'[\P{Ll}b]', r'\p{Latin}', r'\p{Script=Greek}']
UNI_TEXT = 'aAbéÉ日Σσ1- \n()'


class Generator:
    def __init__(self, rng):
        self.rng = rng
        self.names = 0

    def wrap(self, opening, pair):
        return (opening + pair[0] + ')', opening + pair[1] + ')')

    def atom(self, depth):
        r = self.rng.random()
        if depth > 1 or r < 0.45:
            a = self.rng.choice(ATOMS)
            return (a, a)
        if r < 0.6:
            return self.wrap('(', self.alts(depth + 1))
        if r < 0.7:
            return self.wrap('(?:', self.alts(depth + 1))
        if r < 0.78:
            self.names += 1
            return self.wrap(f'(?P<n{self.names}>', self.alts(depth + 1))
        if r < 0.84:
            return self.wrap('(?>', self.alts(depth + 1))
        if r < 0.88:
            return self.wrap(self.rng.choice(['(?=', '(?!']), self.alts(depth + 1))
        if r < 0.93:  # lookbehind of a fixed width, which is all Python accepts
            width = self.rng.choice([1, 2])
            body = '|'.join(''.join(self.rng.choice(SIMPLE) for _ in range(width))
                            for _ in range(self.rng.choice([1, 2])))
            x = self.rng.choice(['(?<=', '(?<!']) + body + ')'
            return (x, x)
        x = self.rng.choice([r'\b', '^', '$'])
        return (x, x)

    def quantified(self, depth):
        a = self.atom(depth)
        q = self.rng.random()
        quant = ''
        if q < 0.12:
            quant = '*'
        elif q < 0.22:
            quant = '+'
        elif q < 0.30:
            quant = '?'
        elif q < 0.36:
            quant = '{%d}' % self.rng.randint(0, 3)
        elif q < 0.41:
            quant = '{%d,}' % self.rng.randint(0, 2)
        elif q < 0.46:
            quant = '{%d,%d}' % (self.rng.randint(0, 2), self.rng.randint(2, 4))
        if not quant:
            return a
        t = self.rng.random()
        if t < 0.15:
            return (a[0] + quant + '?', a[1] + quant + '?')  # lazy
        if t < 0.30:
            return (a[0] + quant + '+', '(?>' + a[1] + quant + ')')  # possessive
        return (a[0] + quant, a[1] + quant)

    def seq(self, depth):
        parts = [self.quantified(depth) for _ in range(self.rng.randint(1, 3))]
        return (''.join(p[0] for p in parts), ''.join(p[1] for p in parts))

    def alts(self, depth):
        parts = [self.seq(depth) for _ in range(self.rng.choice([1, 1, 2]))]
        return ('|'.join(p[0] for p in parts), '|'.join(p[1] for p in parts))

    def template(self):
        """Patterns that always use back-references or lookbehind."""
        seq = lambda: ''.join(self.rng.choice(
            ['a', 'b', 'c', '.', r'\d', '[ab]', '[^a]', 'x', '-', 'a?', 'b*', '[ab]+', '(?:ab|b)',
             'c{1,2}', r'\w+?', '(?:a|)']) for _ in range(self.rng.randint(1, 3)))
        t = self.rng.randrange(8)
        if t == 0:
            return f"({seq()}){seq()}\\1{seq()}"
        if t == 1:
            return f"({seq()})({seq()})\\2\\1"
        if t == 2:
            return f"({seq()}|{seq()})+\\1"
        if t == 3:
            return f"(?:({seq()})|{seq()})\\1"
        if t == 4:
            return f"{seq()}(?<={self.rng.choice('abc.')}){seq()}"
        if t == 5:
            return f"{seq()}(?<!{self.rng.choice('abc-')}{self.rng.choice('ab.')}){seq()}"
        if t == 6:
            return f"(?<=a|b){seq()}"
        return f"({seq()})(?=\\1){seq()}"


class FeatureGenerator:
    """Patterns with flags, \\p{...} and conditionals (for the `regex` package)."""

    def __init__(self, rng):
        self.rng = rng

    def atom(self, depth):
        r = self.rng.random()
        if depth > 1 or r < 0.5:
            return self.rng.choice(UNI_ATOMS)
        if r < 0.62:
            return '(' + self.alts(depth + 1) + ')'
        if r < 0.70:
            return '(?:' + self.alts(depth + 1) + ')'
        if r < 0.78:
            return '(?' + self.rng.choice(['i', 'm', 's', 'x', 'im', 'is', 'ims']) + ':' + self.alts(depth + 1) + ')'
        if r < 0.83:
            return '(?-' + self.rng.choice(['i', 's', 'm']) + ':' + self.alts(depth + 1) + ')'
        if r < 0.90:
            return self.rng.choice(['(?i)', '(?s)', '(?m)', '(?-i)', '(?x)', '(?is)', '(?i-s)'])
        if r < 0.94:
            return self.rng.choice(['^', '$'])
        return '(?=' + self.alts(depth + 1) + ')'

    def quantified(self, depth):
        a = self.atom(depth)
        bare = a in ('^', '$') or (a.startswith('(?') and a.endswith(')') and ':' not in a and '=' not in a)
        if bare:
            return a  # nothing to repeat
        q = self.rng.random()
        for threshold, quant in [(0.12, '*'), (0.22, '+'), (0.30, '?'), (0.36, '{2}'), (0.42, '{1,2}')]:
            if q < threshold:
                return a + quant + ('?' if self.rng.random() < 0.15 else '')
        return a

    def seq(self, depth):
        return ''.join(self.quantified(depth) for _ in range(self.rng.randint(1, 3)))

    def alts(self, depth):
        return '|'.join(self.seq(depth) for _ in range(self.rng.choice([1, 1, 2])))

    def conditional(self):
        rng = self.rng
        x = rng.choice(['a', 'é', r'\p{Lu}', '[ab]', 'b+'])
        yes, no = self.seq(1), self.seq(1)
        kind = rng.randrange(5)
        if kind == 0:
            return f'({x})?(?(1){yes}|{no})'
        if kind == 1:
            return f'({x})?(?(1){yes})'
        if kind == 2:
            return f'(?P<n>{x})?(?(n){yes}|{no})'
        if kind == 3:
            return f'(?(?={rng.choice(["a", "é", r"\p{Lu}"])}){yes}|{no})'
        return f'(?:({x})|{self.seq(1)})(?(1){yes}|{no})'

    def recursion(self):
        """Patterns that call a group or the whole pattern."""
        rng = self.rng
        simple = lambda: rng.choice(['a', 'b', 'é', '.', '[ab]', 'a?', 'b*', '(?:ab|b)', r'\p{Lu}'])
        kind = rng.randrange(9)
        if kind == 0:
            return f"(?:{simple()}(?R)?{simple()}|{simple()})"
        if kind == 1:
            return f"({simple()}(?1)?{simple()})"
        if kind == 2:
            return f"(?P<g>{simple()}(?&g)?{simple()})+"
        if kind == 3:
            return f"({simple()})(?1){rng.choice(['', '?', '*', '{2}'])}{simple()}"
        if kind == 4:
            return f"(?:({simple()})(?R)\\1|{simple()}?)"
        if kind == 5:
            return f"({simple()}|{simple()})(?-1)\\1"
        if kind == 6:
            return f"(?1)({simple()}+)(?1)?"
        if kind == 7:
            return f"\\(((?:[^()]++|(?R))*)\\)|{simple()}"
        return f"(?P<x>{simple()}(?:(?P>x)|{simple()}))"

    def pattern(self):
        r = self.rng.random()
        if r < 0.25:
            return self.conditional()
        if r < 0.5:
            return self.recursion()
        return self.alts(0)


# The `regex` package lets any (?i) in a pattern change what \p{Lu} \p{Ll} \p{Lt} mean in all of it,
# even outside the flag's scope; this engine (like PCRE) scopes it. Such patterns are skipped.
QUIRK = re.compile(r'\(\?[a-z]*(?:-[a-z]*)?i[a-z]*[):]|\(\?-[a-z]*i')
QUIRK_PROPERTY = re.compile(r'\\[pP]\{\^?L[ult]\}')


def deliberate_difference(pattern, text):
    """Two things this engine does like JavaScript and Python does not: `$` only matches at the
    very end (Python also matches it before a final newline), and `.` excludes \\r too."""
    return ('$' in pattern and text.endswith('\n')) or ('\r' in text and '.' in pattern)


def oracle_quirk(pattern):
    return bool(QUIRK.search(pattern) and QUIRK_PROPERTY.search(pattern))


def escape(text):
    """Escapes what would break the driver's line format (see rx_driver.c)."""
    return text.replace('%', '%25').replace('\n', '%0A').replace('\t', '%09').replace('\r', '%0D')


def main():
    seed = int(sys.argv[1]) if len(sys.argv) > 1 else 1
    count = int(sys.argv[2]) if len(sys.argv) > 2 else 1000
    driver = sys.argv[3] if len(sys.argv) > 3 else './rx-driver'
    rng = random.Random(seed)
    gen = Generator(rng)

    cases = []  # (pattern for the engine, pattern for the oracle, text, oracle is `regex`)
    if regex is not None:
        features = FeatureGenerator(rng)
        for _ in range(count // 2):
            p = features.pattern()
            for _ in range(6):
                text = ''.join(rng.choice(UNI_TEXT) for _ in range(rng.randint(0, 6)))
                cases.append((p, p, text, True))
    for i in range(count):
        gen.names = 0
        if i % 3 == 2:
            p = gen.template()
            pp = p
        else:
            p, pp = gen.alts(0)
            if rng.random() < 0.3:
                tail = rng.choice([r'\1', r'\2', '(?P=n1)'])
                p, pp = p + tail, pp + tail
        for _ in range(6):
            text = ''.join(rng.choice(TEXT_CHARS) for _ in range(rng.randint(0, 7)))
            cases.append((p, pp, text, False))

    stdin = ''.join(f'{escape(p)}\t{escape(t)}\n' for p, _, t, _ in cases).encode('utf8')
    out = subprocess.run([driver], input=stdin, capture_output=True, timeout=280).stdout
    results = out.decode('utf8').split('\n')

    checked = mismatches = gave_up = feature_checks = 0
    errors = (re.error,) + ((regex.error,) if regex else ())
    for (p, pp, text, uses_regex), got in zip(cases, results):
        try:
            if uses_regex:
                want = '1' if regex.fullmatch(pp, text, timeout=0.5) else '0'
            else:
                want = '1' if re.fullmatch(pp, text, re.ASCII) else '0'
        except errors:
            continue  # the oracle rejects some patterns that this engine accepts
        except (SystemError, MemoryError, RecursionError, TimeoutError):
            continue  # a bug in Python's own re module, or a pattern that makes the oracle run away
        if got == 'E' or (uses_regex and oracle_quirk(p)) or deliberate_difference(p, text):
            continue
        if got == '-1':
            gave_up += 1  # too much backtracking for the engine's limit: allowed
            continue
        checked += 1
        feature_checks += uses_regex
        if got != want:
            mismatches += 1
            if mismatches <= 10:
                print(f'MISMATCH pattern={p!r} text={text!r} engine={got} oracle={want}')
    print(f'seed {seed}: {checked} comparisons ({feature_checks} with flags, properties or '
          f'conditionals), {mismatches} mismatches, {gave_up} too complex')
    return 1 if mismatches else 0


if __name__ == '__main__':
    sys.exit(main())
