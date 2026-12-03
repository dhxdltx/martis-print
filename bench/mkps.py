#!/usr/bin/env python3
"""Generate a multi-page PostScript test document for render benchmarking.

Usage: mkps.py <pages> <out.ps> [--dense]

The page content is deliberately mixed: a filled header bar, a body of text
lines and a small vector chart, i.e. something closer to a real office
document than a blank page.
"""
import sys


def page(n, total, dense):
    lines = []
    lines.append("%!PS-Adobe-3.0" if n == 1 else "")
    if n == 1:
        lines += ["%%Title: Martis render bench", "%%Pages: %d" % total,
                  "%%BoundingBox: 0 0 595 842", "%%EndComments"]
    lines += [
        "gsave 0.90 setgray 0 792 595 50 rectfill grestore",
        "0 setgray /Helvetica-Bold findfont 22 scalefont setfont",
        "40 810 moveto (Render Benchmark) show",
        "/Helvetica findfont 12 scalefont setfont",
        "40 42 moveto (page %d of %d) show" % (n, total),
        "/Helvetica findfont 10 scalefont setfont",
    ]
    y = 760
    rows = 60 if dense else 20
    for i in range(rows):
        lines.append("40 %d moveto (Line %02d: the quick brown fox jumps over "
                     "the lazy dog 0123456789) show" % (y, i))
        y -= 12
    # small vector chart
    lines.append("0 setgray 2 setlinewidth 40 90 moveto")
    for i in range(24):
        lines.append("%d %d lineto" % (40 + i * 21, 90 + (i * 37 % 120)))
    lines.append("stroke")
    for i in range(40):
        lines.append("0.4 setgray %d 60 8 20 rectfill" % (40 + i * 12))
    lines.append("showpage")
    return "\n".join(x for x in lines if x != "")


def main():
    n = int(sys.argv[1])
    out = sys.argv[2]
    dense = "--dense" in sys.argv
    with open(out, "w") as f:
        f.write("\n".join(page(i + 1, n, dense) for i in range(n)))
        f.write("\n%%EOF\n")
    print("wrote %s (%d pages, dense=%s)" % (out, n, dense))


if __name__ == "__main__":
    main()
