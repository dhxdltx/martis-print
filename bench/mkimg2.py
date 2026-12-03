#!/usr/bin/env python3
"""N-page image-heavy PostScript (halftoner stress: gradient + noise)."""
import sys
n = int(sys.argv[1]) if len(sys.argv) > 1 else 4
w, h = 600, 800
out = sys.argv[2] if len(sys.argv) > 2 else "img4.ps"
rows = []
for y in range(h):
    row = bytearray(w)
    for x in range(w):
        row[x] = ((x * 5 + y * 11) ^ ((x * y) >> 6)) & 0xFF
    rows.append(bytes(row).hex().encode() + b"\n")
with open(out, "wb") as f:
    f.write(b"%!PS-Adobe-3.0\n")
    f.write(("%%%%Pages: %d\n" % n).encode())
    f.write(b"%%BoundingBox: 0 0 595 842\n%%EndComments\n")
    for p in range(n):
        f.write(b"gsave 0 0 595 842 rectclip\n")
        f.write(("%d %d 8 [%d 0 0 -%d 0 %d] {currentfile %d string readhexstring pop} "
                 "image\n" % (w, h, w, h, h, w)).encode())
        for r in rows:
            f.write(r)
        f.write(b"grestore\nshowpage\n")
    f.write(b"%%EOF\n")
print("wrote %s (%d pages, %dx%d)" % (out, n, w, h))
