#!/bin/sh
#
# mkrelease.sh - 一条命令产出三个模块的发布产物
#
# 输入是各组件编译好的 ipk（通常来自 OpenWrt SDK 的 bin/packages/<arch>/base），
# 输出是三模块 + 校验和 + 源码包：
#
#   martis-print_<ver>_<arch>.ipk             模块 A 主程序（合并 4 个组件）
#   martis-print-drivers_<ver>_<arch>.ipk     模块 B 打印机支持（合并 2 个组件）
#   luci-app-martis-print_<ver>_all.ipk       模块 C 界面（英文）
#   luci-i18n-martis-print-<lang>_*_all.ipk   模块 C 语言包（独立分发）
#   SHA256SUMS
#   martis-print-<ver>-source.tar.gz          源码包（GPL/AGPL 要求）
#
# 用法：
#   sh scripts/mkrelease.sh --arch mipsel_24kc --ipk-dir deploy-mipsel --out dist \
#                           --main-version 1.1.0-1 --driver-version 1.0.0-1
#
# 说明：模块 = 一个"交付单元"，不等于一个 ipk 文件。模块 C 故意保持两个 ipk，
# 因为语言包必须能脱离界面包单独升级/增补（第三方加语种不用碰界面包）。
#
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
ARCH=""
SRC=""
OUT=""
MAIN_VER=""
DRV_VER=""
WITH_SOURCE=1

die() { printf '错误：%s\n' "$*" >&2; exit 1; }
say() { printf '%s\n' "$*"; }

while [ $# -gt 0 ]; do
	case "$1" in
	--arch) ARCH=$2; shift 2 ;;
	--ipk-dir) SRC=$2; shift 2 ;;
	--out) OUT=$2; shift 2 ;;
	--main-version) MAIN_VER=$2; shift 2 ;;
	--driver-version) DRV_VER=$2; shift 2 ;;
	--no-source) WITH_SOURCE=0; shift ;;
	-h|--help) sed -n '2,25p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
	*) die "未知参数 $1" ;;
	esac
done

[ -n "$ARCH" ] || die "必须给 --arch（如 mipsel_24kc）"
[ -n "$SRC" ] || die "必须给 --ipk-dir"
[ -n "$OUT" ] || die "必须给 --out"
[ -n "$MAIN_VER" ] || die "必须给 --main-version"
[ -n "$DRV_VER" ] || die "必须给 --driver-version"
[ -d "$SRC" ] || die "找不到目录 $SRC"

mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
SRC=$(cd "$SRC" && pwd)

# 精确取一个组件 ipk；0 个或多个都算错（多个说明版本控制出了问题）
pick() { # pick <包名前缀> [架构后缀，默认 $ARCH]
	suf=${2:-$ARCH}
	set +e
	hits=$(ls "$SRC/$1"_*_"$suf".ipk 2>/dev/null)
	rc=$?
	set -e
	cnt=$(printf '%s\n' "$hits" | grep -c '\.ipk$' || true)
	if [ "$cnt" -eq 0 ]; then
		die "在 $SRC 里找不到 $1 * $suf 的 ipk"
	elif [ "$cnt" -gt 1 ]; then
		printf '候选：\n%s\n' "$hits" >&2
		die "$1 有 $cnt 个候选 ipk，请先清掉旧版本"
	fi
	printf '%s\n' "$hits"
}

say "==> 定位组件 ipk"
PS=$(pick martis-print)
GS=$(pick printserver-gs)
AS=$(pick airsane)
SC=$(pick printscan)
F2=$(pick foo2xqx)
SB=$(pick sane-backend-hpljm1005)
LU=$(pick luci-app-martis-print all)
I18N=$(ls "$SRC"/luci-i18n-martis-print-*_all.ipk 2>/dev/null | head -20 || true)
for f in "$PS" "$GS" "$AS" "$SC" "$F2" "$SB" "$LU"; do
	say "    $(basename "$f")"
done
[ -n "$I18N" ] && for f in $I18N; do say "    $(basename "$f")"; done

# ---------------------------------------------------------------------------
say ""
say "==> 模块 A：主程序（martis-print + gs + airsane + printscan）"
sh "$ROOT/scripts/mkbundle-ipk.sh" -o "$OUT" -n martis-print -v "$MAIN_VER" \
	--drop-dep foo2xqx --drop-dep sane-backend-hpljm1005 --with-docs \
	"$PS" "$GS" "$AS" "$SC"

# ---------------------------------------------------------------------------
say ""
say "==> 模块 B：打印机支持（foo2xqx + sane-hpljm1005）"
# 驱动依赖框架而不是反过来：主包对任何打印机都有用，不该被 HP 驱动绑住；
# 装驱动时自动带上主包，用户体验相同。
sh "$ROOT/scripts/mkbundle-ipk.sh" -o "$OUT" -n martis-print-drivers -v "$DRV_VER" \
	--add-dep martis-print \
	"$F2" "$SB"

# ---------------------------------------------------------------------------
say ""
say "==> 模块 C：界面（英文界面 + 独立语言包）"
cp "$LU" "$OUT/"
[ -n "$I18N" ] && for f in $I18N; do cp "$f" "$OUT/"; done
say "    $(basename "$LU")"
[ -n "$I18N" ] && for f in $I18N; do say "    $(basename "$f")"; done

# ---------------------------------------------------------------------------
say ""
say "==> 校验和"
( cd "$OUT" && rm -f SHA256SUMS && sha256sum ./*.ipk >SHA256SUMS )
cat "$OUT/SHA256SUMS" | sed 's/^/    /'

# ---------------------------------------------------------------------------
if [ "$WITH_SOURCE" = 1 ]; then
	say ""
	say "==> 源码包（GPL §3 / AGPL §6）"
	sh "$ROOT/scripts/mksource-release.sh" "$MAIN_VER" "$OUT" | sed 's/^/    /'
fi

# ---------------------------------------------------------------------------
say ""
say "================ 三模块产物 ================"
printf '%-46s %10s\n' "文件" "字节"
total=0
for f in "$OUT"/*.ipk "$OUT"/*.tar.gz; do
	[ -f "$f" ] || continue
	sz=$(wc -c <"$f" | tr -d ' ')
	total=$((total + sz))
	printf '%-46s %10s\n' "$(basename "$f")" "$sz"
done
printf '%-46s %10s\n' "合计" "$total"
