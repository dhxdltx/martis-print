#!/usr/bin/env python3
"""Fast ink-bbox for a P4 PBM: reports whether the content is clipped at any
sheet edge. Pure bytes work, so a 4958x7017 A4 page takes well under a second.
"""
import sys


def bbox(path):
    data = open(path, "rb").read()
    pos = 0
    tok = []
    while len(tok) < 3:
        while data[pos:pos + 1].isspace():
            pos += 1
        if data[pos:pos + 1] == b"#":
            while data[pos:pos + 1] not in (b"\n", b""):
                pos += 1
            continue
        s = pos
        while not data[pos:pos + 1].isspace():
            pos += 1
        tok.append(data[s:pos])
    pos += 1
    w, h = int(tok[1]), int(tok[2])
    stride = (w + 7) // 8
    body = data[pos:pos + stride * h]
    pad = stride * 8 - w
    x0 = w
    x1 = -1
    y0 = y1 = None
    for y in range(h):
        row = body[y * stride:(y + 1) * stride]
        if not row.strip(b"\x00"):
            continue
        v = int.from_bytes(row, "big")
        # leftmost set bit -> index from MSB, minus the padding bits
        left = stride * 8 - v.bit_length() - pad
        right = stride * 8 - (v & -v).bit_length() - pad
        if left < x0:
            x0 = left
        if right > x1:
            x1 = right
        if y0 is None:
            y0 = y
        y1 = y
    return w, h, (x0, y0, x1, y1)


for p in sys.argv[1:]:
    w, h, (x0, y0, x1, y1) = bbox(p)
    inset = (x0, y0, w - 1 - x1, h - 1 - y1)
    clipped = [n for n, v in zip("LTRB", inset) if v <= 0]
    print("%-22s %dx%d  ink=(%d,%d)-(%d,%d)  inset L%d T%d R%d B%d  %s"
          % (p.split("/")[-1], w, h, x0, y0, x1, y1,
             inset[0], inset[1], inset[2], inset[3],
             "CLIPPED:" + ",".join(clipped) if clipped else "not clipped"))
