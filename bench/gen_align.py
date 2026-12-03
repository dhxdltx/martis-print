#!/usr/bin/env python3
"""A page whose only job is to make paper skew visible.

Nothing is scaled and nothing is rotated: an A4 page into an A4 sheet, so any
tilt on the paper comes from the feed mechanism, not from the pipeline.
"""

W = 595.0
H = 842.0
MM = 72.0 / 25.4

out = []
add = out.append

add("%!PS-Adobe-3.0")
add("%%Pages: 1")
add("%%BoundingBox: 0 0 595 842")
add("%%Title: Align check")
add("%%EndComments")
add(f"<< /PageSize [{W} {H}] >> setpagedevice")
add("1 setgray 0 0 595 842 rectfill")
add("0 setgray")

# Full-width cross: the long arms make a 1 degree tilt obvious.
add("1 setlinewidth")
add(f"0 {H/2:.4f} moveto {W} {H/2:.4f} lineto stroke")
add(f"{W/2:.4f} 0 moveto {W/2:.4f} {H} lineto stroke")

# 10 mm frame
m = 10 * MM
add(f"{m:.4f} {m:.4f} {W-2*m:.4f} {H-2*m:.4f} rectstroke")

# 20 mm frame, so a tilt that makes the two frames touch is measurable
m2 = 20 * MM
add(f"{m2:.4f} {m2:.4f} {W-2*m2:.4f} {H-2*m2:.4f} rectstroke")

# Corner L marks, 30 mm legs
add("2 setlinewidth")
L = 30 * MM
add(f"0 0 moveto {L:.4f} 0 rlineto 0 {L:.4f} rlineto stroke")
add(f"{W} 0 moveto -{L:.4f} 0 rlineto 0 {L:.4f} rlineto stroke")
add(f"0 {H} moveto {L:.4f} 0 rlineto 0 -{L:.4f} rlineto stroke")
add(f"{W} {H} moveto -{L:.4f} 0 rlineto 0 -{L:.4f} rlineto stroke")

# Centre target
add("1 setlinewidth")
r = 5 * MM
add(f"{W/2-r:.4f} {H/2-r:.4f} {2*r:.4f} {2*r:.4f} rectstroke")

add("/Helvetica findfont 16 scalefont setfont")
add(f"{W/2} {H-30*MM:.4f} moveto (ALIGN CHECK) dup stringwidth pop -2 div 0 rmoveto show")

add("/Helvetica findfont 9 scalefont setfont")
add(f"{W/2} {30*MM:.4f} moveto (frame must stay parallel to all four paper edges) dup stringwidth pop -2 div 0 rmoveto show")

add("showpage")
add("%%EOF")

open("align.ps", "w", newline="\n").write("\n".join(out) + "\n")
print("wrote align.ps")
