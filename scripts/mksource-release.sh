#!/bin/sh
#
# mksource-release.sh - 生成"完整对应源码"发布包
#
# GPL-2.0 §3 / GPL-3.0 §6 / AGPL-3.0 §6 要求：随二进制提供"对应源码"。
# 本脚本把 ①本 feed 的全部源码（含 vendored 的上游树与我们的补丁）
# ②构建时下载的上游 tarball（gs、AirSane）③校验和 ④书面提供声明
# 打成一个 tarball，供 GitHub Release 与随货介质使用。
#
# 用法：
#   sh scripts/mksource-release.sh [版本号] [输出目录]
#   DL_DIR=/path/to/dl sh scripts/mksource-release.sh   # 复用已有下载缓存
#
# 例：
#   sh scripts/mksource-release.sh 1.1.0-1 dist
#
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
VERSION=${1:-$(date +%Y%m%d)}
OUT=${2:-dist}
NAME="martis-print-$VERSION-source"
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

cd "$ROOT" || exit 1
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
STAGE="$WORK/$NAME"
mkdir -p "$STAGE/upstream"

printf '==> 复制本 feed 源码到 %s\n' "$STAGE"
# 排除构建产物、二进制、测试残留；保留所有 src/、files/、patches/、Makefile
tar -cf - \
	--exclude='.git' \
	--exclude='.workbuddy' \
	--exclude='*.ipk' \
	--exclude='*.apk' \
	--exclude='*.o' \
	--exclude='*.so' \
	--exclude='deploy-*' \
	--exclude='dist' \
	--exclude='bench' \
	--exclude='mcp-ssh-bridge' \
	--exclude='preview-status.html' \
	--exclude='*.png' \
	. | tar -C "$STAGE" -xf -

# ---------------------------------------------------------------------------
# 从 Makefile 里摘出上游 tarball 的 文件名 / URL / SHA256，避免硬编码后走样
# ---------------------------------------------------------------------------
field() { # field <makefile> <VAR>
	sed -n "s/^[[:space:]]*$2[[:space:]]*:*=[[:space:]]*//p" "$1" | head -1
}

# PKG_SOURCE 里常见 ghostscript-$(PKG_VERSION).tar.gz 这种写法，
# 直接取出来是字面量，必须把 $(PKG_VERSION) 展开成真实版本号。
expand() { # expand <text> <version>
	printf '%s' "$1" | sed "s/\$(PKG_VERSION)/$2/g"
}

fetch() { # fetch <makefile> <描述>
	mk=$1
	desc=$2
	# 源码发布包里缺了某个上游源码，就等于没有履行 AGPL/GPL 的源码义务，
	# 宁可让发布失败，也不要打出一个"看起来完整"的包。
	[ -f "$mk" ] || {
		printf '    [错误] 找不到 %s（%s 的打包规则）—— 拒绝生成不完整的源码包\n' \
			"$mk" "$desc" >&2
		exit 1
	}
	mver=$(field "$mk" PKG_VERSION)
	file=$(expand "$(field "$mk" PKG_SOURCE)" "$mver")
	url=$(expand "$(field "$mk" PKG_SOURCE_URL)" "$mver")
	hash=$(expand "$(field "$mk" PKG_HASH)" "$mver")

	if [ -z "$file" ] || [ -z "$url" ] || [ -z "$hash" ]; then
		printf '    [跳过] %s: Makefile 里没有 PKG_SOURCE/PKG_SOURCE_URL/PKG_HASH\n' "$desc"
		return 0
	fi

	dst="$STAGE/upstream/$file"
	if [ ! -s "$dst" ]; then
		if [ -n "${DL_DIR:-}" ] && [ -s "$DL_DIR/$file" ]; then
			printf '    [复制] %s <- %s\n' "$desc" "$DL_DIR/$file"
			cp "$DL_DIR/$file" "$dst"
		else
			printf '    [下载] %s <- %s\n' "$desc" "$url/$file"
			if command -v curl >/dev/null 2>&1; then
				curl -fsSL --retry 3 --max-time 600 -o "$dst" "$url/$file"
			else
				wget -q -O "$dst" "$url/$file"
			fi
		fi
	fi

	got=$(sha256sum "$dst" | cut -d' ' -f1)
	if [ "$got" = "$hash" ]; then
		printf '    [校验] %s sha256 匹配\n' "$desc"
	else
		printf '    [错误] %s sha256 不匹配\n      期望 %s\n      实际 %s\n' \
			"$desc" "$hash" "$got" >&2
		exit 1
	fi
	printf '%s  %s\n' "$got" "$file" >>"$STAGE/upstream/SHA256SUMS"
}

printf '==> 收集构建时下载的上游源码\n'
fetch printserver-gs/Makefile "Ghostscript"
fetch airsane/Makefile       "AirSane"

# ---------------------------------------------------------------------------
# 书面提供声明
# ---------------------------------------------------------------------------
cat >"$STAGE/SOURCE-OFFER.txt" <<EOF
Martis Print $VERSION — 对应源码（Corresponding Source）
生成时间：$(date -u '+%Y-%m-%d %H:%M:%S UTC')
生成主机：$(uname -srm)

本包内容
--------
1. 本 feed 的全部源码：martis-print / printscan / foo2xqx /
   sane-backend-hpljm1005 / luci-app-martis-print / airsane 的打包规则，
   以及全部 Makefile、init 脚本、UCI 默认配置、LuCI 的 Lua/HTM 与翻译。
2. upstream/ 下是构建时按固定 SHA256 下载的上游源码压缩包
   （Ghostscript、AirSane），与 CIP 里 PKG_SOURCE / PKG_HASH 完全一致。
3. upstream/SHA256SUMS 是上面各压缩包的校验和。

vendored 的第三方源码（foo2zjs 的 foo2xqx 与 JBIG-KIT、sane-backends 的
hpljm1005 后端）已直接包含在对应包目录的 src/ 下，未作删改（除
THIRD-PARTY-NOTICES.md §3 列出的 foo2xqx 增量开关外）。

构建方法
--------
见 README.md「从源码构建」一节。要点：OpenWrt 23.05.5 SDK（或 24.10），
把本目录作为 feed 放进 package/ 后

    make package/printserver-feed/martis-print/compile
    make package/printserver-feed/martis-print-drivers/compile
    make package/printserver-feed/luci-app-martis-print/compile

许可证
------
本 feed 自有代码：GPL-2.0-or-later（LICENSES/GPL-2.0.txt）
Ghostscript：AGPL-3.0-or-later（LICENSES/AGPL-3.0.txt）
AirSane：GPL-3.0-or-later（LICENSES/GPL-3.0.txt）
详见 LICENSE 与 THIRD-PARTY-NOTICES.md。

书面提供（Written Offer）
------------------------
若你收到的是本软件的**二进制**（.ipk / .apk / 预装固件的设备）而未同时收到
本源码包，可向下列地址索取，有效期自交付之日起三年：

    <在此填写维护者邮箱，与 PKG_MAINTAINER 保持一致>

我们会在收到请求后以你选择的方式（网络下载链接或只读介质）提供本包，
收取的费用不超过实际执行该分发的成本。
EOF

# ---------------------------------------------------------------------------
printf '==> 打包\n'
tar -czf "$OUT/$NAME.tar.gz" -C "$WORK" "$NAME"
(cd "$OUT" && sha256sum "$NAME.tar.gz" >"$NAME.tar.gz.sha256")

SIZE=$(wc -c <"$OUT/$NAME.tar.gz" | tr -d ' ')
printf '\n完成：%s/%s.tar.gz（%s 字节）\n' "$OUT" "$NAME" "$SIZE"
printf '校验：%s\n' "$(cat "$OUT/$NAME.tar.gz.sha256")"
printf '\n记得：把上面的书面提供邮箱填进 SOURCE-OFFER.txt 并重新打包。\n'
