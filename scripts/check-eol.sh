#!/bin/sh
#
# check-eol.sh - 检查 LuCI 源码与已打包 ipk 里的行尾符
#
# 为什么需要这个脚本：LuCI 的 Lua 模板解析器**不接受 CRLF**，症状是
#   首页 500 / "Runtime error"
#   日志只有：Syntax error in .../status.htm:1: unfinished string near '"'
# 这句话会把人往 JS 语法上引，实际与内容无关，纯粹是 0x0D 的问题。
#
# 为什么不能靠 Makefile 兜底（踩过）：luci.mk 在 `include $(TOPDIR)/feeds/luci/luci.mk`
# 那一刻就执行了 `$(eval $(call BuildPackage,...))`，`$(Build/Compile)` 被当场展开进
# 构建规则文本。之后再 `define Build/Compile` 写得再对也不会被执行 —— 实测在一份
# 527 行全 CRLF 的 cbi 模型上重编，产物里 527 个 CR 一个不少。所以校验必须放在
# 构建系统之外：源码进仓库时查一次，出包后再对 ipk 查一次。
#
# 用法：
#   sh scripts/check-eol.sh              # 查源码 + deploy-*/ 下的 ipk
#   sh scripts/check-eol.sh --src-only   # 只查源码
#
# 退出码：0 = 干净，1 = 发现问题
#
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT" || exit 1

SRC_ONLY=0
[ "${1:-}" = "--src-only" ] && SRC_ONLY=1

fails=0
warns=0

say_ok()  { echo "  [ OK ] $*"; }
say_bad() { fails=$((fails + 1)); echo "  [FAIL] $*"; }
say_warn(){ warns=$((warns + 1)); echo "  [warn] $*"; }

cr_count() { tr -cd '\r' < "$1" | wc -c | tr -d ' '; }

echo "=============================================================="
echo "1. 源码：LuCI 界面文件不得含 CR"
echo "=============================================================="
# .htm/.ut 是模板，解析器直接拒收 CRLF；.lua/.js/.json/.po 容错但一并归一。
tmp="$ROOT/.tmp-eol-src.$$"
find luci-app-martis-print/luasrc -type f \
	\( -name '*.htm' -o -name '*.ut' -o -name '*.lua' -o -name '*.js' \
	   -o -name '*.json' -o -name '*.po' \) 2>/dev/null > "$tmp"
n=0
while IFS= read -r f; do
	n=$((n + 1))
	c=$(cr_count "$f")
	[ "$c" -eq 0 ] && continue
	case "$f" in
		*.htm|*.ut) say_bad "$f 含 $c 个 CR（模板解析器会 500）" ;;
		*)          say_warn "$f 含 $c 个 CR（能跑，但请归一为 LF）" ;;
	esac
done < "$tmp"
rm -f "$tmp"
[ "$n" -gt 0 ] && say_ok "扫过 $n 个界面文件"

# 仓库里其它位置的模板同样要查（比如 bench/ 里的模板桩）
find . -path ./.git -prune -o -type f -name '*.htm' -print 2>/dev/null | while IFS= read -r f; do
	cr_count "$f"
done | sort -u | while read -r c; do
	[ "$c" -eq 0 ] || echo "  [warn] 仓库里有 .htm 含 CR（$c 个）"
done

if [ "$SRC_ONLY" -eq 0 ]; then
	echo
	echo "=============================================================="
	echo "2. 已打包 ipk：解开后不得含 CR（防止构建期归一化没跑）"
	echo "=============================================================="
	found=0
	for d in deploy-mipsel deploy-x86_64; do
		[ -d "$d" ] || continue
		for ipk in "$d"/luci-app-martis-print_*_all.ipk; do
			[ -f "$ipk" ] || continue
			found=$((found + 1))
			w="$ROOT/.tmp-eol.$$"
			mkdir -p "$w"
			cp "$ipk" "$w/pkg.ipk"
			(cd "$w" && tar xzf pkg.ipk 2>/dev/null && mkdir -p d && tar xzf data.tar.gz -C d 2>/dev/null)
			if [ ! -d "$w/d/usr/lib/lua/luci" ]; then
				say_warn "$(basename "$ipk")：解不出 usr/lib/lua/luci，跳过"
				rm -rf "$w"; continue
			fi
			bad=0
			# 模板：绝对不允许
			for t in $(find "$w/d/usr/lib/lua/luci" -type f \( -name '*.htm' -o -name '*.ut' \) 2>/dev/null); do
				c=$(cr_count "$t")
				[ "$c" -eq 0 ] && continue
				say_bad "$(basename "$ipk")：${t#"$w"/d/} 含 $c 个 CR —— 这个包打开发就是 500"
				bad=1
			done
			# Lua 脚本：容错，但要看得见
			for t in $(find "$w/d/usr/lib/lua/luci" -type f -name '*.lua' 2>/dev/null); do
				c=$(cr_count "$t")
				[ "$c" -eq 0 ] && continue
				say_warn "$(basename "$ipk")：${t#"$w"/d/} 含 $c 个 CR（能跑）"
			done
			[ "$bad" -eq 0 ] && say_ok "$(basename "$ipk") 的模板均为 LF"
			rm -rf "$w"
		done
	done
	[ "$found" -gt 0 ] || say_warn "deploy-*/ 下没有 luci-app-martis-print_*_all.ipk"
fi

echo
echo "=============================================================="
echo "结果：fail=$fails warn=$warns"
echo "=============================================================="
[ "$fails" -eq 0 ] || exit 1
