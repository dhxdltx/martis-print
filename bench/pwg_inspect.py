#!/usr/bin/env python3
"""Look at a PWG Raster document that the daemon could not decode.

    python bench/pwg_inspect.py /tmp/martis-bad.pwg

Prints the first bytes as hex and as text, decodes the standard 1796-byte
PWG page header (PWG 5102.4 Table 1, big-endian) the way pwg.c does, and
reports whether the file is really PWG Raster or something else.
"""

import struct
import sys

SYNC = b"RaS2"
UF = b"UNIRAST"
HDR = 1796

# Byte offsets in the fixed 1796-byte page header (big-endian u32).
OFF = {
    "hwres_x": 276, "hwres_y": 280,
    "width": 372, "height": 376,
    "bits_per_color": 384, "bits_per_pixel": 388, "bytes_per_line": 392,
    "color_order": 396, "color_space": 400, "num_colors": 420,
}


def u32(buf, off):
    return struct.unpack_from(">I", buf, off)[0]


def cstr(buf, off, n=64):
    s = buf[off:off + n].split(b"\0", 1)[0]
    return s.decode("ascii", "replace")


def show(blob):
    print("size      %d bytes" % len(blob))
    print("first 32  %s" % blob[:32].hex(" "))
    txt = "".join(chr(c) if 32 <= c < 127 else "." for c in blob[:32])
    print("as text   %s" % txt)

    if blob.startswith(UF):
        print("verdict   Apple URF (UNIRAST), not PWG Raster")
        return

    if not blob.startswith(SYNC):
        print("verdict   no RaS2 sync word at offset 0")
        return

    if len(blob) < 4 + HDR:
        print("verdict   shorter than sync + one page header")
        return

    h = blob[4:4 + HDR]
    cls = cstr(h, 0)
    w = u32(h, OFF["width"])
    ht = u32(h, OFF["height"])
    bpc = u32(h, OFF["bits_per_color"])
    bpp = u32(h, OFF["bits_per_pixel"])
    bpl = u32(h, OFF["bytes_per_line"])
    order = u32(h, OFF["color_order"])
    cs = u32(h, OFF["color_space"])
    nc = u32(h, OFF["num_colors"])
    rx = u32(h, OFF["hwres_x"])
    ry = u32(h, OFF["hwres_y"])
    want_bpl = (w * bpp + 7) // 8
    print("mediaclass %r" % cls)
    print("geometry  %dx%d @ %dx%d dpi" % (w, ht, rx, ry))
    print("depth     bpc=%d bpp=%d bytes/line=%d (expected %d), "
          "order=%d cs=%d colors=%d" % (bpc, bpp, bpl, want_bpl, order, cs,
                                        nc))

    ok = (0 < w <= 40000 and 0 < ht <= 40000 and bpc > 0 and bpp > 0
          and bpl == want_bpl and order == 0)
    if ok:
        print("verdict   looks like a real PWG Raster header "
              "(row data from offset %d)" % (4 + HDR))
    else:
        print("verdict   NOT a valid PWG Raster page header")
        # Old, wrong layout: little-endian version@4, len@8, ... -- say so.
        if len(blob) >= 44:
            ver = struct.unpack_from("<I", blob, 4)[0]
            if ver == 2:
                print("          (has a little-endian 'version 2' at offset 4:"
                      " a PWG header that is not big-endian)")


def main():
    if len(sys.argv) != 2:
        sys.stderr.write(__doc__)
        return 2
    with open(sys.argv[1], "rb") as f:
        show(f.read())
    return 0


if __name__ == "__main__":
    sys.exit(main())
