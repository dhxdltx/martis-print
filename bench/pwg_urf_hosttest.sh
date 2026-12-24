#!/bin/sh
# Host-side check of the PWG Raster / URF decoders (no printer, no device).
#
#   sh bench/pwg_urf_hosttest.sh [workdir]
#
# Compiles martis-print/src/{pwg,urf}.c on the host and runs the synthetic
# samples from gen_pwg.py / gen_urf.py through them, comparing the decoded
# PBMs byte for byte with the expected PBM the generators computed straight
# from the pixels. Needs cc and python3.
set -u

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
W=${1:-/tmp/raster-hosttest}
mkdir -p "$W" || exit 2
fail=0
pass=0

cc -O2 -Wall -Wextra -I"$ROOT/martis-print/src" \
   -o "$W/raster_decode" "$HERE/raster_decode.c" \
   "$ROOT/martis-print/src/pwg.c" "$ROOT/martis-print/src/urf.c" || {
	echo "compile failed"; exit 2; }

ok() { pass=$((pass + 1)); echo "  [ OK ] $*"; }
bad() { fail=$((fail + 1)); echo "  [FAIL] $*"; }

# decode <fmt> <sample> <expected> <want_dpi>
decode() {
	fmt=$1; s=$2; e=$3; dpi=$4
	"$W/raster_decode" "$fmt" "$s" "$W/out.pbm" "$dpi" >"$W/out.log" 2>&1
	rc=$?
	if [ $rc -ne 0 ]; then
		bad "$s: decoder rc=$rc ($(cat "$W/out.log"))"
	elif cmp -s "$W/out.pbm" "$e"; then
		ok "$(basename "$s") -> $(wc -c < "$W/out.pbm") bytes identical"
	else
		bad "$s: output differs from expected PBM"
	fi
}

# must_refuse <fmt> <sample> <want_dpi> <why>
must_refuse() {
	fmt=$1; s=$2; dpi=$3; why=$4
	if "$W/raster_decode" "$fmt" "$s" "$W/out.pbm" "$dpi" >"$W/out.log" 2>&1; then
		bad "$(basename "$s"): decoded, expected refusal ($why)"
	else
		ok "$(basename "$s") refused: $why"
	fi
}

cd "$W" || exit 2

echo "== PWG Raster (PWG 5102.4) =="
for mode in "--bpc 1 --colors 1" "--bpc 8 --colors 1" "--bpc 8 --colors 3"; do
	for fill in "" "--fill"; do
		tag=$(echo "$mode $fill" | tr -cd 'a-z0-9')
		python3 "$HERE/gen_pwg.py" "p_$tag.pwg" "p_$tag.pbm" $mode $fill \
			--width 800 --height 600 >/dev/null || bad "gen_pwg $mode $fill"
		decode pwg "p_$tag.pwg" "p_$tag.pbm" 600
	done
done
python3 "$HERE/gen_pwg.py" p3.pwg p3.pbm --pages 3 --width 800 --height 600 --fill >/dev/null
decode pwg p3.pwg p3.pbm 600
python3 "$HERE/gen_pwg.py" pa4.pwg pa4.pbm --width 4961 --height 7016 --quick --fill >/dev/null
decode pwg pa4.pwg pa4.pbm 600
must_refuse pwg pa4.pwg 300 "page header says 600 dpi, encoder wants 300"

echo "== Apple Raster (URF) =="
for bpp in 8 24; do
	python3 "$HERE/gen_urf.py" "u_$bpp.urf" "u_$bpp.pbm" --bpp $bpp \
		--width 800 --height 600 --dpi 600 >/dev/null || bad "gen_urf bpp=$bpp"
	decode urf "u_$bpp.urf" "u_$bpp.pbm" 600
done
python3 "$HERE/gen_urf.py" u3.urf u3.pbm --pages 3 --bpp 24 --width 800 --height 600 >/dev/null
decode urf u3.urf u3.pbm 600
must_refuse urf u_24.urf 300 "page header says 600 dpi, encoder wants 300"

echo "== cross-check: independent decoders agree with the C code =="
python3 "$HERE/urf_ref.py" u_24.urf urf_ref.pbm >/dev/null 2>&1 &&
	cmp -s urf_ref.pbm u_24.pbm && ok "urf_ref.py == expected PBM (24bpp)" ||
	bad "urf_ref.py disagrees on 24bpp"
python3 "$HERE/urf_ref.py" u_8.urf urf_ref8.pbm >/dev/null 2>&1 &&
	cmp -s urf_ref8.pbm u_8.pbm && ok "urf_ref.py == expected PBM (8bpp)" ||
	bad "urf_ref.py disagrees on 8bpp"

echo "== hand-built spec fixtures (independent of the generators) =="
python3 - <<'PY' || bad "fixture generation"
import struct
H = 1796
# --- PWG: 8x3, black_1, row0 = AA, rows1-2 = F0 (repeat 1) ---
h = bytearray(H)
h[0:9] = b"PwgRaster"
struct.pack_into(">II", h, 276, 600, 600)
struct.pack_into(">II", h, 372, 8, 3)
struct.pack_into(">I", h, 384, 1); struct.pack_into(">I", h, 388, 1)
struct.pack_into(">I", h, 392, 1); struct.pack_into(">I", h, 396, 0)
struct.pack_into(">I", h, 400, 3); struct.pack_into(">I", h, 420, 1)
data = bytes([0, 0, 0xAA, 1, 0, 0xF0])   # rep0 + lit AA ; rep1 + lit F0
open("f1.pwg", "wb").write(b"RaS2" + bytes(h) + data)
open("f1.pbm", "wb").write(b"P4\n8 3\n" + bytes([0xAA, 0xF0, 0xF0]))
# --- PWG: 16x1, row = AA 00, white tail ends with 0x80 ---
h = bytearray(H)
h[0:9] = b"PwgRaster"
struct.pack_into(">II", h, 276, 600, 600)
struct.pack_into(">II", h, 372, 16, 1)
struct.pack_into(">I", h, 384, 1); struct.pack_into(">I", h, 388, 1)
struct.pack_into(">I", h, 392, 2); struct.pack_into(">I", h, 396, 0)
struct.pack_into(">I", h, 400, 3); struct.pack_into(">I", h, 420, 1)
data = bytes([0, 0, 0xAA, 0x80])
open("f2.pwg", "wb").write(b"RaS2" + bytes(h) + data)
open("f2.pbm", "wb").write(b"P4\n16 1\n" + bytes([0xAA, 0x00]))
# --- URF: 4x2, 8bpp gray, row [00 10 ff ff] repeated once (repeat=1) ---
ph = bytearray(32)
ph[0] = 8; ph[1] = 0; ph[2] = 1; ph[3] = 2
struct.pack_into(">III", ph, 12, 4, 2, 600)
body = bytes([1, 0x01, 0x00, 0x00, 0x10, 0x80])
open("f3.urf", "wb").write(b"UNIRAST\x00" + struct.pack(">I", 1) + bytes(ph) + body)
B = [[0,32,8,40,2,34,10,42],[48,16,56,24,50,18,58,26],[12,44,4,36,14,46,6,38],
     [60,28,52,20,62,30,54,22],[3,35,11,43,1,33,9,41],[51,19,59,27,49,17,57,25],
     [15,47,7,39,13,45,5,37],[63,31,55,23,61,29,53,21]]
row = [0x00, 0x00, 0x10, 0xff]   # c=1 repeats 0x00 twice, then 0x10, then 0x80 tail
exp = b"P4\n4 2\n"
for y in range(2):
    bits = 0
    for x, g in enumerate(row):
        if g < B[y & 7][x & 7] * 4 + 2:
            bits |= 0x80 >> x
    exp += bytes([bits])
open("f3.pbm", "wb").write(exp)
PY
if [ -f f1.pwg ]; then
	decode pwg f1.pwg f1.pbm 600
	decode pwg f2.pwg f2.pbm 600
	decode urf f3.urf f3.pbm 600
fi

echo "== scaling: 300 dpi input -> 600 dpi encoder (Android URF / PWG) =="
python3 - <<'PY' || bad "scaling fixture generation"
import struct
H = 1796
# PWG black_1, 4x2 at 300 dpi: rows 0xA0 (1010...) and 0x50 (0101...)
# scaled x2 -> 8x4: 0xCC, 0xCC, 0x33, 0x33
h = bytearray(H)
h[0:9] = b"PwgRaster"
struct.pack_into(">II", h, 276, 300, 300)
struct.pack_into(">II", h, 372, 4, 2)
struct.pack_into(">I", h, 384, 1); struct.pack_into(">I", h, 388, 1)
struct.pack_into(">I", h, 392, 1); struct.pack_into(">I", h, 396, 0)
struct.pack_into(">I", h, 400, 3); struct.pack_into(">I", h, 420, 1)
data = bytes([0, 0, 0xA0, 0, 0, 0x50])
open("s1.pwg", "wb").write(b"RaS2" + bytes(h) + data)
open("s1.pbm", "wb").write(b"P4\n8 4\n" + bytes([0xCC, 0xCC, 0x33, 0x33]))

# URF 8bpp gray, 2x2 at 300 dpi: pixel row [0, 255], repeated twice.
# scaled x2 -> 4x4, each output row = black black white white -> 0xC0
ph = bytearray(32)
ph[0] = 8; ph[1] = 0; ph[2] = 1; ph[3] = 2
struct.pack_into(">III", ph, 12, 2, 2, 300)
body = bytes([1, 255, 0x00, 0xff])
open("s2.urf", "wb").write(b"UNIRAST\x00" + struct.pack(">I", 1) + bytes(ph) + body)
open("s2.pbm", "wb").write(b"P4\n4 4\n" + bytes([0xC0] * 4))

# URF 24bpp sRGB, 2x2 at 300 dpi: black then white pixel, repeated twice.
ph = bytearray(32)
ph[0] = 24; ph[1] = 1; ph[2] = 1; ph[3] = 2
struct.pack_into(">III", ph, 12, 2, 2, 300)
body = bytes([1, 255, 0, 0, 0, 255, 255, 255])
open("s3.urf", "wb").write(b"UNIRAST\x00" + struct.pack(">I", 1) + bytes(ph) + body)
open("s3.pbm", "wb").write(b"P4\n4 4\n" + bytes([0xC0] * 4))

# 400 dpi does not divide 600 -> must still be refused (header is enough)
ph = bytearray(32)
ph[0] = 8; ph[1] = 0; ph[2] = 1; ph[3] = 2
struct.pack_into(">III", ph, 12, 2, 2, 400)
open("s4.urf", "wb").write(b"UNIRAST\x00" + struct.pack(">I", 1) + bytes(ph))
h = bytearray(H)
h[0:9] = b"PwgRaster"
struct.pack_into(">II", h, 276, 400, 400)
struct.pack_into(">II", h, 372, 4, 2)
struct.pack_into(">I", h, 384, 1); struct.pack_into(">I", h, 388, 1)
struct.pack_into(">I", h, 392, 1); struct.pack_into(">I", h, 396, 0)
struct.pack_into(">I", h, 400, 3); struct.pack_into(">I", h, 420, 1)
open("s5.pwg", "wb").write(b"RaS2" + bytes(h) + bytes([0, 0, 0]))
PY
if [ -f s1.pwg ]; then
	decode pwg s1.pwg s1.pbm 600
	decode urf s2.urf s2.pbm 600
	decode urf s3.urf s3.pbm 600
	must_refuse urf s4.urf 600 "400 dpi does not divide 600"
	must_refuse pwg s5.pwg 600 "400 dpi does not divide 600"
fi

echo "== summary: pass=$pass fail=$fail =="
[ $fail -eq 0 ]
