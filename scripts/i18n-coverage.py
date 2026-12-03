#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""i18n-coverage.py - check that every translatable string in luasrc/ exists in po/.

LuCI's base language is English: luasrc/ carries the msgids, po/<lang>/*.po
carries the translations.  A string added to the UI but not to the po file does
not fail the build -- it just shows up in English in a Chinese UI, which is
easy to miss.  This script is the gate for that.

Usage:
    python3 scripts/i18n-coverage.py luci-app-martis-print

Exit code: 0 = complete, 1 = msgids missing from po, 2 = po has orphans.
"""
import json
import os
import re
import sys


def lua_literals(span):
    """Concatenate every string literal in `span` (reproduces "a" .. "b")."""
    out = []
    i, n = 0, len(span)
    while i < n:
        c = span[i]
        if c in '"\'':
            q = c
            i += 1
            buf = []
            while i < n:
                ch = span[i]
                if ch == '\\' and i + 1 < n:
                    buf.append(span[i + 1])
                    i += 2
                    continue
                if ch == q:
                    i += 1
                    break
                buf.append(ch)
                i += 1
            out.append(''.join(buf))
        else:
            i += 1
    return ''.join(out)


def extract_lua(path):
    src = open(path, encoding='utf-8').read()
    found = []
    for m in re.finditer(r'(?<![\w.])(translate|_)\s*\(', src):
        start = m.end() - 1
        depth, i, n = 0, start, len(src)
        while i < n:
            ch = src[i]
            if ch in '"\'':
                q = ch
                i += 1
                while i < n:
                    if src[i] == '\\':
                        i += 2
                        continue
                    if src[i] == q:
                        i += 1
                        break
                    i += 1
                continue
            if ch == '(':
                depth += 1
            elif ch == ')':
                depth -= 1
                if depth == 0:
                    break
            i += 1
        msg = lua_literals(src[start + 1:i])
        if msg.strip():
            found.append((msg, '%s:%d' % (os.path.basename(path),
                                          src.count('\n', 0, m.start()) + 1)))
    return found


def extract_tpl(path):
    src = open(path, encoding='utf-8').read()
    found = []
    for m in re.finditer(r'<%:(.*?)%>', src, re.S):
        if m.group(1).strip():
            found.append((m.group(1), '%s:%d' % (os.path.basename(path),
                                                 src.count('\n', 0, m.start()) + 1)))
    return found


def unquote(line):
    s = line.strip()
    if s.startswith('"'):
        s = s[1:]
    if s.endswith('"'):
        s = s[:-1]
    return s.replace('\\"', '"').replace('\\\\', '\\').replace('\\n', '\n')


# %s / %d / %x ... but not the escaped %%.
FORMAT_SPEC = re.compile(r'%[-+ #0]*\d*(?:\.\d+)?[sdifgxXoc]')


def format_specs(text):
    return [m.group(0) for m in FORMAT_SPEC.finditer(text)]


def parse_po(path):
    """Return {msgid: msgstr} (header entry skipped)."""
    entries = {}
    mid = mstr = None
    field = None
    for raw in open(path, encoding='utf-8'):
        line = raw.rstrip('\n')
        if line.startswith('msgid '):
            if mid:
                entries[mid] = mstr or ''
            mid, mstr, field = unquote(line[6:]), '', 'id'
        elif line.startswith('msgstr '):
            mstr, field = unquote(line[7:]), 'str'
        elif line.startswith('"'):
            if field == 'id':
                mid += unquote(line)
            elif field == 'str':
                mstr += unquote(line)
    if mid:
        entries[mid] = mstr or ''
    entries.pop('', None)
    return entries


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else '.'
    luasrc = os.path.join(root, 'luasrc')
    po_dir = os.path.join(root, 'po')

    src = []
    for dirpath, _, files in os.walk(luasrc):
        for name in sorted(files):
            path = os.path.join(dirpath, name)
            if name.endswith('.lua'):
                src += extract_lua(path)
            elif name.endswith('.htm'):
                src += extract_tpl(path)

    pos = {}
    for lang in sorted(os.listdir(po_dir)):
        po = os.path.join(po_dir, lang, 'martis-print.po')
        if os.path.isfile(po):
            pos[lang] = parse_po(po)

    if not pos:
        print('[FAIL] no po/<lang>/martis-print.po found')
        return 1

    rc = 0
    for lang, entries in pos.items():
        missing = [(msg, ref) for msg, ref in src if msg not in entries]
        empty = [msg for msg, s in entries.items() if not s.strip()]
        orphans = [msg for msg in entries if msg not in {m for m, _ in src}]

        print('  po/%s: %d msgids, %d used in luasrc' %
              (lang, len(entries), len({m for m, _ in src})))
        if missing:
            rc = 1
            seen = set()
            for msg, ref in missing:
                if msg in seen:
                    continue
                seen.add(msg)
                print('  [FAIL] not in po: %s  (%s)' % (json.dumps(msg, ensure_ascii=False), ref))
        if empty:
            rc = 1
            for msg in sorted(empty):
                print('  [FAIL] empty msgstr: %s' % json.dumps(msg, ensure_ascii=False))
        if orphans:
            rc = max(rc, 2)
            for msg in sorted(orphans):
                print('  [warn] in po but not in luasrc: %s' % json.dumps(msg, ensure_ascii=False))

        # A translation that drops or reorders %s makes string.format() /
        # tf() throw or silently print the wrong value, so the placeholder list
        # must match the source exactly.
        for msg, s in entries.items():
            want, got = format_specs(msg), format_specs(s)
            if want != got:
                rc = 1
                print('  [FAIL] placeholder mismatch: %s -> %s (%r vs %r)' %
                      (json.dumps(msg, ensure_ascii=False),
                       json.dumps(s, ensure_ascii=False), want, got))
    return rc


if __name__ == '__main__':
    sys.exit(main())
