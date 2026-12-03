#!/usr/bin/env python3
"""Generate a PostScript page dominated by a large bitmap image.

Used to measure the Ghostscript side of the pipeline on image-heavy pages
(the case where rendering, not encoding, can become the bottleneck).
"""
import sys

w = int(sys.argv[1]) if len(sys.argv) > 1 else 1200
h = int(sys.argv[2]) if len(sys.argv) > 2 else 1600
out = sys.argv[3] if len(sys.argv) > 3 else "img.ps"

# 8-bit gray image, deterministic pseudo-random noise + a gradient: hard for
# the halftoner, worst case for gs at 600 dpi.
rows = []
for y in range(h):
    row = bytearray(w)
    for x in range(0, w, 1):
        row[x] = ((x * 7 + y * 13) ^ ((x * y) >> 5)) & 0xFF
    rows.append(bytes(row))

with open(out, "wb") as f:
    f.write(b"%!PS-Adobe-3.0\n%%Pages: 1\n%%BoundingBox: 0 0 595 842\n%%EndComments\n")
    f.write(b"gsave 0 0 595 842 rectclip\n")
    f.write(("%d %d 8 [%d 0 0 -%d 0 %d] {currentfile %d string readhexstring pop} "
             "image\n" % (w, h, w, h, h, w)).encode())
    for r in rows:
        f.write(r.hex().encode() + b"\n")
    f.write(b"grestore\nshowpage\n%%EOF\n")
print("wrote %s (%dx%d)" % (out, w, h))
