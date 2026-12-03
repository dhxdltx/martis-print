#
# foo2xqx - XQX wire-protocol encoder for host-based HP LaserJets.
#
# Vendored from foo2zjs (GPL-2.0, Rick Richardson) so the print server does not
# depend on a network fetch at build time. Only the foo2xqx tool is built: it
# converts a PBM (P4/P5) page produced by Ghostscript into the XQX raster stream
# understood by printers such as the HP LaserJet M1005 MFP, P1005, P1006, P1007,
# P1008, P1505 and P2014.
#
include $(TOPDIR)/rules.mk

PKG_NAME:=foo2xqx
PKG_VERSION:=20201003
PKG_RELEASE:=2
PKG_LICENSE:=GPL-2.0-or-later
PKG_MAINTAINER:=Martis <martis@example.com>

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)-$(PKG_VERSION)

# The JBIG arithmetic coder in jbig.c is by far the hottest code of the whole
# print pipeline: on an MT7621 it needs ~1.6 s per A4 page at 600 dpi, i.e.
# more than twice the time Ghostscript spends rendering that page.
#
#  * OpenWrt builds MIPS packages with -mips16 (code size), which costs ~80 %
#    more CPU here (measured: 3.0 s/page vs 1.6 s/page). This tool is on the
#    latency critical path of every print job, so opt out of MIPS16.
#  * -O2 is measurably faster than the default -Os (1.65 s vs 1.76 s/page);
#    the binary grows by ~5 KB, which is irrelevant for a single tool.
ifeq ($(findstring mips,$(ARCH)),mips)
  FOO2XQX_TUNE:=-mno-mips16
endif
FOO2XQX_OPT:=-O2

include $(INCLUDE_DIR)/package.mk

define Package/foo2xqx
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=XQX raster encoder for HP LaserJet M1005 / P1005-P2014
  URL:=https://foo2zjs.rkkda.com/
  DEPENDS:=
endef

define Package/foo2xqx/description
  foo2xqx converts a PBM raster page into the XQX wire protocol used by
  host-based ("GDI"/winprinter) HP LaserJets such as the LaserJet M1005 MFP.
  Those printers cannot print plain PCL or text: every page has to be
  rasterised on the host first. Pair it with Ghostscript (gs -sDEVICE=pbmraw)
  to turn PostScript/PDF into PBM, then feed the result to foo2xqx.
endef

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CFLAGS) $(FOO2XQX_OPT) $(FOO2XQX_TUNE) \
		-o $(PKG_BUILD_DIR)/foo2xqx \
		$(PKG_BUILD_DIR)/foo2xqx.c \
		$(PKG_BUILD_DIR)/jbig.c \
		$(PKG_BUILD_DIR)/jbig_ar.c
endef

define Package/foo2xqx/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/foo2xqx $(1)/usr/bin/
endef

$(eval $(call BuildPackage,foo2xqx))
