#!/usr/bin/env python3
"""Look at a PWG Raster document that the daemon could not decode.

    python bench/pwg_inspect.py /tmp/martis-bad.pwg

Prints the first bytes as hex and as text, decodes the standard 1796-byte
header the way pwg.c does, and reports whether the file is really PWG Raster
or something that merely starts with the sync word (clients do exist that
write a "signature" instead of a header -- the string "PwgRaster" at offset 4
is the tell).
"""

import struct
import sys

SYNC = b"RaS2"
URF = b"UNIRAST"
HDR = 1796


def u32(buf, off):
    return struct.unpack_from("<I", buf, off)[0]


def show(blob):
    print("size      %d bytes" % len(blob))
    print("first 32  %s" % blob[:32].hex(" "))
    txt = "".join(chr(c) if 32 <= c < 127 else "." for c in blob[:32])
    print("as text   %s" % txt)

    if blob.startswith(URF):
        print("verdict   Apple URF (UNIRAST), not PWG Raster")
        return

    if not blob.startswith(SYNC):
        print("verdict   no RaS2 sync word at offset 0")
        return

    if len(blob) < HDR:
        print("verdict   shorter than one page header")
        return

    ver = u32(blob, 4)
    hlen = u32(blob, 8)
    height = u32(blob, 12)
    width = u32(blob, 16)
    bpc = u32(blob, 20)
    cs = u32(blob, 24)
    comp = u32(blob, 36)
    print("ver       %d %s" % (ver, "" if ver == 2 else "<- not 2, not a header"))
    print("hdr size  %d %s" % (hlen, "" if hlen >= HDR else "<- too small"))
    print("geometry  %dx%d" % (width, height))
    print("bpc/cs    %d / %d   compression %d" % (bpc, cs, comp))

    if ver == 2 and hlen >= HDR and 0 < width <= 40000 and 0 < height <= 40000:
        print("verdict   looks like a real PWG Raster header")
        print("data      %d bytes of page data after the header"
              % (len(blob) - hlen))
        return

    # Not a header: is the signature + a real header further in?
    print("verdict   NOT a standard page header at offset 0")
    for off in range(4, min(len(blob), 65536) - 4):
        if blob[off:off + 4] != SYNC:
            continue
        if len(blob) < off + HDR:
            continue
        ver2 = u32(blob, off + 4)
        hlen2 = u32(blob, off + 8)
        w2 = u32(blob, off + 16)
        h2 = u32(blob, off + 12)
        if ver2 == 2 and HDR <= hlen2 <= 4096 and 0 < w2 <= 40000 and 0 < h2 <= 40000:
            print("found     a valid header at offset %d: %dx%d, hlen %d"
                  % (off, w2, h2, hlen2))
            return
    print("found     no valid page header in the first 64 KiB")


def main():
    if len(sys.argv) != 2:
        sys.stderr.write(__doc__)
        return 2
    with open(sys.argv[1], "rb") as f:
        show(f.read())
    return 0


if __name__ == "__main__":
    sys.exit(main())
