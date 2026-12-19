#!/usr/bin/env python3
"""Generate an Apple Raster (URF) sample plus the PBM it must decode to.

The point is a three-way check on urf.c:

    pixels (this file)  --encode-->  .urf  --urf.c-->  PBM
       |
       +--row_to_bits (same table as the C code)-->  expected PBM

The encoder here is written from the format spec, not from urf.c, so a bug in
the decoder shows up as a byte difference instead of "it printed something".

Usage:
    python gen_urf.py out.urf out.pbm [--width W] [--height H]
                       [--bpp 1|8|24] [--pages N] [--dpi N]

Whole-row repeats are emitted as a single sample row plus a repeat count, and
a uniform row is emitted in the "fill to end of line" form, so both of the
decoder's cheaper paths are exercised by every sample.
"""

import argparse
import struct
import sys

from urf_ref import row_to_bits


def make_row(y, w, h, px, page):
    """A page with a frame, horizontal rules, a solid block and large blanks.

    Interior rows finish on white on purpose: a white tail is what makes the
    encoder emit the 0x80 end-of-row marker, and that marker (no pixel after
    it, rest of the line white) is the one control code a decoder can get
    wrong while still looking plausible for a row or two."""
    black = b"\x00" * px
    white = b"\xff" * px

    if y < 8 or y >= h - 8:
        return [black] * w
    if y % 100 < 3:                       # horizontal rules
        return [black] * w

    row = []
    for x in range(w):
        if x < 8:                         # left frame only; right end is white
            row.append(black)
        elif (x // 40) % 2 == 0 and (h // 3) < y < (h // 2):
            row.append(black)             # bar block in the middle third
        else:
            row.append(white)
    return row


def encode_line(row, px):
    """One row -> runs; a white tail becomes the 0x80 end-of-row marker
    (no pixel follows it -- the decoder fills the rest with white)."""
    white = b"\xff" * px
    n = len(row)
    tail_white = [False] * (n + 1)
    tail_white[n] = True
    for k in range(n - 1, -1, -1):
        tail_white[k] = tail_white[k + 1] and row[k] == white

    out = bytearray()
    i = 0
    while i < n:
        if tail_white[i]:
            out.append(128)
            break
        j = i + 1
        while j < n and row[j] == row[i] and (j - i) < 128:
            j += 1
        run = j - i
        if run >= 2:
            out.append(run - 1)           # c < 128: repeat pixel c+1 times
            out += row[i]
            i = j
            continue

        start = i
        while i < n and (i - start) < 128:
            k = i + 1
            while k < n and row[k] == row[i] and (k - i) < 128:
                k += 1
            if (k - i) >= 3:              # a real run starts here: stop copying
                break
            i += 1
        cnt = i - start
        if cnt == 1:
            out.append(0)                 # single pixel: repeat x1
            out += row[start]
        else:
            out.append(257 - cnt)         # c > 128: copy 257-c pixels
            for t in range(start, i):
                out += row[t]
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("urf")
    ap.add_argument("pbm")
    ap.add_argument("--width", type=int, default=800)
    ap.add_argument("--height", type=int, default=600)
    ap.add_argument("--bpp", type=int, default=8, choices=(8, 24))
    ap.add_argument("--pages", type=int, default=1)
    ap.add_argument("--dpi", type=int, default=600)
    a = ap.parse_args()

    px = a.bpp // 8
    expected = bytearray()

    ph = bytearray(32)
    ph[0] = a.bpp
    ph[1] = 1 if a.bpp == 24 else 0       # 1 = sRGB, 0 = Black
    ph[2] = 1                             # duplex
    ph[3] = 2                             # quality
    struct.pack_into(">III", ph, 12, a.width, a.height, a.dpi)

    blob = bytearray(b"UNIRAST\x00")
    blob += struct.pack(">I", a.pages)

    # Pages are interleaved: page header, that page's rows, next header, ...
    # not all headers first (getting this wrong decodes exactly one page).
    for page in range(a.pages):
        rows = [make_row(y, a.width, a.height, px, page)
                for y in range(a.height)]

        # expected PBM: straight from the pixels, never through the decoder
        expected += b"P4\n%d %d\n" % (a.width, a.height)
        for y, row in enumerate(rows):
            expected += row_to_bits(row, px, y)

        blob += ph

        # encode: group identical consecutive rows behind one repeat byte
        i = 0
        while i < len(rows):
            j = i + 1
            while j < len(rows) and rows[j] == rows[i] and (j - i) < 256:
                j += 1
            blob.append(j - i - 1)        # 0..255
            blob += encode_line(rows[i], px)
            i = j

    open(a.urf, "wb").write(bytes(blob))
    open(a.pbm, "wb").write(bytes(expected))
    print("%s: %d page(s) %dx%d %dbpp @%d dpi, %d bytes; expected PBM %d bytes"
          % (a.urf, a.pages, a.width, a.height, a.bpp, a.dpi, len(blob),
             len(expected)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
