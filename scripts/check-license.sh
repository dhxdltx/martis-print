#!/bin/sh
#
# check-license.sh - GPL 合规自检
#
# 在仓库根目录运行：sh scripts/check-license.sh
# 退出码 0 = 可以发布；非 0 = 有 P0 级问题，禁止发布。
#
# 检查项：
#   1. 每个包 Makefile 都声明了 PKG_LICENSE，且不含裸 "GPL-2.0"/"GPL-3.0"
#      （裸值在 SPDX 里含义不明，且 GPL-2.0-only 与 AGPL/GPLv3 冲突）
#   2. LICENSES/ 下引用的许可证全文齐全
#   3. vendored 源码的上游版权声明没有被删掉
#   4. 自有源码带 SPDX 标识（缺失只告警，不阻断）
#   5. 发布产物附近有源码包与校验和
#
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT" || exit 1

FAIL=0
WARN=0

say()  { printf '%s\n' "$*"; }
ok()   { printf '  [ OK ] %s\n' "$*"; }
bad()  { printf '  [FAIL] %s\n' "$*"; FAIL=$((FAIL + 1)); }
warn() { printf '  [warn] %s\n' "$*"; WARN=$((WARN + 1)); }

# ---------------------------------------------------------------------------
# 1. Makefile 里的许可证声明
# ---------------------------------------------------------------------------
say "1. 包的许可证声明"

for mk in */Makefile; do
	pkg=$(dirname "$mk")
	lic=$(sed -n 's/^[[:space:]]*PKG_LICENSE[[:space:]]*:*=[[:space:]]*//p' "$mk" | head -1)

	if [ -z "$lic" ]; then
		bad "$pkg: 缺少 PKG_LICENSE"
		continue
	fi

	case "$lic" in
	GPL-2.0|GPL-3.0|LGPL-2.1|AGPL-3.0)
		bad "$pkg: PKG_LICENSE='$lic' 含义不明，请写成 $lic-only 或 $lic-or-later"
		;;
	*)
		ok "$pkg: $lic"
		;;
	esac

	# 自有代码一旦出现 -only，就与 AirSane(GPL-3.0+) / Ghostscript(AGPL-3.0+) 不可兼容
	case "$lic" in
	GPL-2.0-only)
		# 唯一允许的例外：printserver-spl。这个 -only 不是我们的选择，是上游
		# SpliX 锁死的（45 个文件都写 "version 2"，没有 "or any later version"），
		# 我们不能也不该改写别人的许可证，只能把约束写清楚并守住。
		case "$pkg" in
		printserver-spl)
			ok "$pkg: GPL-2.0-only（上游锁死，白名单例外）"
			if grep -q "不得与 GPLv3" printserver-spl/src/ORIGIN.md 2>/dev/null; then
				ok "printserver-spl: ORIGIN.md 记录了「不得与 GPLv3+/AGPL 链接」"
			else
				bad "printserver-spl: ORIGIN.md 缺少「不得与 GPLv3+/AGPL 链接」的约束说明"
			fi
			;;
		*)
			bad "$pkg: GPL-2.0-only 与 AirSane / Ghostscript 无法组合，必须改为 -or-later"
			;;
		esac
		;;
	esac
done

# ---------------------------------------------------------------------------
# 2. 许可证全文
# ---------------------------------------------------------------------------
say ""
say "2. LICENSES/ 下的许可证全文"

for t in GPL-2.0 GPL-3.0 LGPL-2.1 AGPL-3.0 Apache-2.0; do
	if [ -s "LICENSES/$t.txt" ]; then
		ok "LICENSES/$t.txt ($(wc -c <"LICENSES/$t.txt" | tr -d ' ') 字节)"
	else
		bad "LICENSES/$t.txt 缺失或为空"
	fi
done

# ---------------------------------------------------------------------------
# 3. vendored 源码的上游版权头
# ---------------------------------------------------------------------------
say ""
say "3. vendored 源码的上游声明"

check_head() {
	f=$1
	pat=$2
	label=$3
	if [ ! -f "$f" ]; then
		bad "$label: 文件不存在 $f"
		return
	fi
	if head -40 "$f" | grep -qi "$pat"; then
		ok "$label"
	else
		bad "$label: 前 40 行找不到 '$pat'（上游版权/许可声明被删？）"
	fi
}

check_head foo2xqx/src/foo2xqx.c            "GNU General Public License" "foo2xqx.c  GPL-2.0-or-later (Rick Richardson)"
check_head foo2xqx/src/jbig.c               "Markus Kuhn"               "jbig.c     JBIG-KIT 2.1 (Markus Kuhn) GPL-2.0+"
check_head foo2xqx/src/jbig_ar.c            "GNU General Public License" "jbig_ar.c  JBIG-KIT 2.1 GPL-2.0+"
check_head sane-backend-hpljm1005/src/backend/hpljm1005.c "Philippe"    "hpljm1005.c GPL-2.0+ (Philippe Retornaz)"

# SpliX：v2-only 的那几处证据必须还在（否则 "GPL-2.0-only" 的声明就没有依据）
check_head printserver-spl/src/src/algo0x0e.cpp "version 2 of the License" "splix algo0x0e.cpp  声明为 version 2"
check_head printserver-spl/src/libjbig/jbig85.c "Markus Kuhn"             "splix jbig85.c      JBIG-KIT 2.1 (Markus Kuhn)"

if [ -s printserver-spl/src/COPYING ]; then
	ok "splix COPYING 在场（$(wc -c <printserver-spl/src/COPYING | tr -d ' ') 字节）"
else
	bad "splix COPYING 缺失或为空"
fi

# 上游是 v2-only：如果谁把它改成 "or later"，我们就是在替别人改许可证
if grep -rqs "any later version" printserver-spl/src/src printserver-spl/src/include; then
	bad "splix 源码里出现了 'any later version'——与 PKG_LICENSE=GPL-2.0-only 矛盾，请复核上游原文"
else
	ok "splix 45 个源文件均无 'any later version'，GPL-2.0-only 成立"
fi

# 0x0E 补丁：必须同时有补丁文件、且在 Makefile 里被应用
PATCH0E=printserver-spl/files/patches/0001-algo0x0E-pad-blanks-into-output.patch
if [ -f "$PATCH0E" ] &&
	grep -q '^+        output\[outputSize++\] = 0xff;' "$PATCH0E"; then
	ok "splix 0x0E 补丁在场（写目标是 output[...]）"
else
	bad "splix 0x0E 补丁缺失或内容不对：$PATCH0E"
fi
if grep -q "algo0x0E-pad-blanks-into-output.patch" printserver-spl/Makefile; then
	ok "splix 0x0E 补丁已在 Build/Prepare 中应用"
else
	bad "printserver-spl/Makefile 没有应用 0x0E 补丁（构建出的二进制会带上游 bug）"
fi

if head -40 sane-backend-hpljm1005/src/backend/hpljm1005.c 2>/dev/null |
		grep -qi "special exception"; then
	ok "hpljm1005.c 保留了 SANE linking exception"
else
	bad "hpljm1005.c 丢失 SANE linking exception 段落"
fi

# brlaser：上游 GPL-2.0-or-later，我们一行没改，所以只需证明
# (a) 版权头还在、(b) COPYING 全文在场、(c) 自写的那个文件带 SPDX。
for f in line.cc job.cc; do
	check_head "printserver-brlaser/src/$f" "GNU General Public License" \
		"brlaser $f  GPL-2.0-or-later"
done

# 与我们"没有修改上游"的声明相互印证：上游写的是 either version 2 ... or later，
# 一旦有人把这句话删掉，PKG_LICENSE 的 -or-later 就失去依据。
if head -20 printserver-brlaser/src/line.cc | grep -qi "any later version"; then
	ok "brlaser line.cc 声明含 'any later version'，-or-later 成立"
else
	bad "brlaser line.cc 找不到 'any later version'——与 PKG_LICENSE=GPL-2.0-or-later 矛盾"
fi

if [ -s printserver-brlaser/src/COPYING ]; then
	ok "brlaser COPYING 在场（$(wc -c <printserver-brlaser/src/COPYING | tr -d ' ') 字节）"
else
	bad "brlaser COPYING 缺失或为空"
fi

if head -5 printserver-brlaser/src/brlaser-pbm.cc | grep -q "SPDX-License-Identifier: GPL-2.0-or-later"; then
	ok "brlaser-pbm.cc（自写）带 SPDX 标识"
else
	bad "brlaser-pbm.cc 缺 SPDX 标识"
fi

# brdecode.cc 是上游的测试用反向解码器，只能留在源码树里做回环验证，
# 绝不能进 ipk ——「装进产物的每个文件都必须在 §1/§3.2 有出处」。
if grep -q "brdecode" printserver-brlaser/Makefile; then
	bad "printserver-brlaser/Makefile 提到了 brdecode——测试用解码器不应进 ipk"
else
	ok "brdecode.cc 未进 ipk（仅作 bench 回环验证用）"
fi

# 上游固定点必须随源码留档，否则 §1 的 commit 无从复核
if grep -q "2a49e3287c70c254e7e3ac9dabe9d6a07218c3fa" printserver-brlaser/src/ORIGIN.md; then
	ok "brlaser ORIGIN.md 记录了上游 commit 2a49e32"
else
	bad "brlaser ORIGIN.md 缺上游 commit 固定点"
fi

# ---------------------------------------------------------------------------
# 4. 自有源码的 SPDX 标识（告警级）
# ---------------------------------------------------------------------------
say ""
say "4. 自有源码的 SPDX 标识（缺失仅告警）"

missing=0
total=0
for f in martis-print/src/*.c martis-print/src/*.h printscan/src/*.c \
         luci-app-martis-print/luasrc/controller/*.lua \
         luci-app-martis-print/luasrc/model/cbi/*.lua; do
	[ -f "$f" ] || continue
	total=$((total + 1))
	if ! head -12 "$f" | grep -q "SPDX-License-Identifier"; then
		missing=$((missing + 1))
		[ "$missing" -le 5 ] && warn "缺 SPDX: $f"
	fi
done
if [ "$missing" -eq 0 ]; then
	ok "全部 $total 个自有源文件均带 SPDX 标识"
else
	warn "$missing/$total 个自有源文件缺 SPDX 标识（不影响发布，但再分发者需自行推断条款）"
fi

# ---------------------------------------------------------------------------
# 5. 发布产物
# ---------------------------------------------------------------------------
say ""
say "5. 发布产物完整性"

if [ -f LICENSE ] && [ -f THIRD-PARTY-NOTICES.md ]; then
	ok "LICENSE 与 THIRD-PARTY-NOTICES.md 存在"
else
	bad "LICENSE 或 THIRD-PARTY-NOTICES.md 缺失"
fi

if [ -x scripts/mksource-release.sh ]; then
	ok "scripts/mksource-release.sh 可执行"
else
	warn "scripts/mksource-release.sh 缺失或不可执行，无法生成源码发布包"
fi

for d in deploy-mipsel deploy-x86_64; do
	[ -d "$d" ] || continue
	if ls "$d"/*.ipk >/dev/null 2>&1; then
		if ls "$d"/SHA256SUMS >/dev/null 2>&1; then
			ok "$d: 有 SHA256SUMS"
		else
			warn "$d: 缺少 SHA256SUMS（发布前请在包目录执行 sha256sum *.ipk > SHA256SUMS）"
		fi
	fi
done

# ---------------------------------------------------------------------------
# 6. gs 的 contrib/ 设备登记（THIRD-PARTY-NOTICES §1.2）
# ---------------------------------------------------------------------------
# `--disable-contrib` 已去掉，编进 gs 二进制的还有三个条款不同于主体的文件。
# 这里把"哪些设备来自 contrib/"固化下来：既校验它们确实在 PRINT_GS_DEVICES 里
# （防止有人删了设备却忘了删本表），也校验本表在声明的档位上（防止加了设备漏登记）。
say ""
say "6. gs contrib/ 设备与第三方登记"

CONTRIB_DEVS="hl1250 hl1240 cdj850 cdj880 cdj1600 chp2200 lxm3200"
GSMK=printserver-gs/Makefile
if [ -f "$GSMK" ]; then
	devs_line=$(sed -n '/^PRINT_GS_DEVICES/,/^[^ \t]/p' "$GSMK" | tr -d '\\\t' | tr '\n' ' ')
	missing_reg=0
	for d in $CONTRIB_DEVS; do
		case " $devs_line " in
		*" $d "*) ;;
		*) warn "设备 $d 来自 contrib/，但已不在 $GSMK 的 PRINT_GS_DEVICES 里（登记表可删对应行）"; missing_reg=1 ;;
		esac
	done

	# 只看生效的 configure 参数，注释里讨论这个开关是正常的（Makefile 第 41 行就有一大段）。
	if grep -v '^[[:space:]]*#' "$GSMK" | grep -q -- "--disable-contrib"; then
		bad "$GSMK 又出现了 --disable-contrib，而上面登记了 contrib 设备——二者矛盾"
	else
		ok "$GSMK 未关闭 contrib（与 §1.2 的登记一致）"
	fi

	if [ -f THIRD-PARTY-NOTICES.md ]; then
		unreg=""
		for d in $CONTRIB_DEVS; do
			grep -q "\`$d\`" THIRD-PARTY-NOTICES.md || unreg="$unreg $d"
		done
		if [ -n "$unreg" ]; then
			bad "THIRD-PARTY-NOTICES.md §1.2 未登记贡献源文件对应的设备:$unreg"
		else
			ok "THIRD-PARTY-NOTICES.md §1.2 已登记 7 个 contrib 设备"
		fi
		for f in gdevhl12.c gdevcd8.c gdevlx32.c; do
			grep -q "$f" THIRD-PARTY-NOTICES.md || bad "THIRD-PARTY-NOTICES.md 未提及 $f"
		done
		grep -q "Public-Domain" THIRD-PARTY-NOTICES.md &&
			ok "gdevhl12.c 的公共领域条款已单列" ||
			warn "gdevhl12.c 的公共领域条款未写明"
	else
		bad "THIRD-PARTY-NOTICES.md 缺失，无法核对 contrib 登记"
	fi
fi

# ---------------------------------------------------------------------------
say ""
if [ "$FAIL" -gt 0 ]; then
	say "结果：$FAIL 项 P0 问题，$WARN 项告警 —— 不得发布，先修 P0。"
	exit 1
fi
say "结果：无 P0 问题，$WARN 项告警。可以发布。"
exit 0
