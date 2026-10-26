#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Written with assistance from Claude (Anthropic); reviewed by the author.
"""Feeds the interpreter random and damaged programs and checks that it never crashes.

Two kinds of input: random sequences of tokens, and the test programs with a few random edits.
Every program is run by the sanitizer build (`make debug`, so undefined behaviour is fatal) with
a garbage collection before every statement. A run is fine if it ends with one of the program's
own exit codes (0, 64, 65, 66, 70) and the sanitizers say nothing. Programs that take too long
are counted, not failed (a few are just slow under the sanitizers, e.g. fib(26)).

Usage:  python3 tests/fuzz_programs.py [SEED] [COUNT] [BINARY]       (run by `make test-fuzz`)
"""
import glob
import random
import subprocess
import sys
import tempfile

VOCAB = ['const', 'var', 'if', 'else', 'when', 'return', 'class', 'className', 'delete', 'reverse',
         'new', 'function', 'fn', 'async', 'previous', 'current', 'next', 'await', 'export',
         'import', 'to', 'x', 'y', 'z', 'add', 'print', 'use', 'Player', '"a"', "'b'", '"""c"""',
         '1', '2.5', '-1', '0', '1e5', 'true', 'false', 'maybe', 'undefined', '👍', '日本', '!',
         '!!', '?', '¡', ';', '(', ')', '[', ']', '{', '}', ',', '.', ':', '=', '==', '===', '====',
         '=>', '+', '-', '*', '/', '^', '%', '<', '>', '<=', '>=', '++', '--', '+=', '-=', '<2>',
         '<-1>', '<Infinity>', '<20s>', '<div>', '</div>', '<b>x</b>', '<p>{x}</p>', '${x}',
         '"{x}€"', 'RegExp<[a-z]+>', 'Regex<(a)\\1>', 'RegExp<(?i)\\p{Lu}+>', 'RegExp<(a(?1)?b)>',
         'RegExp<(?(1)a|b)>', '//c', '\n', '\n', '\n', '   ', '=====', '===== f.gom =====', '[0]',
         '[-1]', '.length', '.push(1)', '.pop()', 'Date.now()', '(e) =>', '() =>']
OK_CODES = {0, 64, 65, 66, 70}


def token_program(rng):
    parts = []
    for _ in range(rng.randint(1, 40)):
        parts.append(rng.choice(VOCAB))
        parts.append(rng.choice([' ', ' ', '', '\n']))
    return ''.join(parts)


def mutated_program(rng, seeds):
    data = rng.choice(seeds)
    for _ in range(rng.randint(1, 6)):
        pos = rng.randrange(len(data) + 1)
        action = rng.random()
        if action < 0.4:
            data = data[:pos] + data[pos + rng.randint(1, 5):]
        elif action < 0.8:
            data = data[:pos] + ''.join(rng.choice(VOCAB) for _ in range(rng.randint(1, 3))) + data[pos:]
        elif data:
            pos = min(pos, len(data) - 1)
            data = data[:pos] + rng.choice('!?;()[]{}<>=+-*/^%.,:"\' \n') + data[pos + 1:]
    return data


def main():
    seed = int(sys.argv[1]) if len(sys.argv) > 1 else 1
    count = int(sys.argv[2]) if len(sys.argv) > 2 else 300
    binary = sys.argv[3] if len(sys.argv) > 3 else './gulfofmexico-debug'
    rng = random.Random(seed)
    seeds = [open(f, encoding='utf8').read()
             for f in glob.glob('tests/cases/*.gom') + glob.glob('examples/*.gom')]
    bad = slow = 0
    with tempfile.NamedTemporaryFile('w', suffix='.gom', encoding='utf8') as program:
        for i in range(count):
            text = token_program(rng) if i % 2 == 0 else mutated_program(rng, seeds)
            program.seek(0)
            program.truncate()
            program.write(text)
            program.flush()
            try:
                run = subprocess.run([binary, '--seed', '1', '--no-tariff', '--no-persist',
                                      '--gc-stress', program.name], capture_output=True, timeout=20)
            except subprocess.TimeoutExpired:
                slow += 1
                continue
            err = run.stderr.decode('utf8', 'replace')
            sanitizer = 'AddressSanitizer' in err or 'runtime error: ' in err and '.c:' in err.split('\n')[0]
            if run.returncode not in OK_CODES or sanitizer:
                bad += 1
                print(f'CRASH (exit {run.returncode}) on this program:\n{text}\n{err[:400]}')
    print(f'seed {seed}: {count} programs, {bad} crashes, {slow} too slow')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
