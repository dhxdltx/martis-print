#!/bin/sh
#
# mkbundle-ipk.sh - 把多个 ipk 合并成一个 ipk（真·单文件安装包）
#
# 用途：把 martis-print + printserver-gs + airsane + printscan 合成一个
#       martis-print_<ver>_<arch>.ipk，用户 `opkg install` 一次装齐。
#
# 为什么用脚本合并而不是把四份源码塞进一个 OpenWrt Makefile：
#   gs 是 autoconf、airsane 是 cmake、另外两个是 handwritten makefile，
#   一个 Makefile 里跑三套构建系统既难维护又难验证；合并发生在**产物层**，
#   四个包各自仍按标准方式构建、可单独回归，合并逻辑独立、可测试、可回滚。
#
# 用法：
#   sh scripts/mkbundle-ipk.sh -o deploy-mipsel -n martis-print -v 1.1.0-1 \
#          --drop-dep foo2xqx --drop-dep sane-backend-hpljm1005 --with-docs \
#          martis-print_1.1.0-1_mipsel_24kc.ipk \
#          printserver-gs_10.05.1-4_mipsel_24kc.ipk \
#          airsane_2026-01-01-3_mipsel_24kc.ipk \
#          printscan_1.0.0-6_mipsel_24kc.ipk
#
#   # withoutgs 变体：同样的源码，只是不含 printserver-gs，并把 render 默认关掉
#   sh scripts/mkbundle-ipk.sh -o deploy-mipsel -n martis-print-nogs -v 1.1.0-1 \
#          --drop-dep foo2xqx --drop-dep sane-backend-hpljm1005 --with-docs \
#          --override martis-print/files/martis-print.config.nogs:./etc/config/martis-print \
#          martis-print_...,ipk airsane_...,ipk printscan_...,ipk
#
# 选项：
#   -o DIR            输出目录
#   -n NAME           新包名
#   -v VERSION        新包版本
#   --drop-dep PKG    从最终 Depends 里去掉 PKG（搬去别的模块的组件）
#   --add-dep PKG     往最终 Depends 里加 PKG（模块间依赖）
#   --add-conflicts P 声明顶替并移除 P（同时写进 Conflicts 与 Replaces）
#   --add-provides P  额外声明提供 P（仍会去掉与本包同名的项）
#   --override SRC:DST 用 SRC（相对仓库根或绝对路径）替换包内 DST
#   --desc TEXT       覆盖 Description 首行
#   --with-docs       附带 LICENSE / THIRD-PARTY-NOTICES / LICENSES
#
# 合并规则：
#   * data 树取并集，出现同名文件直接报错（不静默覆盖）
#   * Depends 取并集，去掉被合并的包名与 --drop-dep 指定的包名
#   * Provides/Conflicts/Replaces 填入被合并的包名，保证老的 4 个包能被替换
#   * Conffiles 取并集；postinst/prerm 取其中一份（四个包的都是
#     default_postinst 存根，$0 换成新包名后仍会启用包内所有 init 脚本）
#   * License 取并集，Installed-Size 重新计算
#
# 依赖：POSIX sh + GNU tar + GNU coreutils（在编译服务器或 Linux 上跑）
#
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT="."
NAME=""
VERSION=""
WITH_DOCS=0
DROPS=""
ADDS=""
ADDS_P=""
ADDS_C=""
OVERS=""
DESC_OVERRIDE=""
INPUTS=""

die() { printf '错误：%s\n' "$*" >&2; exit 1; }
say() { printf '%s\n' "$*"; }

while [ $# -gt 0 ]; do
	case "$1" in
	-o) OUT=$2; shift 2 ;;
	-n) NAME=$2; shift 2 ;;
	-v) VERSION=$2; shift 2 ;;
	--drop-dep) DROPS="$DROPS $2"; shift 2 ;;
	--add-dep) ADDS="$ADDS, $2"; shift 2 ;;
	--add-conflicts) ADDS_C="$ADDS_C, $2"; shift 2 ;;
	--add-provides) ADDS_P="$ADDS_P, $2"; shift 2 ;;
	--override) OVERS="$OVERS $2"; shift 2 ;;
	--desc) DESC_OVERRIDE=$2; shift 2 ;;
	--with-docs) WITH_DOCS=1; shift ;;
	-h|--help) sed -n '2,/^set -eu/p' "$0" | grep '^#' | sed 's/^# \{0,1\}//'; exit 0 ;;
	-*) die "未知选项 $1" ;;
	*) INPUTS="$INPUTS $1"; shift ;;
	esac
done

[ -n "$NAME" ] || die "必须用 -n 指定包名"
[ -n "$VERSION" ] || die "必须用 -v 指定版本"
[ -n "${INPUTS# }" ] || die "至少给一个输入 ipk"

ARCH=""
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

DATA="$TMP/root"
CTRL="$TMP/ctrl"
mkdir -p "$DATA" "$CTRL"

# ---------------------------------------------------------------------------
# 第一遍：解包、检查架构一致、收集 control 字段
# ---------------------------------------------------------------------------
MERGED_NAMES=""
LICENSES=""
CONFFILES=""
DEPENDS=""
SECTION=""
MAINTAINER=""
DESCRIPTION=""
DESCRIPTION=""
DATA_EPOCH=""

read_field() { # read_field <file> <Field>
	sed -n "s/^$2:[[:space:]]*//p" "$1" | head -1
}

# 把逗号/空格混排的包名列表规范成"一行一个、去空行、去掉与本包同名的项"
csv() {
	printf '%s\n' "$1" | tr ', ' '\n\n' |
		sed -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//' |
		{ grep -v '^$' || true; } | { grep -v "^$NAME\$" || true; } | sort -u
}

add_unique() { # add_unique <var-name> <values-csv> <exclude-csv>
	_var=$1
	_new=$2
	_excl=$3
	printf '%s' "$_new" | tr ',' '\n' | while IFS= read -r item; do
		item=$(printf '%s' "$item" | sed -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//')
		[ -n "$item" ] || continue
		# 去掉版本约束 "(>= 1.0)"，只留包名
		pkg=$(printf '%s' "$item" | sed 's/[[:space:]].*$//')
		skip=0
		for e in $_excl; do
			[ "$pkg" = "$e" ] && skip=1
		done
		[ "$skip" = 1 ] && continue
		printf '%s\n' "$pkg"
	done
}

n=0
for ipk in $INPUTS; do	[ -f "$ipk" ] || die "找不到 $ipk"
	n=$((n + 1))
	d="$TMP/p$n"
	mkdir -p "$d"
	# OpenWrt 23.05+ 的 ipk 是 gzip 压缩的 tar（内含 debian-binary /
	# data.tar.gz / control.tar.gz），不是老的 ar 归档，两种都试一下
	if tar -tzf "$ipk" >/dev/null 2>&1; then
		tar -xzf "$ipk" -C "$d"
	else
		( cd "$d" && ar x "$ipk" ) || die "$ipk 既不是 tar.gz 也不是 ar 归档"
	fi
	[ -f "$d/control.tar.gz" ] || die "$ipk 里没有 control.tar.gz"
	[ -f "$d/data.tar.gz" ] || die "$ipk 里没有 data.tar.gz"

	mkdir -p "$d/ctrl" "$d/root"
	tar -xzf "$d/control.tar.gz" -C "$d/ctrl"
	tar -xzf "$d/data.tar.gz" -C "$d/root"

	c="$d/ctrl/control"
	[ -f "$c" ] || die "$ipk 的 control 文件缺失"

	pkg=$(read_field "$c" Package)
	arch=$(read_field "$c" Architecture)
	[ -n "$pkg" ] || die "$ipk 的 control 里没有 Package"

	if [ -z "$ARCH" ]; then
		ARCH=$arch
	elif [ "$ARCH" != "$arch" ]; then
		die "架构不一致：$pkg 是 $arch，前面的是 $ARCH"
	fi

	MERGED_NAMES="$MERGED_NAMES $pkg"
	LICENSES=$(printf '%s %s' "$LICENSES" "$(read_field "$c" License)")
	DEPENDS=$(printf '%s, %s' "$DEPENDS" "$(read_field "$c" Depends)")
	[ -n "$SECTION" ] || SECTION=$(read_field "$c" Section)
	[ -n "$MAINTAINER" ] || MAINTAINER=$(read_field "$c" Maintainer)
	# Description 按包各存一份，最后取"与 -n 同名"的那个（它才是主包）
	sed -n '/^Description:/,$p' "$c" >"$TMP/desc.$pkg"
	[ -n "$DATA_EPOCH" ] || DATA_EPOCH=$(read_field "$c" SourceDateEpoch)

	if [ -f "$d/ctrl/conffiles" ]; then
		CONFFILES="$CONFFILES $(tr '\n' ' ' <"$d/ctrl/conffiles")"
	fi

	# ---- 合并 data 树，撞名即报错 ----
	( cd "$d/root" && find . -mindepth 1 \( -type f -o -type l \) -print ) |
	while IFS= read -r rel; do
		if [ -e "$DATA/$rel" ] || [ -L "$DATA/$rel" ]; then
			printf '%s\n' "COLLISION $rel" >>"$TMP/collisions"
		fi
	done
	if [ -f "$TMP/collisions" ]; then
		printf '文件冲突（%s 与已有包重复）：\n' "$pkg" >&2
		sed 's/^COLLISION /  /' "$TMP/collisions" >&2
		die "拒绝合并，避免静默覆盖"
	fi

	# 保留权限/时间戳/符号链接
	( cd "$d/root" && tar -cf - . ) | ( cd "$DATA" && tar -xpf - )
	say "  合并 $pkg ($arch)"
done

# ---------------------------------------------------------------------------
# 附加文档：许可证全文 + 第三方声明（GPL 合规要求随二进制提供）
# ---------------------------------------------------------------------------
if [ "$WITH_DOCS" = 1 ]; then
	docdir="$DATA/usr/share/martis-print/doc"
	mkdir -p "$docdir/LICENSES"
	for f in LICENSE THIRD-PARTY-NOTICES.md; do
		[ -f "$ROOT/$f" ] || die "缺少 $f"
		cp "$ROOT/$f" "$docdir/"
	done
	for f in "$ROOT"/LICENSES/*.txt; do
		[ -f "$f" ] && cp "$f" "$docdir/LICENSES/"
	done
	say "  附加 /usr/share/martis-print/doc（LICENSE + 第三方声明 + 许可证全文）"
fi

# ---------------------------------------------------------------------------
# 文件覆盖：变体之间唯一的实质差别常常只是默认配置
# （withoutgs 版 = 同样的二进制 + render '0' 的 /etc/config/martis-print）
# ---------------------------------------------------------------------------
if [ -n "${OVERS# }" ]; then
	for spec in $OVERS; do
		case "$spec" in
		*:*) : ;;
		*) die "--override 需要 SRC:DST 形式，收到 $spec" ;;
		esac
		osrc=${spec%%:*}
		odst=${spec#*:}
		if [ -f "$osrc" ]; then
			:
		elif [ -f "$ROOT/$osrc" ]; then
			osrc="$ROOT/$osrc"
		else
			die "--override 的源文件不存在：$osrc"
		fi
		omode=0644
		if [ -e "$DATA/$odst" ]; then
			omode=$(stat -c %a "$DATA/$odst" 2>/dev/null || echo 0644)
			say "  覆盖 /${odst#./}（原文件来自被合并的包）"
		else
			say "  新增 /${odst#./}（$(basename "$osrc")）"
		fi
		mkdir -p "$DATA/$(dirname "$odst")"
		cp "$osrc" "$DATA/$odst"
		chmod "$omode" "$DATA/$odst"
	done
fi

# ---------------------------------------------------------------------------
# 组装 control
# ---------------------------------------------------------------------------
EXCL="$MERGED_NAMES $DROPS"
[ -n "$ADDS" ] && DEPENDS="$DEPENDS $ADDS"
FINAL_DEPS=$(add_unique Depends "$DEPENDS" "$EXCL" | sort -u | grep -v '^libc$' | paste -sd, - | sed 's/,/, /g')
if [ -n "$FINAL_DEPS" ]; then
	FINAL_DEPS="libc, $FINAL_DEPS"
else
	FINAL_DEPS="libc"
fi

FINAL_LIC=$(printf '%s\n' $LICENSES | sort -u | paste -sd' ' -)
FINAL_CONF=$(printf '%s\n' $CONFFILES | sort -u | grep -v '^$' | paste -sd' ' -)
# Provides 里去掉与本包同名的项；Conflicts/Replaces 在 Provides 之上再加 --add-conflicts
PROVIDES=$( { csv "$MERGED_NAMES"; csv "$ADDS_P"; } | paste -sd, - | sed 's/,/, /g')
CONFLICTS=$( { csv "$PROVIDES"; csv "$ADDS_C"; } | paste -sd, - | sed 's/,/, /g')

# 主包描述 = 与 -n 同名的那个包的 Description；找不到才退回第一个
if [ -s "$TMP/desc.$NAME" ]; then
	DESCRIPTION=$(cat "$TMP/desc.$NAME")
else
	first=$(ls "$TMP"/desc.* 2>/dev/null | head -1)
	[ -n "$first" ] && DESCRIPTION=$(cat "$first")
	[ -n "$DESCRIPTION" ] || DESCRIPTION="Description: Martis Print bundle"
fi
[ -n "$DESC_OVERRIDE" ] && DESCRIPTION="Description: $DESC_OVERRIDE"

SIZE_KB=$(du -sk "$DATA" | cut -f1)

{
	printf 'Package: %s\n' "$NAME"
	printf 'Version: %s\n' "$VERSION"
	printf 'Depends: %s\n' "$FINAL_DEPS"
	[ -n "$PROVIDES" ] && printf 'Provides: %s\n' "$PROVIDES"
	[ -n "$CONFLICTS" ] && printf 'Conflicts: %s\n' "$CONFLICTS"
	[ -n "$CONFLICTS" ] && printf 'Replaces: %s\n' "$CONFLICTS"
	printf 'Source: feeds/base/printserver-feed/%s\n' "$NAME"
	printf 'SourceName: %s\n' "$NAME"
	printf 'License: %s\n' "$FINAL_LIC"
	printf 'Section: %s\n' "${SECTION:-net}"
	[ -n "$DATA_EPOCH" ] && printf 'SourceDateEpoch: %s\n' "$DATA_EPOCH"
	printf 'Maintainer: %s\n' "${MAINTAINER:-Martis <martis@example.com>}"
	printf 'Architecture: %s\n' "$ARCH"
	printf 'Installed-Size: %s\n' "$SIZE_KB"
	printf '%s\n' "$DESCRIPTION"
} >"$CTRL/control"

[ -n "$FINAL_CONF" ] && printf '%s\n' $FINAL_CONF >"$CTRL/conffiles"

# postinst / prerm：四个包用的都是 OpenWrt 的 default_postinst 存根，
# $0 会变成新包名，default_postinst 遍历新包的 .list，因此包内**两个**
# init 脚本（martis-print、airsaned）都会被 enable —— 与分开安装行为一致。
for s in preinst postinst prerm postrm; do
	# 从第一个带该脚本的输入包里取一份
	i=1
	while [ $i -le $n ]; do
		if [ -f "$TMP/p$i/ctrl/$s" ]; then
			cp "$TMP/p$i/ctrl/$s" "$CTRL/$s"
			chmod 0755 "$CTRL/$s"
			break
		fi
		i=$((i + 1))
	done
done

# ---------------------------------------------------------------------------
# 重新打包
# ---------------------------------------------------------------------------
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
EPOCH=${SOURCE_DATE_EPOCH:-${DATA_EPOCH:-0}}

TAROPTS="--sort=name --owner=0 --group=0 --numeric-owner"
[ "$EPOCH" != "0" ] && TAROPTS="$TAROPTS --mtime=@$EPOCH"

( cd "$DATA" && tar $TAROPTS -czf "$TMP/data.tar.gz" . )
( cd "$CTRL" && tar $TAROPTS -czf "$TMP/control.tar.gz" . )
printf '2.0\n' >"$TMP/debian-binary"

TARGET="$OUT/${NAME}_${VERSION}_${ARCH}.ipk"
( cd "$TMP" && tar $TAROPTS -czf "$TARGET" ./debian-binary ./data.tar.gz ./control.tar.gz )

say ""
say "产出：$TARGET"
say "大小：$(wc -c <"$TARGET" | tr -d ' ') 字节，安装后约 ${SIZE_KB} KB"
say "依赖：$FINAL_DEPS"
say "许可：$FINAL_LIC"
[ -n "$PROVIDES" ] && say "提供：$PROVIDES"
[ -n "$CONFLICTS" ] && say "顶替：$CONFLICTS"
