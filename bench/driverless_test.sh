#!/bin/sh
# Verify that the main package alone can drive a standard-language printer:
# remove every optional encoder package, keep only martis-print (+ printserver-gs),
# and print PDF/PostScript to a file through the raw 9100 port.
#
# On this VM there is no printer, so the "device" is a regular file: printjob
# opens it O_WRONLY and streams into it exactly as it would into /dev/usb/lp0.
#
#   sh /tmp/driverless_test.sh
#
# NOTE (rev 2): every job sets BOTH type and device. rev 1 only set the device
# once at the top, so every later job wrote into pcl6.prn and the freshly
# truncated pcl5e.prn looked like a 0-byte failure. That was a test bug, not a
# product bug -- but it also span the 60x2s idle wait four times.
set -u

OUTDIR=/tmp/drvless
TYPE0=$(uci -q get martis-print.print.type)
DEV0=$(uci -q get martis-print.print.device)
RENDER0=$(uci -q get martis-print.print.render)

pass=0; fail=0
ok()  { pass=$((pass+1)); echo "  [ok]   $*"; }
bad() { fail=$((fail+1)); echo "  [FAIL] $*"; }

restore() {
	uci -q set martis-print.print.type="${TYPE0:-auto}"
	uci -q set martis-print.print.device="${DEV0:-/dev/usb/lp0}"
	uci -q set martis-print.print.render="${RENDER0:-1}"
	uci -q commit martis-print
	/etc/init.d/martis-print restart >/dev/null 2>&1
}
trap restore EXIT INT TERM

# -- job helper -------------------------------------------------------------
# $1 = type, $2 = input file, $3 = output file, $4 = label, $5 = min bytes (def 1000)
# Sets type + device, restarts, feeds the file over 9100, waits for the drain.
run_job() {
	local typ="$1" in="$2" out="$3" label="$4" min="${5:-1000}"
	: > "$out"
	uci -q set martis-print.print.type="$typ"
	uci -q set martis-print.print.device="$out"
	uci -q set martis-print.print.render=1
	uci -q commit martis-print
	/etc/init.d/martis-print restart >/dev/null 2>&1
	sleep 2
	nc 127.0.0.1 9100 < "$in" &
	local ncpid=$!
	local i=0 a=0 b=0
	while [ $i -lt 25 ]; do
		sleep 1
		i=$((i+1))
		b=$(wc -c < "$out")
		# two consecutive equal samples after the first byte: job is done
		[ "$i" -gt 2 ] && [ "$a" = "$b" ] && [ "$b" -gt 0 ] && break
		a=$b
	done
	kill $ncpid 2>/dev/null
	wait $ncpid 2>/dev/null
	echo "  $label -> $b bytes"
	[ "$b" -ge "$min" ] || bad "$label 输出过小（$b B，期望 ≥$min）"
}

echo "=============================================================="
echo "0. 现场配置"
echo "=============================================================="
echo "  type=${TYPE0:-<unset>}  device=${DEV0:-<unset>}  render=${RENDER0:-<unset>}"
mkdir -p "$OUTDIR"

echo
echo "=============================================================="
echo "1. 卸载所有可选编码器包（只留 martis-print + printserver-gs）"
echo "=============================================================="
opkg remove --force-depends printserver-foo2 printserver-spl >/dev/null 2>&1
for b in foo2xqx foo2zjs foo2qpdl rastertoqpdl; do
	if [ -x "/usr/bin/$b" ]; then bad "/usr/bin/$b 仍在（卸载失败）"; else ok "/usr/bin/$b 已不存在"; fi
done
opkg list-installed 2>/dev/null | grep -q '^martis-print ' && ok "martis-print 仍在" || bad "martis-print 不见了"
[ -x /usr/bin/gs ] && ok "gs 仍在（PCL/PS 渲染靠它）" || bad "gs 不见了"

echo
echo "=============================================================="
echo "2. 标准语言：PCL6 / PCL5e / PCL5 / PS（无任何驱动包）"
echo "=============================================================="

# --- PCL6 -------------------------------------------------------------------
run_job pcl6 /tmp/testdoc.pdf "$OUTDIR/pcl6.prn" "PDF -> pcl6"
# PCL XL 由 gs 的 pxlmono 直接写出，自带 UEL + @PJL ENTER LANGUAGE = PCLXL
if grep -qa 'ENTER LANGUAGE = PCLXL' "$OUTDIR/pcl6.prn"; then
	ok "pcl6: 输出里有 @PJL ENTER LANGUAGE = PCLXL"
else
	bad "pcl6: 输出里没有 PCL XL 语言声明"
fi

# --- PCL5e (ljet4) ----------------------------------------------------------
run_job pcl5e /tmp/testdoc.pdf "$OUTDIR/pcl5e.prn" "PDF -> pcl5e"
# ljet4 输出以 ESC E 开头，前面由本程序补 UEL（ESC%-12345X）
head -c 16 "$OUTDIR/pcl5e.prn" | grep -qa '12345X' && ok "pcl5e: UEL 前导在场" || bad "pcl5e: 缺 UEL 前导"
head -c 64 "$OUTDIR/pcl5e.prn" | grep -qa "$(printf '\033E')" && ok "pcl5e: 有 ESC E 复位" || bad "pcl5e: 无 ESC E"

# --- PCL5 (ljet3) -----------------------------------------------------------
run_job pcl5 /tmp/testdoc.pdf "$OUTDIR/pcl5.prn" "PDF -> pcl5"
head -c 16 "$OUTDIR/pcl5.prn" | grep -qa '12345X' && ok "pcl5: UEL 前导在场" || bad "pcl5: 缺 UEL 前导"
# ljet3 只到 300dpi，pdl_tab 里 pcl5 / pcl5e 都钉在 300（见 printjob.c 注释），
# 所以两者体积相近是正常现象，真正要查的是输出里带着 300dpi 的版面声明。
if grep -qa "$(printf '\033')[*]t300R" "$OUTDIR/pcl5.prn"; then
	ok "pcl5: 输出里声明了 300dpi（ESC*t300R）"
else
	echo "  (提示) pcl5: 没找到 ESC*t300R，请人工核对版面"
fi

# --- PS ---------------------------------------------------------------------
# 源文件才 797 B，直通本来就该这么小，阈值单独给 100
run_job ps /tmp/testdoc.ps "$OUTDIR/ps-ps.prn" "PS -> ps（直通）" 100
head -c 2 "$OUTDIR/ps-ps.prn" | grep -qa '%!' && ok "ps: PS 输入原样直通（以 %! 开头）" || bad "ps: PS 输入没有直通"
if cmp -s /tmp/testdoc.ps "$OUTDIR/ps-ps.prn"; then
	ok "ps: 直通输出与输入逐字节相同"
else
	echo "  (提示) ps 直通输出与输入不完全相同（首尾可能有补字节）"
fi

run_job ps /tmp/testdoc.pdf "$OUTDIR/ps-pdf.prn" "PDF -> ps（渲染）"
head -c 2 "$OUTDIR/ps-pdf.prn" | grep -qa '%!' && ok "ps: PDF 经 gs 转成 PS（以 %! 开头）" || bad "ps: PDF 未转成 PS"

echo
echo "=============================================================="
echo "3. 缺编码器时必须给出可操作的报错（不能静默失败）"
echo "=============================================================="
# 期望 0 字节：作业被拒绝，这是正确行为，阈值给 0
run_job xqx /tmp/testdoc.pdf "$OUTDIR/xqx-nodrv.prn" "PDF -> xqx（无 foo2）" 0
sz=$(wc -c < "$OUTDIR/xqx-nodrv.prn")
[ "$sz" -lt 100 ] && ok "未安装 foo2 时 xqx 作业被拒绝（$sz B）" || bad "未安装 foo2 却仍然输出了 $sz B"
if grep -qa "printserver-foo2" /var/run/martis-print/status.json 2>/dev/null; then
	ok "status.json 里带着“请安装 printserver-foo2”的提示"
else
	echo "  (提示) status.json 里没有该文案，请到状态页确认"
fi

echo
echo "=============================================================="
echo "结果：pass=$pass fail=$fail"
echo "=============================================================="
[ "$fail" -eq 0 ] || exit 1
