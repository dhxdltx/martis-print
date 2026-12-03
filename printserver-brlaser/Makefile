#
# printserver-brlaser - Brother host-based (HBP/GDI) mono lasers.
#
# The HL-2140 / HL-2240 / HL-2260 family has no page description language the
# way a PCL5e or PCL XL printer does.  The HL-2260 datasheet lists its
# "emulation language" as GDI outright, and the other two report
#
#     MFG:Brother;CMD:PJL,HBP;MDL:HL-2140 series;CLS:PRINTER;
#
# i.e. Host Based Printing: the host rasterises the page and wraps it in
# Brother's own stream (PJL envelope + PCL raster mode 1030).  The only open
# implementation is brlaser.
#
# brlaser is a CUPS filter, but unlike SpliX it does not touch libcups beyond
# reading the raster: the encoder proper (line.cc / block.h / job.cc) operates
# on one scanline at a time.  So instead of shipping a CUPS compatibility
# layer we replace the 200-line main() with src/brlaser-pbm.cc, which reads
# the PBM that Ghostscript already produces.  Upstream code is vendored
# verbatim -- see src/ORIGIN.md.
#
#   Ghostscript (pbmraw) -> rastertobrlaser -> PJL + PCL 1030 raster
#
# Vendored from https://github.com/pdewacht/brlaser (GPL-2.0-or-later) at
# commit 2a49e32 (2023-02-21, still master's HEAD as of 2026-10-29).
# Upstream is C++, hence libstdcpp.
#
include $(TOPDIR)/rules.mk

PKG_NAME:=printserver-brlaser
PKG_VERSION:=20230221
PKG_RELEASE:=2
PKG_LICENSE:=GPL-2.0-or-later
PKG_LICENSE_FILES:=COPYING
PKG_MAINTAINER:=Martis <martis@example.com>

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)-$(PKG_VERSION)

# Same reasoning as the other raster encoders: this runs once per page, and
# MIPS16 costs roughly 80 % more CPU in the inner loops on an MT7621
# (measured on foo2: 3.0 s vs 1.6 s per A4 page).  The switch below is
# OpenWrt's own; include/package.mk appends -mips16 unless it is suppressed.
PKG_BUILD_FLAGS:=no-mips16

include $(INCLUDE_DIR)/package.mk

define Package/printserver-brlaser
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=Brother HBP/GDI raster encoder (HL-2140/2240/2260 and siblings)
  URL:=https://github.com/pdewacht/brlaser
  # brlaser is C++.
  DEPENDS:=+libstdcpp
endef

define Package/printserver-brlaser/description
  Encoder for Brother's host-based mono lasers, i.e. the models whose device
  ID says "CMD:PJL,HBP" and which have no PCL/PostScript interpreter in the
  firmware at all.  Ghostscript rasterises the page, this program wraps it in
  Brother's PJL + PCL mode-1030 stream.

  Confirmed by the device ID and by brlaser's own supported-model list:

    HL-2140 series   HL-2220   HL-2230   HL-2240D series
    HL-2250DN series HL-2260   HL-2270DW series   HL-2280DW

  The HL-2270DW and its siblings also speak PCL XL, so they stay on the
  'pcl6' type: this encoder is for the machines that have nothing else.

  Do not confuse this with the 'hbpl2' type.  "HBP" here is Brother Host
  Based Printing; hbpl2 is the Zebra-engine format used by Dell, Xerox and
  Oki, and feeding one to the other prints nothing at all.

  Vendored from brlaser (GPL-2.0-or-later) with the CUPS input side replaced
  by a PBM reader; the encoder, band assembler and PJL envelope are upstream
  code verbatim (see /usr/share/martis-print/doc/brlaser-ORIGIN.md).
endef

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

# -O2 over the default -Os: this is the hot loop of the whole raster path,
# and the encoder is small enough that size does not matter.
BLASER_CXX=$(TARGET_CXX) $(TARGET_CXXFLAGS) -O2

define Build/Compile
	cd $(PKG_BUILD_DIR) && \
	$(BLASER_CXX) -o rastertobrlaser brlaser-pbm.cc line.cc job.cc
endef

define Package/printserver-brlaser/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/rastertobrlaser $(1)/usr/bin/
	$(INSTALL_DIR) $(1)/usr/share/martis-print/doc
	$(INSTALL_DATA) ./src/ORIGIN.md $(1)/usr/share/martis-print/doc/brlaser-ORIGIN.md
endef

$(eval $(call BuildPackage,printserver-brlaser))
