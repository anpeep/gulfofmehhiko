#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Written with assistance from Claude (Anthropic); reviewed by the author.
"""Generates src/unicode_data.c: the Unicode tables behind \\p{...} and (?i) in regular expressions.

Everything is read from the `regex` Python package (pip install regex), which knows the Unicode
database, so the engine accepts exactly the properties that package accepts:

* every property it has (General_Category, Script, Script_Extensions, Block, the binary
  properties such as Alphabetic or Emoji, Line_Break, East_Asian_Width, ...) with all the names of
  the property and of its values: \\p{Script=Greek}  \\p{sc:Grek}  \\p{Lu}  \\p{Alphabetic=No}
* the names that work without a property: \\p{Greek}  \\p{L}  \\p{InBasicLatin}  \\p{Emoji}
* the case-insensitive equivalence classes of all characters (Unicode "simple case folding")

Usage:   python3 tools/gen_unicode_data.py > src/unicode_data.c      (or: make unicode-data)

Names are stored lower-case without spaces, underscores or hyphens; the C code normalises
the name it is looking up in the same way.
"""
import sys

import regex
import regex._regex as regex_internals

LAST = 0x10FFFF


def normalise(name):
    return name.lower().replace("_", "").replace("-", "").replace(" ", "")


def ranges_of(everything, pattern):
    """(first, last) of every run of characters matching `pattern` (a \\p{...} expression)."""
    compiled = regex.compile("(?:%s)+" % pattern)
    return tuple((m.start(), m.end() - 1) for m in compiled.finditer(everything))


class Sets:
    """Distinct sets of code points, each written to the output once."""

    def __init__(self):
        self.by_ranges = {}

    def add(self, ranges):
        return self.by_ranges.setdefault(ranges, len(self.by_ranges))


def is_binary(values):
    """A property with exactly two values, Yes and No (Quick_Check has a third one: Maybe)."""
    return {"YES", "NO"} <= set(values) and len(set(values.values())) == 2


def case_classes():
    """Groups of characters that are equal when case is ignored: "simple case folding".

    Two characters are in one group when they have the same simple fold. The fold is str.casefold()
    when that is a single character; otherwise (a few titlecase and sharp-s letters) the lower-case
    letter, which is what the "S" lines of Unicode's CaseFolding.txt say.
    """
    groups = {}
    for cp in range(LAST + 1):
        if 0xD800 <= cp <= 0xDFFF:
            continue
        c = chr(cp)
        fold = c.casefold()
        if len(fold) != 1:
            lower = c.lower()
            fold = lower if len(lower) == 1 else c
        groups.setdefault(fold, {ord(fold)}).add(cp)
    return [sorted(g) for g in groups.values() if len(g) > 1]


def main():
    everything = "".join(map(chr, range(LAST + 1)))
    properties = regex_internals.get_properties()  # NAME -> (id, {VALUE: value id})

    by_id = {}
    for name, (pid, values) in properties.items():
        entry = by_id.setdefault(pid, {"names": [], "values": values})
        entry["names"].append(name)

    sets = Sets()
    prop_values = {}  # property id -> sorted list of (value name, set id, negate)
    for pid, entry in sorted(by_id.items()):
        values = entry["values"]
        binary = is_binary(values)
        longest_prop = max(entry["names"], key=len)
        by_value = {}
        for vname, vid in values.items():
            by_value.setdefault(vid, []).append(vname)
        rows = []
        for vid, vnames in sorted(by_value.items()):
            if binary:
                if vid == 0:
                    continue  # NO: the complement of YES
                pattern = r"\p{%s}" % longest_prop
            else:
                pattern = r"\p{%s=%s}" % (longest_prop, max(vnames, key=len))
            set_id = sets.add(ranges_of(everything, pattern))
            for v in vnames:
                if v.startswith("-"):
                    continue  # negative numeric values: the sign would be lost in normalising
                rows.append((normalise(v), set_id, False))
        if binary:
            yes_set = rows[0][1]
            for v, vid in values.items():
                if vid == 0:
                    rows.append((normalise(v), yes_set, True))
        seen, unique = set(), []  # one entry per name; a name seen twice keeps its first meaning
        for row in rows:
            if row[0] not in seen:
                seen.add(row[0])
                unique.append(row)
        if unique:  # (a property with no usable value, such as one with only negative numbers, is left out)
            prop_values[pid] = sorted(unique)

    # Names that work without "property=": found by asking the oracle what each one means.
    candidates = set()
    for entry in by_id.values():
        candidates.update(entry["names"])
        candidates.update(entry["values"])
    block_id = next(p for p, e in by_id.items() if "BLOCK" in e["names"])
    candidates.update("IN" + v for v in by_id[block_id]["values"])
    bare = {}
    for name in sorted(candidates):
        if name.startswith("-") or not name.replace("&", "").replace("/", "").isalnum():
            continue
        try:
            ranges = ranges_of(everything, r"\p{%s}" % name)
        except Exception:
            continue
        bare[normalise(name)] = sets.add(ranges)

    classes = case_classes()

    used = {set_id for rows in prop_values.values() for _, set_id, _ in rows} | set(bare.values())
    emitted = [(ranges, set_id) for ranges, set_id in sorted(sets.by_ranges.items(), key=lambda kv: kv[1])
               if set_id in used]

    out = sys.stdout
    out.write("// SPDX-License-Identifier: MIT\n")
    out.write("// Generated by tools/gen_unicode_data.py from the Python package `regex` %s\n" % regex.__version__)
    out.write("// (the Unicode version of that package). Do not edit by hand.\n")
    out.write('#include "unicode.h"\n\n')

    for ranges, set_id in emitted:
        if not ranges:
            continue  # an empty set needs no array (C does not allow an empty one)
        out.write("static const UniRange r%d[] = {\n" % set_id)
        line = "   "
        for lo, hi in ranges:
            item = " {0x%X, 0x%X}," % (lo, hi)
            if len(line) + len(item) > 100:
                out.write(line + "\n")
                line = "   "
            line += item
        out.write(line + "\n};\n")
    out.write("\n")
    for ranges, set_id in emitted:
        out.write("static const UniSet s%d = {%s, %d};\n" % (set_id, "r%d" % set_id if ranges else "NULL", len(ranges)))
    out.write("\n")

    for pid, rows in sorted(prop_values.items()):
        out.write("static const UniValue values%d[] = {\n" % pid)
        for name, set_id, negate in rows:
            out.write('    {"%s", &s%d, %s},\n' % (name, set_id, "true" if negate else "false"))
        out.write("};\n")
    out.write("\n")

    prop_rows = sorted({(normalise(n), pid, len(prop_values[pid]), is_binary(e["values"]))
                        for pid, e in by_id.items() if pid in prop_values for n in e["names"]})
    out.write("const UniProperty uni_properties[] = {\n")
    for name, pid, count, binary in prop_rows:
        out.write('    {"%s", values%d, %d, %s},\n' % (name, pid, count, "true" if binary else "false"))
    out.write("};\nconst size_t uni_property_count = %d;\n\n" % len(prop_rows))

    out.write("const UniBare uni_bare[] = {\n")
    for name, set_id in sorted(bare.items()):
        out.write('    {"%s", &s%d},\n' % (name, set_id))
    out.write("};\nconst size_t uni_bare_count = %d;\n\n" % len(bare))

    fold = sorted((cp, group[0]) for group in classes for cp in group)  # character -> its class
    orbit = sorted((group[0], cp) for group in classes for cp in group)  # class -> member
    out.write("const UniFold uni_fold_table[] = {\n")
    for i in range(0, len(fold), 6):
        out.write("   " + "".join(" {0x%X, 0x%X}," % pair for pair in fold[i:i + 6]) + "\n")
    out.write("};\nconst size_t uni_fold_count = %d;\n\n" % len(fold))
    out.write("const UniFold uni_orbit_table[] = {  // sorted by (class, member)\n")
    for i in range(0, len(orbit), 6):
        out.write("   " + "".join(" {0x%X, 0x%X}," % pair for pair in orbit[i:i + 6]) + "\n")
    out.write("};\nconst size_t uni_orbit_count = %d;\n" % len(orbit))

    sys.stderr.write("%d properties (%d names), %d distinct sets (%d ranges), %d bare names, "
                     "%d case classes (largest %d)\n" % (
                         len(by_id), len(prop_rows), len(emitted), sum(len(r) for r, _ in emitted),
                         len(bare), len(classes), max(len(g) for g in classes)))


if __name__ == "__main__":
    main()
