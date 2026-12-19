#!/usr/bin/env python3
"""gen_pwg.py - build a PWG Raster (PWG 5102.4) sample and its PBM reference.

Used to test the daemon's raster decoder without a Windows PC in the loop:
the same bitmap is emitted twice, once as a PWG Raster page (what Microsoft's
IPP class driver sends) and once as the PBM the decoder is expected to
produce. A byte-for-byte match between `pwg_to_pbm` output and the reference
PBM proves the header parsing, the run loop and the bit order.

    python gen_pwg.py out.pwg out.pbm [--width N] [--height N]
                      [--bpc 1|8] [--colors 1|3] [--pages N] [--dpi N]
                      [--fill] [--quick]

Layout written (PWG 5102.4 section 4; all multi-byte fields big-endian):

    "RaS2" once at the start of the file,
    then per page: a fixed 1796-byte header (Table 1) followed by rows
    header: MediaClass "PwgRaster" at 0, HWResolution at 276/280,
            Width 372, Height 376, BitsPerColor 384, BitsPerPixel 388,
            BytesPerLine 392, ColorOrder 396 (0 = chunky), ColorSpace 400,
            NumColors 420
    rows:   per row group one repeat byte (row appears repeat+1 times) and
            the row as runs in bytes-per-pixel units:
              0..127    repeat the next unit c+1 times
              129..255  copy 257-c units literally
              128       fill the rest of the row white and stop

--fill emits the 0x80 end-of-row marker for white tails (what Apple-style
encoders do and Windows may); without it the row is written with runs only
(what CUPS' writer does). Both must decode to the same PBM.

--quick uses a row-level pattern for full-page sizes: brute-forcing 35 million
pixels through Python is not a test of the decoder, it is a test of CPython.
"""

import argparse
import struct
import sys

HEADER_SIZE = 1796
SYNC = b"RaS2"

# ColorSpaceEnum (cups_cspace_t) values used by PWG Raster.
CS_K = 3        # 1bpp black_1
CS_SW = 18      # 8bpp sgray_8
CS_SRGB = 19    # 24bpp srgb_8

# One unit per pixel for 1bpp/8bpp, 3 for 24bpp: run counts count these.
MODE = {
    (1, 1): dict(cs=CS_K, bpc=1, bpp=1, unit=1, fill=0x00, ncolors=1),
    (8, 1): dict(cs=CS_SW, bpc=8, bpp=8, unit=1, fill=0xff, ncolors=1),
    (8, 3): dict(cs=CS_SRGB, bpc=8, bpp=24, unit=3, fill=0xff, ncolors=3),
}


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


def units_of(row, unit):
    if unit == 1:
        return [bytes((b,)) for b in row]
    return [row[i:i + unit] for i in range(0, len(row), unit)]


def encode_row(units, fill, use_fill):
    """One row as runs, in unit pixels. CUPS' modified PackBits."""
    n = len(units)
    out = bytearray()
    white = bytes((fill,)) * len(units[0]) if units else None
    tail_white = [False] * (n + 1)
    tail_white[n] = True
    if use_fill and white is not None:
        for k in range(n - 1, -1, -1):
            tail_white[k] = tail_white[k + 1] and units[k] == white
    i = 0
    while i < n:
        if tail_white[i]:
            out.append(128)                    # end of row, rest is white
            break
        j = i + 1
        while j < n and units[j] == units[i] and (j - i) < 128:
            j += 1
        run = j - i
        if run >= 2:
            out.append(run - 1)                # c < 128: repeat c+1 times
            out += units[i]
            i = j
            continue
        start = i
        while i < n and (i - start) < 128:
            k = i + 1
            while k < n and units[k] == units[i] and (k - i) < 128:
                k += 1
            if (k - i) >= 3:                   # a real run starts here
                break
            i += 1
        cnt = i - start
        if cnt == 1:
            out.append(0)                      # single unit: repeat x1
            out += units[start]
        else:
            out.append(257 - cnt)              # c > 128: copy 257-c units
            for t in range(start, i):
                out += units[t]
    return bytes(out)


def header(width, height, m, pages, dpi):
    h = bytearray(HEADER_SIZE)
    bpc, bpp = m["bpc"], m["bpp"]
    bpl = (width * bpp + 7) // 8
    h[0:len(b"PwgRaster")] = b"PwgRaster"
    struct.pack_into(">I", h, 272, 0)                  # Duplex: simplex
    struct.pack_into(">II", h, 276, dpi, dpi)          # HWResolution
    struct.pack_into(">II", h, 372, width, height)     # Width, Height
    struct.pack_into(">I", h, 384, bpc)                # BitsPerColor
    struct.pack_into(">I", h, 388, bpp)                # BitsPerPixel
    struct.pack_into(">I", h, 392, bpl)                # BytesPerLine
    struct.pack_into(">I", h, 396, 0)                  # ColorOrder: chunky
    struct.pack_into(">I", h, 400, m["cs"])            # ColorSpace
    struct.pack_into(">I", h, 420, m["ncolors"])       # NumColors
    struct.pack_into(">I", h, 452, pages)              # TotalPageCount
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
    ap.add_argument("--dpi", type=int, default=600)
    ap.add_argument("--fill", action="store_true",
                    help="use the 0x80 end-of-row marker for white tails")
    ap.add_argument("--quick", action="store_true",
                    help="row-level pattern, for full-page performance runs")
    a = ap.parse_args()

    m = MODE[(a.bpc, a.colors)]
    unit = m["unit"]

    blob = bytearray(SYNC)
    ref = bytearray()
    for p in range(a.pages):
        if a.bpc == 1:
            rows = (quick_rows(a.width, a.height, p) if a.quick
                    else bitmap(a.width, a.height, p))
        else:
            rows = gray_rows(a.width, a.height, p, a.colors)

        blob += header(a.width, a.height, m, a.pages, a.dpi)

        units = [units_of(r, unit) for r in rows]
        # Group identical consecutive rows behind one repeat byte.
        i = 0
        while i < len(units):
            j = i + 1
            while j < len(units) and units[j] == units[i] and (j - i) < 256:
                j += 1
            blob.append(j - i - 1)                  # 0..255
            blob += encode_row(units[i], m["fill"], a.fill)
            i = j

        bits = bytearray()
        for y, r in enumerate(rows):
            bits += r if a.bpc == 1 else to1bit(r, a.bpc, a.colors, y,
                                               a.width)
        ref += b"P4\n%u %u\n" % (a.width, a.height) + bits

    open(a.pwg, "wb").write(bytes(blob))
    open(a.pbm, "wb").write(bytes(ref))
    print("%s: %d page(s) %ux%u %dbpc %d colour(s) cs=%d fill=%s, "
          "%d bytes"
          % (a.pwg, a.pages, a.width, a.height, a.bpc, a.colors, m["cs"],
             "0x80" if a.fill else "runs", len(blob)))
    print("%s: %d bytes" % (a.pbm, len(ref)))


if __name__ == "__main__":
    sys.exit(main())
