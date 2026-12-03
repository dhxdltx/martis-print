#!/usr/bin/env python3
"""Tiny P4 (PBM raw) inspector: prints geometry, ink bbox and an ASCII preview.

Used to eyeball what Ghostscript actually put on the sheet for a given page
geometry, without shipping an image library to the router.
"""
import os
import sys


def load(path):
    data = open(path, "rb").read()
    pos = 0
    tokens = []
    # header: magic, then width, height, skipping '#' comments
    while len(tokens) < 3:
        while data[pos:pos + 1].isspace():
            pos += 1
        if data[pos:pos + 1] == b"#":
            while data[pos:pos + 1] not in (b"\n", b""):
                pos += 1
            continue
        start = pos
        while not data[pos:pos + 1].isspace():
            pos += 1
        tokens.append(data[start:pos])
    pos += 1  # single whitespace after the height
    w, h = int(tokens[1]), int(tokens[2])
    stride = (w + 7) // 8
    body = data[pos:pos + stride * h]
    return w, h, stride, body


def preview(path, cols=None):
    cols = cols or int(os.environ.get("COLS", "48"))
    w, h, stride, body = load(path)
    rows = (h * cols) // w
    rows = max(rows, 1)
    out = []
    x0 = y0 = None
    x1 = y1 = -1
    for y in range(h):
        line = body[y * stride:(y + 1) * stride]
        for x in range(w):
            if line[x >> 3] & (0x80 >> (x & 7)):
                if x0 is None or x < x0:
                    x0 = x
                if x > x1:
                    x1 = x
                if y0 is None:
                    y0 = y
                y1 = y
    for r in range(rows):
        ya = (r * h) // rows
        yb = max(ya + 1, ((r + 1) * h) // rows)
        acc = []
        for c in range(cols):
            xa = (c * w) // cols
            xb = max(xa + 1, ((c + 1) * w) // cols)
            hit = 0
            for y in range(ya, yb):
                line = body[y * stride:(y + 1) * stride]
                for x in range(xa, xb):
                    if line[x >> 3] & (0x80 >> (x & 7)):
                        hit += 1
                        break
                if hit:
                    break
            acc.append("#" if hit else ".")
        out.append("".join(acc))
    bbox = (x0, y0, x1, y1) if x0 is not None else None
    return w, h, bbox, out


for p in sys.argv[1:]:
    w, h, bbox, art = preview(p)
    name = p.split("/")[-1]
    print("%-26s %4dx%-4d  ink bbox=%s" % (name, w, h, bbox))
    for line in art:
        print("    " + line)
