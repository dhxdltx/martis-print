#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# check-i18n.sh - LuCI 界面的基底语言必须是英文，中文只能出现在 po/ 里
#
# 为什么需要这个脚本：LuCI 的界面包（luci-app-martis-print）设计成"英文 + 语言包"，
# 中文由 luci-i18n-martis-print-zh-cn 提供。一旦有人在 luasrc/ 里写死一句中文，
# 编译不会失败、页面也不会报错，只是英文界面里突兀地冒出中文，而且那句中文永远
# 翻译不了（它自己就是"译文"）。这种问题靠人眼在几百行模板里找，找不干净。
#
# 检查项：
#   1. luasrc/ 下不得出现非 ASCII 字节（fail）
#   2. po/ 结构：msgid 不重复、msgstr 不为空（fail）
#   3. luasrc/ 不得用 `_` 作循环/占位变量（fail）
#   4. 覆盖率：luasrc 里每个 translate()/_( )/<%: %> 的 msgid 都在 po 里（有 python 时 fail）
#
# 第 3 项要解析 Lua 的字符串拼接（"a" .. "b"），shell 做不可靠，因此交给
# scripts/i18n-coverage.py；机器上没有 python 时退化为只跑前两项。
#
# 用法：
#   sh scripts/check-i18n.sh
#
# 退出码：0 = 干净，1 = 发现问题
#
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
APP="$ROOT/luci-app-martis-print"
LUASRC="$APP/luasrc"
PO="$APP/po/zh_Hans/martis-print.po"

fails=0
warns=0

say_ok()  { echo "  [ OK ] $*"; }
say_bad() { fails=$((fails + 1)); echo "  [FAIL] $*"; }
say_warn(){ warns=$((warns + 1)); echo "  [warn] $*"; }

echo "=============================================================="
echo "1. luasrc：界面基底语言为英文，不得含非 ASCII 字节"

if [ ! -d "$LUASRC" ]; then
	say_bad "缺少目录 $LUASRC"
else
	# [:print:] 在 C locale 下是 0x20-0x7E，非 ASCII 字节一律落在外面。
	hits=$(LC_ALL=C grep -rn '[^[:print:][:space:]]' "$LUASRC" 2>/dev/null || true)
	if [ -n "$hits" ]; then
		printf '%s\n' "$hits" | sed 's/^/         /'
		say_bad "luasrc 含非 ASCII 字符（中文应写进 po/zh_Hans/martis-print.po）"
	else
		say_ok "luasrc 全为 ASCII"
	fi
fi

echo "=============================================================="
echo "2. po：结构完整（无重复 msgid、无空 msgstr）"

if [ ! -f "$PO" ]; then
	say_bad "缺少 $PO"
else
	# 极简 PO 解析：按 msgid/msgstr 分块，把续行拼回去（PO 的续行是直接拼接）。
	stats=$(awk '
		function unq(s) {
			sub(/^[ \t]*"/, "", s); sub(/"$/, "", s)
			return s
		}
		function emit() {
			if (mid == "") return
			n++
			if (mstr == "") { printf "EMPTY\t%s\n", mid }
			if (seen[mid] != "") { printf "DUP\t%s\n", mid }
			seen[mid] = 1
		}
		/^[ \t]*#/ { next }
		/^msgid[ \t]/ { emit(); mid = unq(substr($0, 7)); mstr = ""; field = "id"; next }
		/^msgstr[ \t]/ { mstr = unq(substr($0, 8)); field = "str"; next }
		/^"/ {
			if (field == "id") mid = mid unq($0)
			else if (field == "str") mstr = mstr unq($0)
			next
		}
		END { emit(); printf "COUNT\t%d\n", n }
	' "$PO")

	empty=$(printf '%s\n' "$stats" | grep -c '^EMPTY' || true)
	dup=$(printf '%s\n' "$stats" | grep -c '^DUP' || true)
	n=$(printf '%s\n' "$stats" | sed -n 's/^COUNT[[:space:]]*//p')

	printf '%s\n' "$stats" | sed -n 's/^EMPTY\t/  [FAIL] 空 msgstr: /p'
	printf '%s\n' "$stats" | sed -n 's/^DUP\t/  [FAIL] 重复 msgid: /p'

	if [ "$empty" -gt 0 ] || [ "$dup" -gt 0 ]; then
		say_bad "po 结构有问题（${n:-0} 条，${empty} 条空译文，${dup} 条重复）"
	else
		say_ok "po 结构正常（${n:-0} 条）"
	fi
fi

echo "=============================================================="
echo "3. 遮蔽：luasrc 不得用 _ 作循环变量或占位变量"

# `_` 是 LuCI 注入的全局 translate()。写成 `for _, x in ipairs(...)` 会让 `_`
# 在循环体里变成一个数字局部变量，其后每一次 _("...") 都在运行期炸掉：
#   attempt to call local '_' (a number value)
# 这是合法的 Lua（遮蔽），语法检查和 linter 都不会报，只有真的跑页面才暴露。
if [ -d "$LUASRC" ]; then
	hits=$(grep -rn 'for[[:space:]]\+_[[:space:]]*,\|for[[:space:]]\+_[[:space:]]\+in' "$LUASRC" 2>/dev/null || true)
	if [ -n "$hits" ]; then
		printf '%s\n' "$hits" | sed 's/^/         /'
		say_bad "使用了 for _, ...：_ 是 translate()，被遮蔽后 _() 调用会崩"
	else
		say_ok "没有遮蔽 _"
	fi
fi

echo "=============================================================="
echo "4. 覆盖率：luasrc 的每个 msgid 都在 po 里"

PY=""
for cand in python3 python; do
	if command -v "$cand" >/dev/null 2>&1; then PY="$cand"; break; fi
done

if [ -z "$PY" ]; then
	say_warn "没有 python，跳过覆盖率检查（scripts/i18n-coverage.py）"
else
	if "$PY" "$ROOT/scripts/i18n-coverage.py" "$APP"; then
		say_ok "覆盖率检查通过"
	else
		say_bad "覆盖率检查未通过（见上面的明细）"
	fi
fi

echo "=============================================================="
echo "结果：fail=$fails warn=$warns"
[ "$fails" -eq 0 ] || exit 1
exit 0
