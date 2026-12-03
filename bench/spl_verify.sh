#!/bin/sh
# spl_verify.sh -- prove that printserver-spl's CUPS replacement layer behaves
# exactly like the real libcups.
#
# SpliX is linked against src/compat instead of libcups (13 entry points out of
# a 700 KB library).  That is only defensible if the substitution is invisible,
# so this script builds SpliX TWICE from the same sources -- once against the
# real libcups, once against our compat layer -- and demands identical results
# at three levels:
#
#   1. PPD parsing: every PPD in the SpliX tree is dumped field by field
#      (BandSize / QPDLVersion / DocHeaderValues / BeginPJL / EndPJL /
#      ModelName / Manufacturer / ColorDevice / default page size + margins).
#      The two dumps must be byte-identical.
#   2. Raster reading + band encoding: the same CUPS raster is fed to both
#      binaries; the QPDL streams they produce must be byte-identical.
#   3. Nothing else: if 1 and 2 hold, there is no code path left in which
#      SpliX can notice the difference.
#
# Test-only harness: not installed by any package.
#
# Requirements (build host, NOT the router):
#   gcc/g++, libcups2-dev, the SpliX upstream checkout, and (for the raster
#   input) ghostscript.  See printserver-spl/src/ORIGIN.md for the commit.
#
# Usage:
#   sh bench/spl_verify.sh
#   SPLIX=/tmp/splix SRC=printserver-spl/src sh bench/spl_verify.sh
set -u

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
SPLIX=${SPLIX:-/tmp/splix}                    # upstream checkout
SRC=${SRC:-$ROOT/printserver-spl/src}         # our vendored copy (+ compat)
WORK=${WORK:-/tmp/splverify}
JOBS=${JOBS:-2}

fail=0
say() { printf '%s\n' "$*"; }
bad() { printf 'FAIL: %s\n' "$*"; fail=$((fail + 1)); }

[ -d "$SRC/compat" ]  || { echo "缺少 $SRC/compat"; exit 1; }
[ -d "$SRC/libjbig" ] || { echo "缺少 $SRC/libjbig"; exit 1; }
[ -d "$SPLIX/ppd" ]   || { echo "缺少上游 PPD 目录 $SPLIX/ppd（git clone OpenPrinting/splix）"; exit 1; }
command -v g++ >/dev/null || { echo "缺少 g++"; exit 1; }

rm -rf "$WORK"
mkdir -p "$WORK"
cd "$WORK" || exit 1

# The vendored tree in the repo is upstream as-is: the 0x0E fix is applied at
# build time by files/patches (see printserver-spl/Makefile Build/Prepare).
# Replicate that here, otherwise this script measures the *upstream* bug and
# not the binary we actually ship.  It doubles as a "does the patch still
# apply" test.
PATCHDIR=${PATCHDIR:-$ROOT/printserver-spl/files/patches}
SRC0=$SRC
SRC=$WORK/src
mkdir -p "$SRC"
(cd "$SRC0" && tar cf - .) | (cd "$SRC" && tar xf -) || { echo "复制源码失败"; exit 1; }
patched=0
for p in "$PATCHDIR"/*.patch; do
	[ -f "$p" ] || continue
	(cd "$SRC" && patch -p1 --batch --forward -s <"$p") ||
		{ echo "补丁应用失败: $p"; exit 1; }
	patched=$((patched + 1))
done

say "=========================================================================="
say "0. 环境"
say "=========================================================================="
printf '上游 SpliX : %s (%s 个 PPD)\n' "$SPLIX" "$(ls "$SPLIX"/ppd/*.ppd | wc -l | tr -d ' ')"
printf '源码       : %s（已应用 %s 个构建期补丁，副本在 %s）\n' "$SRC0" "$patched" "$SRC"
printf '工作目录   : %s\n' "$WORK"

# ---------------------------------------------------------------------------
# 1. 两套构建
# ---------------------------------------------------------------------------
say
say "=========================================================================="
say "1. 构建（真 libcups / 替身层，同一份源码）"
say "=========================================================================="

# ABI self-check: make sure <cups/ppd.h> resolves to OUR header (which defines
# PPD_MAX_NAME) and not to the system one.  Without this the build links but
# SpliX reads the wrong struct layout -- see the note in the build step below.
printf '#include <cups/ppd.h>\n#ifndef PPD_MAX_NAME\n#error "system CUPS headers: pass -I printserver-spl/src/compat"\n#endif\n' >abi_check.c
g++ -I"$SRC/compat" -fsyntax-only abi_check.c \
	|| { echo "头文件解析到了真 libcups，替身层验证无意义"; exit 1; }

# pstoqpdl is SpliX's second CUPS filter and is not part of this package.
CPPSRC=$(ls "$SRC"/src/*.cpp | grep -v 'pstoqpdl.cpp$')
COMMON="-O2 -I$SRC/include -I$SRC/tools -I$SRC/libjbig -DDISABLE_THREADS"

# jbig85/jbig_ar are C, and SpliX's headers declare their prototypes extern "C".
# Compiling them with g++ would mangle the names and fail at link time, so they
# get their own gcc pass -- exactly what the package Makefile does.
gcc -O2 -I"$SRC/libjbig" -c -o jbig85.o  "$SRC/libjbig/jbig85.c"  || exit 1
gcc -O2 -I"$SRC/libjbig" -c -o jbig_ar.o "$SRC/libjbig/jbig_ar.c" || exit 1

# shellcheck disable=SC2086
g++ $COMMON -o rastertoqpdl-cups $CPPSRC jbig85.o jbig_ar.o -lcups \
	|| { echo "真 libcups 版编译失败（装了 libcups2-dev 吗？）"; exit 1; }

gcc -O2 -I"$SRC/compat" -c -o cups_compat.o "$SRC/compat/cups_compat.c" || exit 1
# -I"$SRC/compat" is MANDATORY on this line and the check above exists because
# forgetting it is silent and catastrophic: g++ then picks up /usr/include/cups
# (real libcups2-dev headers), splix is compiled against the real ppd_attr_t
# (where "value" is a char*) but linked against our struct (char[256]), and the
# result is a filter that reads PPDs "successfully" and then reports
# "No FileVersion found in the PPD file".  It also looks like an -O2-only bug,
# because the garbage pointer happens to be benign at -O0.
# shellcheck disable=SC2086
g++ $COMMON -I"$SRC/compat" -o rastertoqpdl-compat $CPPSRC jbig85.o jbig_ar.o cups_compat.o \
	|| { echo "替身层版编译失败"; exit 1; }

gcc -O2 -I"$SRC/compat" -o ppdsweep-compat "$HERE/ppdsweep.c" \
	"$SRC/compat/cups_compat.c" || { echo "ppdsweep（替身层）编译失败"; exit 1; }
gcc -O2 -o ppdsweep-cups "$HERE/ppdsweep.c" -lcups \
	|| { echo "ppdsweep（libcups）编译失败"; exit 1; }

printf '  %-22s %8s bytes\n' rastertoqpdl-cups   "$(wc -c <rastertoqpdl-cups | tr -d ' ')"
printf '  %-22s %8s bytes\n' rastertoqpdl-compat "$(wc -c <rastertoqpdl-compat | tr -d ' ')"

# ---------------------------------------------------------------------------
# 2. PPD 层：全部 PPD 逐字段比对
# ---------------------------------------------------------------------------
say
say "=========================================================================="
say "2. PPD 解析：上游全部 PPD 逐字段比对"
say "=========================================================================="
# The file list is expanded inside each invocation: 200+ paths are fine, and
# passing them explicitly keeps the order (and therefore the diff) stable.
set -- "$SPLIX"/ppd/*.ppd
./ppdsweep-cups   "$@" > ppd-cups.txt   2>/dev/null
./ppdsweep-compat "$@" > ppd-compat.txt 2>/dev/null
n=$(wc -l <ppd-compat.txt | tr -d ' ')
openfail=$(grep -c 'OPENFAIL' ppd-compat.txt 2>/dev/null || true)
if cmp -s ppd-cups.txt ppd-compat.txt; then
	say "  结果: $n/$n 逐字段一致（OPENFAIL $openfail 个）"
else
	bad "PPD 解析不一致："
	diff ppd-cups.txt ppd-compat.txt | head -20
fi

# ---------------------------------------------------------------------------
# 3. raster 层：同一份 raster -> 逐字节相同的 QPDL
# ---------------------------------------------------------------------------
say
say "=========================================================================="
say "3. raster 读取 + 分带编码：同一份输入，比对 QPDL 字节流"
say "=========================================================================="

PPD="$SPLIX/ppd/scx4521f.ppd"
[ -f "$PPD" ] || PPD=$(ls "$SPLIX"/ppd/*.ppd | head -1)
say "  使用 PPD: $(basename "$PPD")"

# Input raster, in decreasing order of preference.  A blank page would only
# exercise the header; the point of step 3 is the band encoder, so the default
# fallback is deterministic pseudo-noise (hard for every compression path).
if [ -n "${RASTER:-}" ] && [ -f "$RASTER" ]; then
	cp "$RASTER" page.raster
	say "  输入: 现成 raster $RASTER"
elif command -v gs >/dev/null 2>&1 && [ -f "$ROOT/testdoc.ps" ]; then
	gs -q -dBATCH -dNOPAUSE -sDEVICE=pbmraw -r300 -dFIXEDMEDIA \
		-sPAPERSIZE=a4 -sOutputFile=page.pbm - <"$ROOT/testdoc.ps" 2>/dev/null
	say "  输入: testdoc.ps 经 gs 渲染的 300dpi A4 位图"
else
	python3 - page.pbm <<-'EOF'
	import sys
	w, h = 2480, 3508                 # 300 dpi A4
	bpl = (w + 7) // 8
	with open(sys.argv[1], "wb") as f:
	    f.write(b"P4\n%d %d\n" % (w, h))
	    for y in range(h):
	        f.write(bytes((((x * 7 + y * 13) ^ (x * y >> 5)) * 37) & 0xFF
	                      for x in range(bpl)))
	EOF
	say "  输入: 2480x3508 确定性噪声位图（未找到 gs/testdoc.ps）"
fi

# pbm2raster is only built against the compat layer (it never touches libcups),
# so it can produce the reference raster for both encoders.
if [ ! -f page.raster ]; then
	gcc -O2 -I"$SRC/compat" -o pbm2raster "$SRC/pbm2raster.c" \
		"$SRC/compat/cups_compat.c" || { echo "pbm2raster 编译失败"; exit 1; }
	./pbm2raster -r300 -p "$PPD" <page.pbm >page.raster \
		|| { echo "pbm2raster 失败"; exit 1; }
fi
printf '  raster: %s bytes（=1796 + 像素）\n' "$(wc -c <page.raster | tr -d ' ')"

for bin in cups compat; do
	PPD="$PPD" "./rastertoqpdl-$bin" 1 verify verify 1 "" \
		<page.raster >"out-$bin.qpdl" 2>"log-$bin.txt"
	printf '  %-10s rc=%d %8s bytes  %s\n' "$bin" "$?" \
		"$(wc -c <"out-$bin.qpdl" | tr -d ' ')" \
		"$(hexdump -C -n 8 "out-$bin.qpdl" 2>/dev/null | head -1 | cut -c11-58)"
done

if cmp -s out-cups.qpdl out-compat.qpdl; then
	say "  结果: QPDL 逐字节相同"
else
	bad "QPDL 字节流不同："
	cmp -l out-cups.qpdl out-compat.qpdl | head -5
	sed 's/^/cups:   /' log-cups.txt   >log.cups.1
	sed 's/^/compat: /' log-compat.txt >log.compat.1
	diff log.cups.1 log.compat.1 | head -10
fi

# ---------------------------------------------------------------------------
# 4. 结论
# ---------------------------------------------------------------------------
say
say "=========================================================================="
if [ "$fail" -eq 0 ]; then
	say "通过：替身层与真 libcups 在三层上都不可区分（PPD / raster / QPDL 字节）"
	say "产物留在 $WORK"
else
	say "有 $fail 项不一致，见上文"
fi
say "=========================================================================="
exit $fail
