#!/bin/sh
# pdl_test.sh - verify every printer type: the standard languages (PCL5,
# PCL5e, PCL5c, PCL6, PostScript) and the whole host-based foo2zjs family
# (XQX, ZjStream z0/z1/z2/z3, HP colour ZjStream, QPDL, SLX, LAVA, HBPL2,
# Hiperc, OAK z0/z1).
#
# Runs entirely against a FILE sink (-D /tmp/out.*): no printer is involved,
# no paper is consumed, so this works on the x86 test VM that has no USB
# printer attached. Every step is wrapped in a timeout so a wedged pipeline
# cannot hang the test.
#
# What is actually asserted here:
#   - the pipeline runs to completion for every type (job ok, no leftover);
#   - the first bytes on the wire match the protocol family (UEL/PJL for the
#     host-based ones, ESC E for PCL, %!PS for PostScript, P4 for a bare
#     raster);
#   - colour types really switch Ghostscript to bitcmyk (4x the bytes);
#   - raw/render=0 behaviour is unchanged.
# Print quality still needs a real printer - see the checklist in
# 打印机类型支持-实现与验证.md.
#
# Usage (on the device):
#   sh /tmp/pdl_test.sh
#   GS=/tmp/gs-new PSBIN=/tmp/martis-print-new-x86 sh /tmp/pdl_test.sh
set -u

GS=${GS:-/usr/bin/gs}
PSBIN=${PSBIN:-/usr/bin/martis-print}
DOCPS=${DOCPS:-/tmp/testdoc.ps}
DOCPDF=${DOCPDF:-/tmp/testdoc.pdf}
PORT=${PORT:-9171}
ENCDIR=${ENCDIR:-/usr/bin}
OUTDIR=/tmp/pdlout

mkdir -p "$OUTDIR"
rm -f "$OUTDIR"/*

hex16() { hexdump -C -n 16 "$1" 2>/dev/null | head -1 | sed 's/^[0-9a-f]*//'; }
sz()    { wc -c <"$1" 2>/dev/null | tr -d ' '; }

echo "=========================================================================="
echo "0. 环境"
echo "=========================================================================="
echo "gs         : $GS"
echo "martis-print: $PSBIN"
echo "编码器目录  : $ENCDIR"
[ -x "$GS" ] || { echo "缺少 $GS"; exit 1; }
[ -x "$PSBIN" ] || { echo "缺少 $PSBIN"; exit 1; }
[ -f "$DOCPS" ] || { echo "缺少 $DOCPS"; exit 1; }
[ -f "$DOCPDF" ] || { echo "缺少 $DOCPDF"; exit 1; }
"$GS" --version 2>/dev/null | sed 's/^/gs version : /'
echo "--- 编码器："
for e in foo2xqx foo2zjs foo2hp foo2qpdl foo2slx foo2lava foo2hbpl2 \
         foo2hiperc foo2oak rastertoqpdl pbm2raster; do
	if [ -x "$ENCDIR/$e" ]; then
		printf '  %-12s %8s bytes\n' "$e" "$(sz "$ENCDIR/$e")"
	else
		printf '  %-12s (缺失)\n' "$e"
	fi
done
echo "--- gs 输出设备："
"$GS" -h 2>/dev/null | sed -n '/Available devices/,/Search path/p' |
	tr -s ' \n' '\n\n' | grep -x -E "pbmraw|bitcmyk|ljet3|ljet4|cljet5pr|pxlmono|pxlcolor|ps2write|pdfwrite" |
	sort | tr '\n' ' '
echo

echo
echo "=========================================================================="
echo "1. gs 层：每种输出设备单独渲染（不经 martis-print）"
echo "=========================================================================="
gs_case() { # gs_case <device> <doc> <label>
	dev=$1; doc=$2; label=$3
	out=$OUTDIR/gs.$dev.$(basename "$doc")
	timeout 120 "$GS" -q -dBATCH -dNOPAUSE -sDEVICE=$dev \
		-sPAPERSIZE=a4 -dFIXEDMEDIA -sOutputFile="$out" - <"$doc" 2>"$OUTDIR/gs.$dev.err"
	rc=$?
	printf '%-10s %-10s rc=%d %9s bytes  %s\n' "$dev" "$label" "$rc" "$(sz "$out")" "$(hex16 "$out")"
	[ -s "$OUTDIR/gs.$dev.err" ] && head -3 "$OUTDIR/gs.$dev.err" | sed 's/^/           ! /'
}
gs_case ljet3    "$DOCPS"  pcl5
gs_case ljet4    "$DOCPS"  pcl5e
gs_case cljet5pr "$DOCPS"  pcl5c
gs_case pxlmono  "$DOCPS"  pcl6
gs_case pxlcolor "$DOCPS"  pcl6c
gs_case ps2write "$DOCPDF" ps
gs_case pbmraw   "$DOCPS"  raster-1bit
gs_case bitcmyk  "$DOCPS"  raster-cmyk

echo
echo "  说明：ljet*/cljet5pr 以 1b45 (ESC E) 开头 = PCL 复位；"
echo "        pxlmono/pxlcolor 以 \"( HP-PCL XL\" 开头；ps2write 以 \"%!PS-Adobe\" 开头；"
echo "        pbmraw 以 \"P4\" 开头；bitcmyk 无头（裸 CMYK 平面，靠 -g 给几何）。"

# ---------------------------------------------------------------------------
# 2. martis-print 层：逐类型跑完整链路
# ---------------------------------------------------------------------------
wait_job() { # wait_job <status-file> <max-seconds>
	i=0
	while [ $i -lt "$2" ]; do
		if grep -q '"active": false' "$1" 2>/dev/null &&
		   ! grep -q '"total": 0' "$1" 2>/dev/null; then
			return 0
		fi
		if grep -q '"failed": 1' "$1" 2>/dev/null; then
			return 0
		fi
		sleep 1
		i=$((i + 1))
	done
	return 1
}

run_case() { # run_case <type> <doc> [extra-opts]
	pdl=$1; doc=$2; extra=${3:-}
	docname=$(basename "$doc")
	out=$OUTDIR/pipe.$pdl.$docname
	st=$OUTDIR/status.$pdl.$docname.json
	: >"$out"
	rm -f "$st"
	# shellcheck disable=SC2086
	timeout 180 "$PSBIN" -o "$st" -i 1 -p $PORT -D "$out" -m auto -y "$pdl" \
		-R 1 -r 600x600 -P A4 -G "$GS" -B 0 -T 1 -I 0 $extra \
		>/dev/null 2>&1 &
	dpid=$!
	sleep 2
	timeout 120 sh -c "cat '$doc' | nc 127.0.0.1 $PORT" >/dev/null 2>&1
	wait_job "$st" 120
	sleep 1
	kill $dpid 2>/dev/null
	wait $dpid 2>/dev/null
	typ=$(grep -o '"printer_type": "[^"]*"' "$st" 2>/dev/null | cut -d'"' -f4)
	col=$(grep -o '"printer_color": [0-9]*' "$st" 2>/dev/null | cut -d' ' -f2)
	res=$(grep -o '"resolution": "[^"]*"' "$st" 2>/dev/null | cut -d'"' -f4)
	tot=$(grep -o '"total": [0-9]*' "$st" 2>/dev/null | cut -d' ' -f2)
	fail=$(grep -o '"failed": [0-9]*' "$st" 2>/dev/null | cut -d' ' -f2)
	err=$(grep -o '"last_error": "[^"]*"' "$st" 2>/dev/null | cut -d'"' -f4)
	printf '%-8s %-6s %9s bytes  %s\n' "$pdl" "$docname" "$(sz "$out")" "$(hex16 "$out")"
	printf '         type=%s color=%s res=%s ok=%s failed=%s %s\n' \
		"${typ:-?}" "${col:-?}" "${res:-?}" "${tot:-?}" "${fail:-?}" "${err:+err=$err}"
}

HB_TYPES="xqx zjs zjs-z1 zjs-z2 zjs-z3 hp qpdl qpdl-z1 qpdl-z2 qpdl-z3 \
slx lava lava-z1 lava-z2 hbpl2 hiperc oak oak-z1"
STD_TYPES="pcl5 pcl5e pcl5c pcl6 pcl6c ps"

echo
echo "=========================================================================="
echo "2a. 主机型（栅格 + foo2xxx 编码），单色"
echo "=========================================================================="
for t in $HB_TYPES; do
	run_case "$t" "$DOCPDF" "-c 0"
done

echo
echo "=========================================================================="
echo "2b. 主机型，彩色（-c 1 → gs bitcmyk + 编码器 -c -g）"
echo "=========================================================================="
echo "  期望：ok=1，且字节数约为 2a 同类型的 2~5 倍（4 个位平面）。"
echo "  失败/只有几百字节 = 编码器没收到 -c，或 gs 里没有 bitcmyk 设备。"
for t in $HB_TYPES; do
	run_case "$t" "$DOCPDF" "-c 1"
done

echo
echo "=========================================================================="
echo "2c. 标准语言（Ghostscript 直接输出）"
echo "=========================================================================="
run_case pcl5  "$DOCPS"
run_case pcl5e "$DOCPS"
run_case pcl5c "$DOCPDF"
run_case pcl6  "$DOCPDF"
run_case pcl6c "$DOCPS"
run_case ps    "$DOCPDF"
run_case ps    "$DOCPS"          # PS 打印机 + PS 输入 = 原样直通


echo "2d. SPL（三星单色激光，SpliX）"
echo "=========================================================================="
echo "  链路：gs -sDEVICE=pbmraw → pbm2raster（包成 CUPS raster）→ rastertoqpdl"
echo "  机型方言全在 PPD 里：分带、QPDL 版本、文档头、PJL 包装、压缩算法号。"
echo "  期望：ok=1、failed=0，输出以 1b 25 2d 31 32 33 34 35 58 (\\033%-12345X)"
echo "  + \"@PJL\" 开头。四个 PPD 的方言参数相同（QPDL v1 / 分带 128 / 头 <0><2><1> /"
echo "  算法 0x0D），所以同一份输入下四个产物大小只差 PJL 里那几字节机型名 ——"
echo "  差异变大就说明某个 PPD 被读错了。"
SPL_PPD_DIR=${SPL_PPD_DIR:-/usr/share/martis-print/spl}
for ppd in scx4521f scx4216f scx4200 scx4500; do
	if [ -f "$SPL_PPD_DIR/$ppd.ppd" ]; then
		run_case spl "$DOCPDF" "-c 0 -Y $ppd.ppd"
	else
		echo "  $ppd.ppd 未安装，跳过"
	fi
done
# PS 输入走同一条链（gs 之后完全一样），验证嗅探没有把 spl 当直通。
run_case spl "$DOCPS" "-c 0 -Y scx4521f.ppd"
# PPD 缺失时必须给出可读原因，而不是几百字节的空作业。
run_case spl "$DOCPDF" "-c 0 -Y /nonexistent/nope.ppd"

echo
echo "=========================================================================="
echo
echo "=========================================================================="
echo "3. 直通与拒绝（render=0 / mode=raw）"
echo "=========================================================================="
# 3a. mode=raw 必须逐字节搬过去
: >"$OUTDIR/raw.out"
timeout 120 "$PSBIN" -o "$OUTDIR/raw.json" -i 1 -p $PORT -D "$OUTDIR/raw.out" \
	-m raw -y pcl5e -R 1 -r 600x600 -P A4 -G "$GS" -B 0 -T 1 -I 0 \
	>/dev/null 2>&1 &
rp=$!; sleep 2
timeout 60 sh -c "cat '$DOCPS' | nc 127.0.0.1 $PORT" >/dev/null 2>&1
sleep 3; kill $rp 2>/dev/null; wait $rp 2>/dev/null
if cmp -s "$DOCPS" "$OUTDIR/raw.out"; then
	echo "mode=raw        : 输出与输入逐字节一致（$(sz "$OUTDIR/raw.out") bytes）"
else
	echo "mode=raw        : 不一致！in=$(sz "$DOCPS") out=$(sz "$OUTDIR/raw.out")"
fi

# 3b. render=0 + ps 打印机 + PS 输入 -> 允许直通
: >"$OUTDIR/norenderps.out"
timeout 120 "$PSBIN" -o "$OUTDIR/norenderps.json" -i 1 -p $PORT \
	-D "$OUTDIR/norenderps.out" -m auto -y ps -R 0 -r 600x600 -P A4 \
	-G "$GS" -B 0 -T 1 -I 0 >/dev/null 2>&1 &
np=$!; sleep 2
timeout 60 sh -c "cat '$DOCPS' | nc 127.0.0.1 $PORT" >/dev/null 2>&1
sleep 3; kill $np 2>/dev/null; wait $np 2>/dev/null
if cmp -s "$DOCPS" "$OUTDIR/norenderps.out"; then
	echo "render=0 + ps   : PS 任务按直通处理（与输入一致）"
else
	echo "render=0 + ps   : 未直通！in=$(sz "$DOCPS") out=$(sz "$OUTDIR/norenderps.out")"
	grep -o '"last_error": "[^"]*"' "$OUTDIR/norenderps.json"
fi

# 3c. render=0 + 主机型 + PDF -> 必须被拒绝并给出原因
: >"$OUTDIR/norenderpcl.out"
timeout 120 "$PSBIN" -o "$OUTDIR/norenderpcl.json" -i 1 -p $PORT \
	-D "$OUTDIR/norenderpcl.out" -m auto -y qpdl -R 0 -r 600x600 -P A4 \
	-G "$GS" -B 0 -T 1 -I 0 >/dev/null 2>&1 &
np=$!; sleep 2
timeout 60 sh -c "cat '$DOCPDF' | nc 127.0.0.1 $PORT" >/dev/null 2>&1
sleep 3; kill $np 2>/dev/null; wait $np 2>/dev/null
echo "render=0+qpdl+PDF: out=$(sz "$OUTDIR/norenderpcl.out") bytes  $(grep -o '"last_error": "[^"]*"' "$OUTDIR/norenderpcl.json")"

# 3d. 编码器缺失时必须给出可读的原因，而不是一句 exit code
if [ -x "$ENCDIR/foo2zjs" ]; then
	: >"$OUTDIR/noenc.out"
	timeout 120 "$PSBIN" -o "$OUTDIR/noenc.json" -i 1 -p $PORT \
		-D "$OUTDIR/noenc.out" -m auto -y zjs -R 1 -r 600x600 -P A4 \
		-x /nonexistent/foo2zjs -G "$GS" -B 0 -T 1 -I 0 >/dev/null 2>&1 &
	np=$!; sleep 2
	timeout 60 sh -c "cat '$DOCPDF' | nc 127.0.0.1 $PORT" >/dev/null 2>&1
	sleep 3; kill $np 2>/dev/null; wait $np 2>/dev/null
	echo "缺编码器        : $(grep -o '"last_error": "[^"]*"' "$OUTDIR/noenc.json")"
fi

echo
echo "=========================================================================="
echo "4. 残留检查"
echo "=========================================================================="
ps w 2>/dev/null | grep -E "martis-print|^ *[0-9]+ .* gs -q|foo2" | grep -v grep |
	sed 's/^/  残留进程: /'
echo "  残留进程数: $(ps w 2>/dev/null | grep -cE 'martis-print|foo2[qx]')"
echo "  /tmp 残留页文件: $(ls /tmp/pjpage-* 2>/dev/null | wc -l)"
echo "  完成。产物在 $OUTDIR"
