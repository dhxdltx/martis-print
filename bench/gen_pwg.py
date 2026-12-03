#!/usr/bin/env python3
"""gen_pwg.py - build a PWG Raster (PWG 5102.4) sample and its PBM reference.

Used to test the daemon's raster decoder without a Windows PC in the loop:
the same bitmap is emitted twice, once as a PWG Raster page (what Microsoft's
IPP class driver sends) and once as the PBM the decoder is expected to
produce. A byte-for-byte match between `pwg_to_pbm` output and the reference
PBM proves the header parsing, the PackBits loop and the bit order.

    python gen_pwg.py out.pwg out.pbm [--width N] [--height N]
                      [--bpc 1|8] [--colors 1|3] [--pages N] [--none]

--none writes uncompressed rows instead of PackBits.
"""
import argparse
import struct
import sys

HEADER_SIZE = 1796
SYNC = b"RaS2"


def bitmap(width, height, page):
    """A recognisable test page: border, diagonal, blocks, a gradient strip."""
    rows = []
    for y in range(height):
        bits = bytearray((width + 7) // 8)

        def put(x):
            bits[x >> 3] |= 0x80 >> (x & 7)

        # 2 px border
        if y < 2 or y >= height - 2:
            for x in range(width):
                put(x)
        else:
            put(0)
            put(1)
            put(width - 2)
            put(width - 1)
        # diagonal
        x = (y * width) // max(height, 1)
        for d in range(3):
            if 0 <= x + d < width:
                put(x + d)
        # solid block in the upper left
        if height // 8 < y < height // 3:
            for xx in range(width // 10, width // 3):
                put(xx)
        # vertical bars: page count
        for i in range(page + 1):
            x0 = width - 40 - i * 24
            for yy in range(height // 2, height // 2 + 60):
                if yy == y:
                    for d in range(16):
                        if 0 <= x0 + d < width:
                            put(x0 + d)
        # gradient strip, dithered 8 rows
        if (height * 3) // 4 <= y < (height * 3) // 4 + 24:
            for xx in range(width):
                if ((xx * 8 // width) + (y & 1)) & 1:
                    put(xx)
        rows.append(bytes(bits))
    return rows


def quick_rows(width, height, page):
    """Row-level pattern for full-page sizes: brute-forcing 35 million pixels
    through Python is not a test of the decoder, it is a test of CPython."""
    rowbytes = (width + 7) // 8
    bar = b"\xff" * rowbytes
    rows = []
    for y in range(height):
        if y < 8 or y >= height - 8:
            rows.append(bar)
            continue
        r = bytearray(rowbytes)
        # Byte-aligned vertical bars every 25 bytes (200 px at 600 dpi), so
        # the page has real content instead of a mostly blank sheet and the
        # printed page is easy to recognise.
        for bi in range(0, rowbytes, 25):
            for d in range(2):
                if bi + d < rowbytes:
                    r[bi + d] = 0xff
        # Solid block in the middle third.
        if height // 3 < y < height // 2:
            for bi in range(rowbytes // 4, rowbytes // 2):
                r[bi] = 0xff
        # Horizontal rules every 200 rows.
        if y % 200 < 3:
            r = bytearray(bar)
        rows.append(bytes(r))
    return rows


def gray_rows(width, height, page, colors):
    """8-bit rows: a mid-grey page with a black block, plus page bars."""
    rows = []
    for y in range(height):
        if colors == 1:
            r = bytearray([200] * width)
        else:
            r = bytearray()
            for _ in range(width):
                r += bytes((200, 200, 200))
        step = 1 if colors == 1 else 3
        if height // 8 < y < height // 3:
            for x in range(width // 10, width // 3):
                off = x * step
                r[off:off + step] = bytes([0] * step)
        if (height * 3) // 4 <= y < (height * 3) // 4 + 24:
            for x in range(width):
                off = x * step
                v = 255 - (x * 255 // max(width - 1, 1))
                r[off:off + step] = bytes([v] * step)
        rows.append(bytes(r))
    return rows


def packbits(row):
    """Literal-only PackBits: valid, just not the most compact choice."""
    out = bytearray()
    i = 0
    while i < len(row):
        chunk = row[i:i + 128]
        out.append(len(chunk) - 1)
        out += chunk
        i += len(chunk)
    return bytes(out)


def header(width, height, bpc, colors, compression):
    h = bytearray(HEADER_SIZE)
    h[0:4] = SYNC
    struct.pack_into("<I", h, 4, 2)             # version
    struct.pack_into("<I", h, 8, HEADER_SIZE)   # header size
    struct.pack_into("<I", h, 12, height)
    struct.pack_into("<I", h, 16, width)
    struct.pack_into("<I", h, 20, bpc)
    struct.pack_into("<I", h, 24, 0 if colors == 1 else 1)   # Black / sRGB
    struct.pack_into("<I", h, 28, 0)            # duplex
    struct.pack_into("<I", h, 32, 0)            # quality
    struct.pack_into("<I", h, 36, compression)
    struct.pack_into("<I", h, 40, 0)            # orientation
    return bytes(h)


def pbm_ref(rows):
    """The 1bpp rows the decoder must reproduce, as a PBM body."""
    return b"".join(rows)


def to1bit(row, bpc, colors, y, width):
    """Reference conversion for 8-bit sources (Bayer threshold, same matrix)."""
    bayer = [
        [0, 32, 8, 40, 2, 34, 10, 42],
        [48, 16, 56, 24, 50, 18, 58, 26],
        [12, 44, 4, 36, 14, 46, 6, 38],
        [60, 28, 52, 20, 62, 30, 54, 22],
        [3, 35, 11, 43, 1, 33, 9, 41],
        [51, 19, 59, 27, 49, 17, 57, 25],
        [15, 47, 7, 39, 13, 45, 5, 37],
        [63, 31, 55, 23, 61, 29, 53, 21],
    ]
    bits = bytearray((width + 7) // 8)
    for x in range(width):
        if colors == 1:
            gray = row[x]
        else:
            r, g, b = row[x * 3], row[x * 3 + 1], row[x * 3 + 2]
            gray = (299 * r + 587 * g + 114 * b) // 1000
        if gray < bayer[y & 7][x & 7] * 4 + 2:
            bits[x >> 3] |= 0x80 >> (x & 7)
    return bytes(bits)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("pwg")
    ap.add_argument("pbm")
    ap.add_argument("--width", type=int, default=800)
    ap.add_argument("--height", type=int, default=600)
    ap.add_argument("--bpc", type=int, default=1, choices=(1, 8))
    ap.add_argument("--colors", type=int, default=1, choices=(1, 3))
    ap.add_argument("--pages", type=int, default=1)
    ap.add_argument("--none", action="store_true", help="no compression")
    ap.add_argument("--quick", action="store_true",
                    help="row-level pattern, for full-page performance runs")
    a = ap.parse_args()

    compression = 0 if a.none else 1
    blob = bytearray()
    ref = bytearray()
    for p in range(a.pages):
        if a.bpc == 1:
            rows = (quick_rows(a.width, a.height, p) if a.quick
                    else bitmap(a.width, a.height, p))
        else:
            rows = gray_rows(a.width, a.height, p, a.colors)
        blob += header(a.width, a.height, a.bpc, a.colors, compression)
        bits = bytearray()
        for y, r in enumerate(rows):
            blob += r if a.none else packbits(r)
            bits += r if a.bpc == 1 else to1bit(r, a.bpc, a.colors, y,
                                                a.width)
        ref += b"P4\n%u %u\n" % (a.width, a.height) + bits

    open(a.pwg, "wb").write(bytes(blob))
    open(a.pbm, "wb").write(bytes(ref))
    print("%s: %d page(s) %ux%u %dbpc %d colour(s) comp=%d, %d bytes"
          % (a.pwg, a.pages, a.width, a.height, a.bpc, a.colors,
             compression, len(blob)))
    print("%s: %d bytes" % (a.pbm, len(ref)))


if __name__ == "__main__":
    sys.exit(main())
