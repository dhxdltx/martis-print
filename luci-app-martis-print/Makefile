#
# LuCI application for the print server.
#
# The base language is English: luasrc/ contains no Chinese at all, and Chinese
# comes from po/zh_Hans/.  Building this package also auto-generates
# luci-i18n-martis-print-zh_Hans, which can be installed separately (or not).
#
# The directory key must be po/zh_Hans/, not po/zh-cn/: since LuCI 21.02 the
# locale is named zh_Hans, luci.i18n looks for
# /usr/lib/lua/luci/i18n/<pkg>.zh_Hans.lmo, and a po/zh-cn/ tree silently builds
# an lmo nobody ever loads -- the UI stays English with no error anywhere.
include $(TOPDIR)/rules.mk

PKG_NAME:=luci-app-martis-print
# luci.mk passes $(PKG_VERSION) straight through as the ipk VERSION and ignores
# PKG_RELEASE entirely (VERSION:=$(if $(PKG_VERSION),$(PKG_VERSION),$(PKG_SRC_VERSION))).
# With a bare "1.0.0" every rebuild claimed to be the same version: the file name
# never changed and opkg refused the upgrade ("already installed"), which forced
# --force-reinstall and once left an old status.htm on a device while the repo
# said otherwise. The release therefore lives inside PKG_VERSION.
PKG_VERSION:=1.0.0-10
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-or-later
PKG_MAINTAINER:=Martis <martis@example.com>

LUCI_TITLE:=LuCI app for Martis Print
# Package metadata stays English like the rest of the sources; the Chinese UI
# comes from luci-i18n-martis-print-zh_Hans, not from here.
LUCI_DESCRIPTION:=Status, consumable (toner / ink) display, service toggles \
	and an optional test scan for Martis Print
#
# Scanning is OPTIONAL and therefore not a dependency.
#
# This package used to pull in printscan and sane-backend-hpljm1005 so that the
# "test scan" button always worked.  That was wrong for two reasons:
#
#   1. sane-backend-hpljm1005 is the HP LaserJet M1005 backend and nothing else.
#      Depending on it installed a single-model SANE backend on every box -- a
#      Canon or Brother scanner owner got a useless package, and an M1136 owner
#      got the wrong one.
#   2. printscan drags in libsane (plus libjpeg/libpng for image handling).  A
#      print-only deployment -- the common case -- paid for all of it.
#
# The UI is written to degrade: without the helper the status page shows a
# short note and the scan block stays inert, and nothing else changes.  Users
# who want scanning install `printscan` plus the SANE backend that matches
# their scanner.  Keep it that way: do not re-add a backend here.
LUCI_DEPENDS:=+martis-print
LUCI_PKGARCH:=all

include $(TOPDIR)/feeds/luci/luci.mk

# CRLF is fatal here: LuCI's Lua template parser rejects it and the only hint is
#   Syntax error in .../status.htm:1: unfinished string near '"'
# which reads like a JS syntax error but is purely about the 0x0D bytes. That
# cost us one full debugging round (also noticed by the user as "首页 runtime
# error").
#
# DO NOT try to normalise it here. luci.mk runs `$(eval $(call BuildPackage,...))`
# at include time, so `$(Build/Compile)` is expanded into the build rule right
# there. Redefining `define Build/Compile` *after* the include looks correct and
# is silently ignored -- measured: a 527-line all-CRLF cbi model was rebuilt and
# came out with all 527 CRs intact. `Build/Prepare` / `Package/.../install` have
# the same problem.
#
# The gate therefore lives outside the build system:
#   sh scripts/check-eol.sh            # source tree + every built ipk
# Source files in this directory are kept LF by hand (.editorconfig would also
# do it, but the check must cover the *packaged* file, not just the source).

# call BuildPackage - OpenWrt buildroot signature
