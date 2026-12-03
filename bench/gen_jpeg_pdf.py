#!/usr/bin/env python3
"""gen_jpeg_pdf.py - wrap a JPEG in a one-page PDF (reference implementation).

This is the oracle for the daemon's own wrapper (`jpeg_pdf_parts()` in
martis-print/src/printjob.c): the same object layout, the same layout maths,
written independently in Python so a disagreement shows up instead of both
sides being wrong the same way.

    python3 gen_jpeg_pdf.py photo.jpg out.pdf [orient] [--paper a4] [--margin 5]

orient: EXIF orientation 1..8 (default: read the EXIF tag, else 1).
Exit codes: 0 ok, 2 bad usage, 3 unparsable JPEG.
"""

import struct
import sys

SOF = [0xC0, 0xC1, 0xC2, 0xC3, 0xC5, 0xC6, 0xC7,
       0xC9, 0xCA, 0xCB, 0xCD, 0xCE, 0xCF]
PAPER = {"a4": (595.0, 842.0), "a5": (420.0, 595.0), "letter": (612.0, 792.0)}


def segments(data):
    """Yield (marker, payload) for every segment up to the first SOF."""
    i = 2
    while i < len(data) - 3:
        if data[i] != 0xFF:
            raise ValueError("bad marker at %d" % i)
        m = data[i + 1]
        if m in (0xD8, 0x01) or 0xD0 <= m <= 0xD7:
            i += 2
            continue
        ln = struct.unpack(">H", data[i + 2:i + 4])[0]
        yield m, data[i + 4:i + 2 + ln]
        if m in SOF:
            return
        i += 2 + ln


def probe(data):
    w = h = comps = 0
    orient = adobe = 0
    for m, p in segments(data):
        if m in SOF:
            h, w = struct.unpack(">HH", p[1:5])
            comps = p[5]
        elif m == 0xE1 and p[:6] == b"Exif\0\0":
            orient = exif_orientation(p[6:])
        elif m == 0xEE and p[:5] == b"Adobe":
            adobe = 1
    if not w or not h:
        raise ValueError("no frame header")
    return w, h, comps, orient or 1, adobe


def exif_orientation(t):
    le = t[:2] == b"II"
    if not le and t[:2] != b"MM":
        return 0
    u16 = (lambda o: struct.unpack("<H", t[o:o + 2])[0]) if le else \
          (lambda o: struct.unpack(">H", t[o:o + 2])[0])
    u32 = (lambda o: struct.unpack("<I", t[o:o + 4])[0]) if le else \
          (lambda o: struct.unpack(">I", t[o:o + 4])[0])
    if u16(2) != 42:
        return 0
    ifd = u32(4)
    n = min(u16(ifd), 512)
    for i in range(n):
        e = ifd + 2 + i * 12
        if e + 12 > len(t):
            break
        if u16(e) == 0x0112:
            return u16(e + 8)
    return 0


def build(path, out, orient=None, paper="a4", margin=5.0):
    data = open(path, "rb").read()
    w, h, comps, ex_orient, adobe = probe(data)
    if orient is None:
        orient = ex_orient
    swap = 5 <= orient <= 8
    dw, dh = (h, w) if swap else (w, h)

    pw, ph = PAPER[paper]
    pw -= 2.0 * margin * 72.0 / 25.4
    ph -= 2.0 * margin * 72.0 / 25.4

    s = min(pw / dw, ph / dh)
    bw, bh = s * dw, s * dh
    sx = {1: (1, 0, 0, 1), 2: (-1, 0, 0, 1), 3: (-1, 0, 0, -1), 4: (1, 0, 0, -1),
          5: (0, -1, -1, 0), 6: (0, -1, 1, 0), 7: (0, 1, 1, 0), 8: (0, 1, -1, 0)}[orient]
    a, b, c, d = sx[0] * bw, sx[1] * bh, sx[2] * bw, sx[3] * bh
    xs = [0, a, c, a + c]
    ys = [0, b, d, b + d]
    e = (pw - bw) / 2.0 - min(xs)
    f = (ph - bh) / 2.0 - min(ys)

    cs = {1: "/DeviceGray", 3: "/DeviceRGB", 4: "/DeviceCMYK"}[comps]
    dec = " /Decode [1 0 1 0 1 0 1 0]" if comps == 4 and adobe else ""
    content = ("q %.4f %.4f %.4f %.4f %.4f %.4f cm /Im0 Do Q\n"
               % (a, b, c, d, e, f)).encode()

    objs = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        ("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %.4f %.4f] "
         "/Resources << /XObject << /Im0 5 0 R >> >> /Contents 4 0 R >>"
         % (pw, ph)).encode(),
        b"<< /Length %d >>\nstream\n" % len(content) + content + b"endstream",
    ]
    # Object 5 is special: its stream data is the JPEG itself, so "endobj"
    # cannot be emitted with the others -- it belongs after the image bytes.
    obj5 = ("<< /Type /XObject /Subtype /Image /Width %d /Height %d "
            "/ColorSpace %s%s /BitsPerComponent 8 /Filter /DCTDecode "
            "/Length %d >>\nstream\n"
            % (w, h, cs, dec, len(data))).encode()

    blob = bytearray(b"%PDF-1.4\n% Martis Print\n")
    offsets = []
    for i, o in enumerate(objs, 1):
        offsets.append(len(blob))
        blob += b"%d 0 obj\n" % i + o + b"\nendobj\n"
    offsets.append(len(blob))
    blob += b"5 0 obj\n" + obj5 + data + b"\nendstream\nendobj\n"
    xref = len(blob)
    blob += b"xref\n0 6\n0000000000 65535 f \n"
    for o in offsets:
        blob += b"%010d 00000 n \n" % o
    blob += (b"trailer\n<< /Size 6 /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n"
             % xref)
    open(out, "wb").write(bytes(blob))
    return dict(w=w, h=h, comps=comps, orient=orient, cm=(a, b, c, d, e, f))


if __name__ == "__main__":
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    opts = dict(p.split("=", 1) for p in sys.argv[1:] if "=" in p and p.startswith("--"))
    if len(args) < 2:
        print(__doc__)
        sys.exit(2)
    o = int(args[2]) if len(args) > 2 else None
    try:
        info = build(args[0], args[1], o,
                     opts.get("--paper", "a4"), float(opts.get("--margin", 5)))
    except (ValueError, KeyError, OSError) as e:
        print("error: %s" % e, file=sys.stderr)
        sys.exit(3)
    print("%s %dx%d comps=%d orient=%d cm=[%.2f %.2f %.2f %.2f %.2f %.2f]"
          % ((args[1],) + (info["w"], info["h"], info["comps"], info["orient"])
             + info["cm"]))
