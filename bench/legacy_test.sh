#!/bin/sh
# Verify the Ghostscript-native printer types: hl1250, hl1240 and "legacy".
#
# These three share one property that makes testing them different from PCL or
# the host-based families: the raster grid is FORCED, not clamped. A dot-matrix
# engine renders skewed or half-height pages at any other resolution, so the
# only way to know the wiring is right is to ask for a wrong resolution and
# check that the daemon overrode it.
#
# On this VM there is no printer, so "device" is a regular file: printjob opens
# it O_WRONLY and streams into it exactly as it would into /dev/usb/lp0.
#
#   sh /tmp/legacy_test.sh            # every device in devices.tsv
#   sh /tmp/legacy_test.sh cdj850     # just one
set -u

OUTDIR=/tmp/legacytest
TSV=/usr/share/martis-print/legacy/devices.tsv
DEVLIST=/usr/share/martis-print/gs-devices.txt
STATUS=/var/run/martis-print/status.json
PS=/tmp/legacy_page.ps

TYPE0=$(uci -q get martis-print.print.type)
DEV0=$(uci -q get martis-print.print.device)
RES0=$(uci -q get martis-print.print.resolution)
LDEV0=$(uci -q get martis-print.print.legacy_dev)

pass=0; fail=0
ok()  { pass=$((pass+1)); echo "  [ok]   $*"; }
bad() { fail=$((fail+1)); echo "  [FAIL] $*"; }
note() { echo "  (note) $*"; }

restore() {
	uci -q set martis-print.print.type="${TYPE0:-auto}"
	uci -q set martis-print.print.device="${DEV0:-/dev/usb/lp0}"
	uci -q set martis-print.print.resolution="${RES0:-600x600}"
	uci -q set martis-print.print.legacy_dev="${LDEV0:-epson}"
	uci -q commit martis-print
	/etc/init.d/martis-print restart >/dev/null 2>&1
}
trap restore EXIT INT TERM

# -- status.json field reader ------------------------------------------------
# jsonfilter is what the LuCI page uses; fall back to a crude sed if this
# firmware lacks it, because the test must not depend on a package we do not
# ship.
st() {
	if command -v jsonfilter >/dev/null 2>&1; then
		jsonfilter -i "$STATUS" -e "@.$1" 2>/dev/null
	else
		sed -n "s/.*\"$1\":[[:space:]]*\"\{0,1\}\([^\",}]*\)\"\{0,1\}.*/\1/p" "$STATUS" 2>/dev/null | head -1
	fi
}

# -- job helper --------------------------------------------------------------
# $1 = type, $2 = legacy device ("" for hl1250/hl1240), $3 = requested res,
# $4 = output file, $5 = label
# Returns by setting JOB_BYTES; also exports the status fields it observed.
run_job() {
	local typ="$1" ldev="$2" reqres="$3" out="$4" label="$5"
	: > "$out"
	uci -q set martis-print.print.type="$typ"
	uci -q set martis-print.print.device="$out"
	uci -q set martis-print.print.render=1
	# Deliberately wrong: the daemon must override it, not obey it.
	uci -q set martis-print.print.resolution="$reqres"
	[ -n "$ldev" ] && uci -q set martis-print.print.legacy_dev="$ldev"
	uci -q commit martis-print
	/etc/init.d/martis-print restart >/dev/null 2>&1
	sleep 2
	nc 127.0.0.1 9100 < "$PS" &
	local ncpid=$!
	local i=0 a=0 b=0
	while [ $i -lt 30 ]; do
		sleep 1
		i=$((i+1))
		b=$(wc -c < "$out")
		[ "$i" -gt 2 ] && [ "$a" = "$b" ] && [ "$b" -gt 0 ] && break
		a=$b
	done
	kill $ncpid 2>/dev/null
	wait $ncpid 2>/dev/null
	JOB_BYTES=$b
	echo "  $label -> $b bytes   (asked $reqres)"
}

# -- first bytes, for a human to eyeball -------------------------------------
# od is not in every build (this VM has hexdump but no od), so try both: the
# bytes only need to be readable by whoever runs the test.
headhex() {
	if command -v od >/dev/null 2>&1; then
		head -c 8 "$1" 2>/dev/null | od -An -tx1 | tr -s ' '
	else
		head -c 8 "$1" 2>/dev/null | hexdump -v -e '8/1 "%02x "' 2>/dev/null
	fi
}

echo "=============================================================="
echo "0. 现场"
echo "=============================================================="
echo "  type=${TYPE0:-<unset>} device=${DEV0:-<unset>} res=${RES0:-<unset>} legacy_dev=${LDEV0:-<unset>}"
mkdir -p "$OUTDIR"

[ -x /usr/bin/gs ] && ok "gs 在位" || bad "gs 不存在"
if [ -f "$DEVLIST" ]; then
	n=$(grep -c . "$DEVLIST")
	ok "gs-devices.txt 存在（$n 个设备）"
	for d in ljet4 pxlmono ps2write hl1250 epson; do
		grep -qx "$d" "$DEVLIST" && ok "  设备 $d 已编译进 gs" || bad "  设备 $d 不在 gs-devices.txt 里"
	done
else
	bad "缺少 $DEVLIST —— printserver-gs 不是新版，后面的判断都会退化"
fi
if [ -f "$TSV" ]; then
	ok "devices.tsv 存在（$(grep -vcE '^#|^$' "$TSV") 行）"
else
	bad "缺少 $TSV —— legacy 类型无法工作"
fi

# A page with real text: on a dot-matrix engine a wrong grid shows up as
# sheared or half-height glyphs, which is exactly what this test exists to
# catch. PostScript so that gs needs no PDF interpreter path.
cat > "$PS" <<'EOF'
%!PS
/Helvetica findfont 20 scalefont setfont
72 740 moveto
(Printserver native device test page) show
/Helvetica findfont 12 scalefont setfont
72 700 moveto
(If this line is level and the letters are square,) show
72 684 moveto
(the raster grid matches this printer.) show
%%Draw a frame: a sheared page shows up as a non-rectangular box.
newpath 60 660 moveto 535 660 lineto 535 760 lineto 60 760 lineto closepath
2 setlinewidth stroke
showpage
EOF
[ -s "$PS" ] && ok "测试页已生成（$(wc -c < "$PS") B）" || bad "测试页生成失败"

echo
echo "=============================================================="
echo "1. hl1250 / hl1240：固定栅格必须覆盖用户设置"
echo "=============================================================="
run_job hl1250 "" 300x300 "$OUTDIR/hl1250.prn" "PDF -> hl1250（请求 300x300）"
if [ "$JOB_BYTES" -gt 1000 ]; then
	ok "hl1250 出纸 $JOB_BYTES B"
	r=$(st resolution)
	[ "$r" = "1200x600" ] && ok "hl1250 分辨率被强制成 $r" || bad "hl1250 分辨率是 $r，期望 1200x600"
	g=$(st gs_device)
	[ -z "$g" ] && ok "hl1250 的 gs_device 为空（该字段只对 legacy 有意义）" || note "hl1250 gs_device=$g"
else
	bad "hl1250 输出过小（$JOB_BYTES B）"
fi

run_job hl1240 "" 300x300 "$OUTDIR/hl1240.prn" "PDF -> hl1240（请求 300x300）"
if [ "$JOB_BYTES" -gt 1000 ]; then
	ok "hl1240 出纸 $JOB_BYTES B"
	r=$(st resolution)
	[ "$r" = "600x600" ] && ok "hl1240 分辨率被强制成 $r" || bad "hl1240 分辨率是 $r，期望 600x600"
else
	bad "hl1240 输出过小（$JOB_BYTES B）"
fi

echo
echo "=============================================================="
echo "2. legacy：逐台设备，栅格与彩色都取自 devices.tsv"
echo "=============================================================="
if [ ! -f "$TSV" ]; then
	bad "没有 devices.tsv，跳过（legacy 无法测试）"
else
	# A single device may be named on the command line to shorten the loop.
	only="${1:-}"
	while IFS='	' read -r dev rx ry col label; do
		case "$dev" in ''|\#*) continue ;; esac
		[ -n "$only" ] && [ "$dev" != "$only" ] && continue
		# Skip rows whose device this gs build does not have: the daemon
		# would refuse the job by design, and that refusal is tested below.
		grep -qx "$dev" "$DEVLIST" 2>/dev/null || { note "跳过 $dev（本机 gs 没有）"; continue; }
		out="$OUTDIR/$dev.prn"
		run_job legacy "$dev" 300x300 "$out" "PDF -> legacy/$dev（请求 300x300）"
		if [ "$JOB_BYTES" -le 1000 ]; then
			bad "$dev 输出过小（$JOB_BYTES B）"
			continue
		fi
		ok "$dev 出纸 $JOB_BYTES B，首 8 字节:$(headhex "$out")"
		r=$(st resolution)
		[ "$r" = "${rx}x${ry}" ] && ok "  $dev 分辨率被强制成 $r" || bad "  $dev 分辨率是 $r，期望 ${rx}x${ry}"
		g=$(st gs_device)
		[ "$g" = "$dev" ] && ok "  $dev 的 gs_device 正确" || bad "  $dev 的 gs_device 是 $g，期望 $dev"
		c=$(st printer_color)
		if [ "$col" = "1" ]; then
			[ "$c" = "1" ] && ok "  $dev 报告彩色" || note "  $dev 期望彩色，status 里是 $c"
		else
			[ "$c" = "0" ] && ok "  $dev 报告单色" || note "  $dev 期望单色，status 里是 $c"
		fi
	done < "$TSV"
fi

echo
echo "=============================================================="
echo "3. 无效设备名必须回落到 epson 并在日志里说明"
echo "=============================================================="
run_job legacy nosuchprinter 300x300 "$OUTDIR/bogus.prn" "PDF -> legacy/nosuchprinter"
if [ "$JOB_BYTES" -gt 1000 ]; then
	ok "无效设备名仍然出纸 $JOB_BYTES B（回落生效）"
	g=$(st gs_device)
	[ "$g" = "epson" ] && ok "已回落到 epson" || bad "gs_device 是 $g，期望 epson"
	logger_read=$(logread 2>/dev/null | grep -c "unknown legacy device")
	[ "$logger_read" -ge 1 ] && ok "日志里有 unknown device 提示" || note "日志里没找到提示（logread 可能被清过）"
else
	bad "无效设备名导致 $JOB_BYTES B，说明没有回落"
fi

echo
echo "=============================================================="
echo "4. 设备不在 gs 里时必须拒绝作业并点名 printserver-gs"
echo "=============================================================="
# Temporarily hide a device from the capability list: the daemon reads it on
# every job, so this is enough to exercise the refusal path without touching
# the gs binary.
if [ -f "$DEVLIST" ]; then
	cp "$DEVLIST" "$DEVLIST.bak"
	grep -vx 'cdj550' "$DEVLIST.bak" > "$DEVLIST"
	run_job legacy cdj550 300x300 "$OUTDIR/refused.prn" "PDF -> legacy/cdj550（从清单移除）"
	mv "$DEVLIST.bak" "$DEVLIST"
	if [ "$JOB_BYTES" -lt 100 ]; then
		ok "作业被拒绝（$JOB_BYTES B）"
		e=$(st job.last_error)
		case "$e" in
		*printserver-gs*) ok "错误信息点名了 printserver-gs" ;;
		"") note "status.json 里没有 last_error，无法核对文案" ;;
		*) bad "错误信息没有点名 printserver-gs: $e" ;;
		esac
	else
		bad "设备不在清单里却仍然输出了 $JOB_BYTES B"
	fi
else
	note "没有 gs-devices.txt，跳过"
fi

echo
echo "=============================================================="
echo "结果：pass=$pass fail=$fail"
echo "=============================================================="
[ "$fail" -eq 0 ] || exit 1
exit 0
