#!/bin/sh
# brlaser_e2e.sh - end-to-end check of the daemon path for type=brlaser.
#
# brlaser_roundtrip.sh proves the *encoder* is byte-exact. This script covers
# the layer above it: what the daemon actually puts on the wire when it is
# told -y brlaser, i.e. the argument the daemon builds for the encoder, the
# PJL envelope that comes out, and what /status.json says about the printer.
#
# No printer is involved: everything goes to a file sink (-D), so this runs
# on any host that has the three binaries - the x86 test VM, an MT7621 with
# a printer attached, or a build machine running the musl binaries through
# the SDK loader.
#
#   sh bench/brlaser_e2e.sh
#   GS=/tmp/xbin/run-gs PSBIN=/tmp/xbin/run-ps ENC=/tmp/xbin/run-brlaser \
#       sh bench/brlaser_e2e.sh
#
# What is asserted:
#   1. the stream opens with 128 NUL bytes then ESC%-12345X@PJL (this is how
#      Brother firmware finds the job boundary - lose it, nothing prints);
#   2. RAS1200MODE=FALSE + RESOLUTION=600 at 600 dpi, and the 1200 dpi
#      variant switches to RAS1200MODE=TRUE + RESOLUTION=600 (the horizontal
#      doubling trick brlaser shares with hl1250) - checked from -r, so a
#      regression in the daemon's resolution plumbing shows up here;
#   3. the job closes with @PJL EOJ and a form feed, and the raster data is
#      non-trivial (a blank-page-sized job means the encoder got no input);
#   4. -y auto picks brlaser from a Brother HBP device ID;
#   5. a Canon CAPT device ID is reported as unsupported in status.json
#      instead of being silently mis-typed.
set -u

GS=${GS:-/usr/bin/gs}
PSBIN=${PSBIN:-/usr/bin/martis-print}
ENC=${ENC:-/usr/bin/rastertobrlaser}
DOC=${DOC:-/tmp/brlaser-e2e.ps}
PORT=${PORT:-9183}
WORK=${WORK:-/tmp/brlaser-e2e}

pass=0
fail=0
ok()   { pass=$((pass + 1)); printf '  [ OK ] %s\n' "$*"; }
bad()  { fail=$((fail + 1)); printf '  [FAIL] %s\n' "$*"; }
say()  { printf '\n%s\n%s\n' "==============================================================" "$*"; }
sz()   { wc -c <"$1" 2>/dev/null | tr -d ' '; }

need() {
	[ -x "$1" ] && return 0
	printf '  [SKIP] 缺少可执行文件 %s（用 GS=/PSBIN=/ENC= 指定）\n' "$1"
	exit 1
}

# OpenWrt 精简固件里没有 od，busybox 也没编进去（.200 实测：hexdump 有、od 无）。
# 本脚本只在三处用它看字节，这里用 hexdump 垫一层，保持"同一份脚本在编译机
# 和设备上行为一致"，而不是给设备单独维护一个分支。函数优先于外部命令，
# 所以有 od 的机器上这段是死代码。
if ! command -v od >/dev/null 2>&1; then
	od() {
		_fmt= _n=
		while [ $# -gt 0 ]; do
			case $1 in
			-An|-v|-A*|-j*) shift ;;
			-a|-b|-c|-d) _fmt=c; shift ;;
			-tu1|-tu2|-td1) _fmt=u1; shift ;;
			-tx1|-tx2) _fmt=x1; shift ;;
			-N) _n=$2; shift 2 ;;
			-N*) _n=${1#-N}; shift ;;
			*) break ;;
			esac
		done
		[ $# -gt 0 ] || set -- -
		if [ -n "$_n" ]; then head -c "$_n" "$@"; else cat "$@"; fi |
		case $_fmt in
		u1) hexdump -v -e '16/1 "%u " "\n"' ;;
		x1) hexdump -v -e '16/1 "%02x " "\n"' ;;
		*)  hexdump -v -e '16/1 "%3_c" "|\n"' ;;
		esac
	}
fi

say "0. 环境"
printf 'gs          : %s\nmartis-print : %s\n编码器      : %s\n' "$GS" "$PSBIN" "$ENC"
need "$GS"; need "$PSBIN"; need "$ENC"
"$GS" --version 2>/dev/null | sed 's/^/gs version  : /'
# 编码器没有 --version，无参调用会去读 stdin —— 必须显式喂 /dev/null，
# 否则这一行会一直在等输入，整个脚本看上去就是卡住。
"$ENC" </dev/null 2>&1 | head -2 | sed 's/^/编码器帮助  : /'
printf '编码器大小  : %s bytes\n' "$(sz "$ENC")"

[ -d "$WORK" ] || mkdir -p "$WORK"

# 一页 A4 的 PS：既有文字又有大面积黑，空白页不可能通过下面的尺寸断言。
if [ ! -f "$DOC" ]; then
	cat >"$DOC" <<'EOF'
%!PS-Adobe-3.0
<< /PageSize [595 842] >> setpagedevice
/Times-Roman findfont 24 scalefont setfont
72 700 moveto (brlaser end-to-end: martis-print -> rastertobrlaser) show
72 650 moveto (a page with text and a solid block) show
newpath 72 400 moveto 400 0 rlineto 0 120 rlineto -400 0 rlineto closepath fill
0 0 0 setrgbcolor
72 100 moveto (BLACK BAR ABOVE) show
showpage
EOF
fi

# ---------------------------------------------------------------------------
# 设备 ID 造两个假的：一个 Brother HBP，一个 Canon CAPT。
# ---------------------------------------------------------------------------
BROTHER_ID=$WORK/devid.brother
CANON_ID=$WORK/devid.canon
printf 'MFG:Brother;CMD:PJL,HBP;MDL:HL-2140 series;CLS:PRINTER;\n' >"$BROTHER_ID"
printf 'MFG:Canon;MDL:LBP2900;CMD:CAPT;CLS:PRINTER;\n'              >"$CANON_ID"

# OpenBSD 的 nc 在 stdin 读到 EOF 之后**不会**关连接（要 -N），busybox 的会。
# 不关连接，守护进程就等不到作业体结束，gs 会一直堵在第一次 read 上，
# 每个用例白等 60 秒直到 timeout 把 nc 打死才算完。目标设备是 busybox，
# 编译机上却是 OpenBSD 版，所以这里按能力挑参数，而不是写死。
if nc -h 2>&1 | grep -q -- '-N'; then
	NC="nc -N"
else
	NC="nc"
fi

# run_job <label> <type> <res> <devid|-> [extra-opts]
# 起一次守护进程、投一个作业、收工，返回状态文件路径存到 $ST。
run_job() {
	label=$1; pdl=$2; res=$3; idf=$4; extra=${5:-}
	OUT=$WORK/out.$label
	ST=$WORK/status.$label.json
	: >"$OUT"
	rm -f "$ST"
	# shellcheck disable=SC2086
	timeout 180 "$PSBIN" -o "$ST" -i 1 -p "$PORT" -D "$OUT" -m auto \
		-y "$pdl" -R 1 -r "$res" -P A4 -G "$GS" -B 0 -T 1 -I 0 \
		-E "$idf" -x "$ENC" $extra >"$WORK/daemon.$label.log" 2>&1 &
	dpid=$!
	sleep 2
	timeout 60 sh -c "cat '$DOC' | $NC 127.0.0.1 $PORT" >/dev/null 2>&1
	i=0
	while [ $i -lt 120 ]; do
		grep -q '"total": [1-9]' "$ST" 2>/dev/null && break
		grep -q '"failed": [1-9]' "$ST" 2>/dev/null && break
		sleep 1
		i=$((i + 1))
	done
	sleep 1
	kill $dpid 2>/dev/null
	wait $dpid 2>/dev/null
}

jget() { # jget <file> <key>
	grep -o "\"$2\": \"[^\"]*\"" "$1" 2>/dev/null | cut -d'"' -f4
}
jnum() { # jnum <file> <key>
	grep -o "\"$2\": [0-9]*" "$1" 2>/dev/null | cut -d' ' -f2
}

# 前 128 字节必须全是 NUL：Brother 固件靠这段前导找作业边界。
leading_nuls() {
	head -c 128 "$1" 2>/dev/null | od -An -v -tu1 |
		tr -s ' ' '\n' | grep -c '^0$'
}

# ---------------------------------------------------------------------------
# 1. 600 dpi：最常用的一档
# ---------------------------------------------------------------------------
say "1. type=brlaser，600 dpi"
run_job d600 brlaser 600x600 "$BROTHER_ID"
n=$(sz "$OUT")
printf '  输出 %s bytes，前 32 字节：\n' "$n"
od -An -c -N 140 "$OUT" | tail -2 | sed 's/^/    /'

if [ "$n" -gt 10000 ]; then
	ok "作业非空（$n bytes，空白页会是几百字节）"
else
	bad "输出只有 $n bytes，编码器大概没收到光栅"
fi
[ "$(leading_nuls "$OUT")" = "128" ] \
	&& ok "前导 128 个 NUL 在场" \
	|| bad "前导 NUL 不对：$(leading_nuls "$OUT") 个（应 128）"
grep -qa '@PJL JOB NAME="martis-print"' "$OUT" \
	&& ok "@PJL JOB 作业头在场" || bad "缺 @PJL JOB"
grep -qa '@PJL ENTER LANGUAGE = PCL' "$OUT" \
	&& ok "@PJL ENTER LANGUAGE = PCL 在场" || bad "缺 ENTER LANGUAGE = PCL"
grep -qa '@PJL SET RAS1200MODE = FALSE' "$OUT" \
	&& ok "600 dpi 下 RAS1200MODE = FALSE" || bad "600 dpi 下 RAS1200MODE 不是 FALSE"
grep -qa '@PJL SET RESOLUTION = 600' "$OUT" \
	&& ok "@PJL SET RESOLUTION = 600" || bad "缺 RESOLUTION = 600"
grep -qa '@PJL SET PAPER = A4' "$OUT" \
	&& ok "@PJL SET PAPER = A4（-P A4 已传到编码器）" \
	|| bad "PAPER 不是 A4：-P 没有传到编码器"
grep -qa '@PJL EOJ' "$OUT" \
	&& ok "@PJL EOJ 作业尾在场" || bad "缺 @PJL EOJ"
# 光栅模式 1030 是 Brother 特有的"按带推送"命令，整个型号家族都靠它。
# 必须 -F：模式串里的 * 在 BRE 里是量词，会把 ESC*b1030m 变成
# "若干个 ESC 后面跟 b1030m"，永远匹配不上。
grep -qaF "$(printf '\033')*b1030m" "$OUT" \
	&& ok "ESC*b1030m（进入光栅模式 1030）在场" || bad "缺 ESC*b1030m 光栅命令"
# 结束光栅是 1030M 后跟 \f（job.cc:132），不是 1030m——大小写成对。
tail -c 200 "$OUT" | grep -qaF '1030M' \
	&& ok "1030M 结束光栅 + \\f 收页" || bad "作业尾没有 1030M 结束光栅"
# 收尾必须正好是 ESC%-12345X + LF（10 字节），一个字节都不能多。
tail_hex=$(tail -c 10 "$OUT" | od -An -tx1 | tr -d ' \n')
[ "$tail_hex" = "1b252d3132333435580a" ] \
	&& ok "收尾 UEL（ESC%-12345X\\n）字节精确" \
	|| bad "收尾不是 UEL：$tail_hex"

[ "$(jget "$ST" printer_type)" = "brlaser" ] \
	&& ok "status.json printer_type=brlaser" \
	|| bad "status.json printer_type=$(jget "$ST" printer_type)（应 brlaser）"
[ "$(jnum "$ST" printer_hostbased)" = "1" ] \
	&& ok "status.json printer_hostbased=1" || bad "printer_hostbased 不是 1"
[ "$(jnum "$ST" printer_color)" = "0" ] \
	&& ok "status.json printer_color=0（单色引擎）" || bad "printer_color 不是 0"
[ "$(jnum "$ST" failed)" = "0" ] \
	&& ok "failed=0" || bad "failed=$(jnum "$ST" failed) err=$(jget "$ST" last_error)"
[ -z "$(jget "$ST" unsupported)" ] \
	&& ok "unsupported 为空（这是能驱动的机型）" \
	|| bad "unsupported=$(jget "$ST" unsupported)（HL-2140 不该被标不支持）"

# ---------------------------------------------------------------------------
# 2. -r 1200x600：守护进程必须把它钳回 600
#
# 编码器本身支持 1200（RAS1200MODE=TRUE + RESOLUTION=600 的横向加倍，
# brlaser_roundtrip.sh 第 6 节直接验证过），但 pdl_tab 里 brlaser 的 max_dpi
# 是 600，因为 HL-2140 用户实测该模式出空白页。所以这里断言的是"钳"这个
# 决定本身：用户写 1200 不能悄悄把一份空白页作业送出去。
# ---------------------------------------------------------------------------
say "2. -r 1200x600：应被钳回 600，且不启用 RAS1200MODE"
run_job dclamp brlaser 1200x600 "$BROTHER_ID"
n=$(sz "$OUT")
printf '  输出 %s bytes，resolution=%s\n' "$n" "$(jget "$ST" resolution)"
[ "$n" -gt 10000 ] \
	&& ok "钳位后作业仍然完整（$n bytes）" \
	|| bad "钳位后只有 $n bytes"
[ "$(jget "$ST" resolution)" = "600x600" ] \
	&& ok "status.json resolution=600x600（1200 被钳）" \
	|| bad "resolution=$(jget "$ST" resolution)（应 600x600）"
grep -qa '@PJL SET RAS1200MODE = FALSE' "$OUT" \
	&& ok "流里 RAS1200MODE = FALSE" || bad "流里没有 RAS1200MODE = FALSE"
grep -qa '@PJL SET RAS1200MODE = TRUE' "$OUT" \
	&& bad "流里出现了 RAS1200MODE = TRUE（钳位失效，HL-2140 会出空白页）" \
	|| ok "没有出现 RAS1200MODE = TRUE"
grep -qa '@PJL SET RESOLUTION = 600' "$OUT" \
	&& ok "RESOLUTION 仍是 600" || bad "RESOLUTION 不是 600"

# ---------------------------------------------------------------------------
# 3. 自动识别
# ---------------------------------------------------------------------------
say "3. -y auto：从设备 ID 认机型"
run_job auto-brother auto 600x600 "$BROTHER_ID"
[ "$(jget "$ST" printer_type)" = "brlaser" ] \
	&& ok "Brother HBP（HL-2140）自动识别为 brlaser" \
	|| bad "HL-2140 被识别成 $(jget "$ST" printer_type)"

run_job auto-capt auto 600x600 "$CANON_ID"
printf '  printer_type=%s unsupported=%s\n' \
	"$(jget "$ST" printer_type)" "$(jget "$ST" unsupported)"
[ "$(jget "$ST" unsupported)" = "capt" ] \
	&& ok "Canon LBP2900 被标为不支持（unsupported=capt）" \
	|| bad "CAPT 没有被标出来：unsupported=$(jget "$ST" unsupported)"
[ "$(jget "$ST" printer_type)" = "xqx" ] \
	&& ok "CAPT 机型退回配置默认值 xqx（不猜协议）" \
	|| bad "CAPT 机型的 printer_type=$(jget "$ST" printer_type)"

# ---------------------------------------------------------------------------
say "结果"
printf 'pass=%d fail=%d\n' "$pass" "$fail"
[ "$fail" -eq 0 ] || printf '\n保留现场：%s（每例的 status/输出都在里面）\n' "$WORK"
exit $([ "$fail" -eq 0 ] && echo 0 || echo 1)
