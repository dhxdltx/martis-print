#!/usr/bin/env python3
"""Decode Apple Raster (URF, image/urf) into the PBM the C decoder should emit.

This is a reference implementation for urf.c: it is written from the format as
it was reverse-engineered from macOS captures, independently of the C code, so
that `cmp` between the two is meaningful.

Format, all big-endian:

    file header  12 B   "UNIRAST\\0" | u32 page count
    page header  32 B   bpp u8 | colorspace u8 | duplex u8 | quality u8
                        u32 reserved x2
                        u32 width | u32 height | u32 dpi
                        u32 reserved x2
    page data           per row: u8 repeat (row appears repeat+1 times)
                        then runs counted in PIXELS:
                          c <  128  repeat the next pixel c+1 times
                          c == 128  end of row: rest of the line is white,
                                    no pixel follows
                          c >  128  copy the next 257-c pixels literally

Usage:
    python urf_ref.py in.urf out.pbm [--dpi N] [--expect-dpi N]

Exit status: 0 ok, 1 undecodable, 3 dpi mismatch (when --expect-dpi given).
"""

import struct
import sys


# Identical to the table in urf.c / pwg.c. A mismatch here shows up as a
# one-bit-per-pixel difference, which is exactly what the test is for.
BAYER8 = [
    [0, 32, 8, 40, 2, 34, 10, 42],
    [48, 16, 56, 24, 50, 18, 58, 26],
    [12, 44, 4, 36, 14, 46, 6, 38],
    [60, 28, 52, 20, 62, 30, 54, 22],
    [3, 35, 11, 43, 1, 33, 9, 41],
    [51, 19, 59, 27, 49, 17, 57, 25],
    [15, 47, 7, 39, 13, 45, 5, 37],
    [63, 31, 55, 23, 61, 29, 53, 21],
]


def row_to_bits(pixels, px, y):
    """One row of pixels -> 1bpp row, MSB first, with the 8x8 Bayer dither."""
    w = len(pixels)
    bits = bytearray((w + 7) // 8)
    bt = BAYER8[y & 7]
    for x in range(w):
        p = pixels[x]
        if px == 1:
            gray = p[0]
        else:
            gray = (299 * p[0] + 587 * p[1] + 114 * p[2]) // 1000
        thr = bt[x & 7] * 4 + 2
        if gray < thr:
            bits[x >> 3] |= 0x80 >> (x & 7)
    return bytes(bits)


def decode(data, expect_dpi=0, strict=True):
    """Return (pbm_bytes, pages, info). Raises ValueError when undecodable.

    With strict=False a truncated tail is accepted and whatever rows were
    completed are returned -- useful for the 1 MB captures, which are cut off
    in the middle of a row by design.
    """
    if len(data) < 12 or data[:7] != b"UNIRAST":
        raise ValueError("missing UNIRAST sync word")
    declared = struct.unpack_from(">I", data, 8)[0]

    pos = 12
    out = bytearray()
    pages = 0
    info = []

    while pos < len(data):
        if pos + 32 > len(data):
            if strict:
                raise ValueError("truncated page header")
            break
        ph = data[pos:pos + 32]
        pos += 32
        bpp = ph[0]
        cs = ph[1]
        w, h, dpi = struct.unpack_from(">III", ph, 12)

        # ph[1] is CUPS' rawcspace index: 0 SW, 1 sRGB, 3 AdobeRGB, 4 W,
        # 5 RGB, 6 CMYK. Only W8 / SRGB24 as advertised are decoded.
        if bpp == 8 and cs in (0, 4):
            px = 1
        elif bpp == 24 and cs in (1, 3, 5):
            px = 3
        else:
            raise ValueError("unsupported bpp %d / colour space %d"
                             % (bpp, cs))
        if not (0 < w <= 40000 and 0 < h <= 40000):
            raise ValueError("bad page size %dx%d" % (w, h))
        if expect_dpi and dpi != expect_dpi:
            raise ValueError("dpi %d != expected %d" % (dpi, expect_dpi))

        white = b"\xff" * px
        out += b"P4\n%d %d\n" % (w, h)

        y = 0
        truncated = False
        while y < h:
            if pos >= len(data):
                truncated = True
                break
            rep = data[pos]
            pos += 1

            row = []
            while len(row) < w:
                if pos >= len(data):
                    truncated = True
                    break
                c = data[pos]
                pos += 1
                if c < 128:
                    if pos + px > len(data):
                        truncated = True
                        break
                    pix = data[pos:pos + px]
                    pos += px
                    row.extend([pix] * (c + 1))
                elif c == 128:
                    # End of row: rest is white; NO pixel follows.
                    row.extend([white] * (w - len(row)))
                else:
                    n = 257 - c
                    if pos + n * px > len(data):
                        truncated = True
                        break
                    for k in range(n):
                        row.append(data[pos:pos + px])
                        pos += px
            if truncated:
                break
            row = row[:w]
            n = rep + 1
            if y + n > h:
                n = h - y
            for k in range(n):
                out += row_to_bits(row, px, y + k)
            y += rep + 1

        pages += 1
        info.append({"w": w, "h": h, "bpp": bpp, "cs": cs, "dpi": dpi,
                     "rows": min(y, h), "truncated": truncated})
        if truncated:
            if strict:
                raise ValueError("truncated page data")
            break

    if pages == 0:
        raise ValueError("no pages")
    return bytes(out), pages, {"declared": declared, "pages": info}


def main(argv):
    if len(argv) < 3:
        print(__doc__.strip().split("Usage:")[1].strip(), file=sys.stderr)
        return 2
    src, dst = argv[1], argv[2]
    expect_dpi = 0
    strict = True
    args = argv[3:]
    i = 0
    while i < len(args):
        if args[i] == "--expect-dpi":
            expect_dpi = int(args[i + 1])
            i += 2
        elif args[i] == "--lenient":
            strict = False
            i += 1
        else:
            print("unknown option %s" % args[i], file=sys.stderr)
            return 2

    data = open(src, "rb").read()
    try:
        pbm, pages, meta = decode(data, expect_dpi=expect_dpi, strict=strict)
    except ValueError as e:
        print("URF not decodable: %s" % e, file=sys.stderr)
        return 1

    open(dst, "wb").write(pbm)
    for n, p in enumerate(meta["pages"]):
        print("page %d: %dx%d, %dbpp, colour space %d, %d dpi, %d rows%s"
              % (n + 1, p["w"], p["h"], p["bpp"], p["cs"], p["dpi"],
                 p["rows"], " (truncated)" if p["truncated"] else ""))
    print("%d page(s), %d bytes PBM, declared %d"
          % (pages, len(pbm), meta["declared"]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
