#!/usr/bin/env python3
"""Generate an A4 margin-calibration page as PostScript with absolute coordinates."""

W = 595.276
H = 841.89
MM = 72.0 / 25.4
BAR = 10.0          # solid bar width, mm, measured from paper edge
TICK_FROM = 10      # mm
TICK_TO = 40        # mm
NUM_AT = 22         # mm, distance from paper edge to number baseline

out = []
add = out.append


def mm(v):
    return round(v * MM, 4)


add("%!PS-Adobe-3.0")
add("%%Pages: 1")
add("%%BoundingBox: 0 0 596 842")
add("%%Title: Margin calibration")
add("%%EndComments")
add(f"<< /PageSize [{W} {H}] >> setpagedevice")
add("1 setgray 0 0 W H rectfill".replace("W", str(W)).replace("H", str(H)))
add("0 setgray")

# ---- four solid bars ----
b = mm(BAR)
add(f"0 0 {W} {b} rectfill")
add(f"0 {round(H-b,4)} {W} {b} rectfill")
add(f"0 0 {b} {H} rectfill")
add(f"{round(W-b,4)} 0 {b} {H} rectfill")

# ---- ticks ----
def tlen(i):
    if i % 15 == 0:
        return mm(7)
    if i % 5 == 0:
        return mm(5)
    return mm(3)


add("0.35 setlinewidth")
for i in range(TICK_FROM, TICK_TO + 1):
    x = mm(i)
    L = tlen(i)
    # bottom: upward from y=BAR
    add(f"{x} {b} moveto 0 {L} rlineto stroke")
    # top: downward from y=H-BAR
    add(f"{x} {round(H-b,4)} moveto 0 -{L} rlineto stroke")
    # left: rightward from x=BAR
    y = mm(i)
    add(f"{b} {y} moveto {L} 0 rlineto stroke")
    # right: leftward from x=W-BAR
    add(f"{round(W-b,4)} {y} moveto -{L} 0 rlineto stroke")

# ---- numbers ----
add("/Helvetica findfont 7 scalefont setfont")
for i in range(0, TICK_TO + 1, 5):
    s = str(i)
    sw = 0.556 * 7 * len(s)  # rough Helvetica digit width, refined by gs anyway
    x = mm(i)
    add(f"gsave {round(x,4)} {mm(NUM_AT)} translate 0 0 moveto ({s}) show grestore")
    add(f"gsave {round(x,4)} {round(H-mm(NUM_AT),4)} translate 0 0 moveto ({s}) show grestore")
    y = mm(i)
    add(f"gsave {mm(NUM_AT)} {round(y,4)} translate 0 -2.5 moveto ({s}) show grestore")
    add(f"gsave {round(W-mm(NUM_AT),4)} {round(y,4)} translate 0 -2.5 moveto ({s}) show grestore")

# ---- corner L marks ----
add("2.5 setlinewidth")
L = mm(20)
add(f"0 0 moveto {L} 0 rlineto 0 {L} rlineto stroke")
add(f"{W} 0 moveto -{L} 0 rlineto 0 {L} rlineto stroke")
add(f"0 {H} moveto {L} 0 rlineto 0 -{L} rlineto stroke")
add(f"{W} {H} moveto -{L} 0 rlineto 0 -{L} rlineto stroke")

# ---- 100 mm square, centred ----
add("1 setlinewidth")
cx = W / 2
cy = H / 2
q = mm(50)
add(f"{round(cx-q,4)} {round(cy-q,4)} {mm(100)} {mm(100)} rectstroke")

add("/Helvetica findfont 11 scalefont setfont")
add(f"{cx} {round(cy+mm(30),4)} moveto (MARGIN CALIBRATION) dup stringwidth pop -2 div 0 rmoveto show")

add("/Helvetica findfont 8 scalefont setfont")
lines = [
    (14, "solid bar = 10 mm wide, drawn from the physical paper edge"),
    (8, "residual bar width = 10 mm - unprintable margin"),
    (2, "or read the outermost visible tick number"),
    (-6, "inner box = exactly 100 x 100 mm"),
    (-14, "use the inner box to calibrate the scan resolution"),
]
for dy, txt in lines:
    add(f"{cx} {round(cy+mm(dy),4)} moveto ({txt}) dup stringwidth pop -2 div 0 rmoveto show")

add("/Helvetica findfont 10 scalefont setfont")
add(f"{cx} {round(H-mm(50),4)} moveto (TOP EDGE) dup stringwidth pop -2 div 0 rmoveto show")
add(f"{cx} {mm(50)} moveto (BOTTOM EDGE) dup stringwidth pop -2 div 0 rmoveto show")

add("showpage")
add("%%EOF")

open("calib.ps", "w", newline="\n").write("\n".join(out) + "\n")
print("wrote calib.ps", len(out), "lines")
