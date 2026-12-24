#
# printserver-foo2 - the whole foo2zjs encoder family in one package.
#
# Every one of these tools answers the same question: "this printer has no
# page description language of its own, so which vendor-specific raster
# stream does its firmware expect?" Ghostscript renders the page to a 1-bit
# (pbmraw) or CMYK (bitcmyk) bitmap, the matching foo2xxx tool wraps it into
# the wire format, and the printer prints it.
#
# Vendored from foo2zjs (GPL-2.0-or-later, Rick Richardson) so the print
# server does not depend on a network fetch at build time. See src/ORIGIN.md
# for the exact upstream revision and the list of local modifications.
#
include $(TOPDIR)/rules.mk

PKG_NAME:=printserver-foo2
PKG_VERSION:=20201003
PKG_RELEASE:=3
PKG_LICENSE:=GPL-2.0-or-later
PKG_MAINTAINER:=Martis <martis@example.com>

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)-$(PKG_VERSION)

# Same reasoning as the old single-tool foo2xqx package: these encoders sit
# on the latency critical path of every print job and MIPS16 costs ~80 % more
# CPU in the JBIG coder (measured 3.0 s vs 1.6 s per A4 page at 600 dpi on an
# MT7621). -O2 is also measurably faster than the default -Os.
ifeq ($(findstring mips,$(ARCH)),mips)
  FOO2_TUNE:=-mno-mips16
endif
FOO2_OPT:=-O2

# Every tool shares the same JBIG arithmetic coder, so it is built once into
# a static archive and linked into all nine binaries.
FOO2_TOOLS:=foo2xqx foo2zjs foo2hp foo2qpdl foo2slx foo2lava foo2hbpl2 \
            foo2hiperc foo2oak

include $(INCLUDE_DIR)/package.mk

define Package/printserver-foo2
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=Raster encoders for host-based ("GDI") printers - foo2zjs family
  URL:=https://foo2zjs.rkkda.com/
  DEPENDS:=
  # Supersedes the single-tool foo2xqx package from earlier releases: the
  # binary is shipped at the same path, so the old package has to go away
  # rather than fight over /usr/bin/foo2xqx.
  PROVIDES:=foo2xqx
  REPLACES:=foo2xqx
  CONFLICTS:=foo2xqx
endef

define Package/printserver-foo2/description
  Host-based printers have no page description language: the host has to
  rasterise every page and wrap it in a vendor-specific stream. This package
  contains the complete foo2zjs encoder family, one tool per protocol:

    foo2xqx     HP XQX      LaserJet M1005/M1120/M1132/M1136, P1005-P2014, M1212nf
    foo2zjs     ZjStream    LaserJet 1000/1005/1018/1020/1022/P2035,
                            LaserJet Pro P1102/P1566/P1606dn/CP1025nw,
                            Minolta/KM magicolor 2200/2300/2430
    foo2hp      ZjStream    Color LaserJet 1600/2600n/CP1215
    foo2qpdl    QPDL        Samsung CLP-300..620, CLX-2160..3185,
                            Xerox Phaser 6110
    foo2slx     SLX         Lexmark C500
    foo2lava    LAVA        KM magicolor 1600W/1680/1690/2480/2490/2530DL,
                            Oki C110, Xerox Phaser 6115/6121
    foo2hbpl2   HBPL2       Dell 1355/C1765, Epson AcuLaser CX17NF/M1400,
                            Fuji Xerox DocuPrint CM205/CM215/M215/P205,
                            Xerox WorkCentre 3045/6015
    foo2hiperc  Hiperc      Oki C301..C5800, Olivetti d-Color P160W
    foo2oak     OAK         HP Color LaserJet 1500, Kyocera KM-1635/2035

  All of them read a PBM (P4/P5) or CMYK (bitcmyk) raster from stdin and
  write the printer's wire format to stdout.
endef

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

# NOTE: the commands are generated with $(foreach) rather than a shell "for"
# loop on purpose. OpenWrt expands a package's Build/Compile twice, so a
# "$$t" inside the recipe survives the first pass as "$t" and is then eaten by
# the second as a (undefined) make variable - the loop body ends up compiling
# ".c" with no output name. Generating the nine commands up front sidesteps
# that entirely.
FOO2_CC=$(TARGET_CC) $(TARGET_CFLAGS) $(FOO2_OPT) $(FOO2_TUNE)

define Build/Compile
	cd $(PKG_BUILD_DIR) && \
	$(FOO2_CC) -c jbig.c -o jbig.o && \
	$(FOO2_CC) -c jbig_ar.c -o jbig_ar.o && \
	$(TARGET_AR) rcs libjbig.a jbig.o jbig_ar.o && \
	$(foreach t,$(FOO2_TOOLS),$(FOO2_CC) -o $(t) $(t).c libjbig.a &&) \
	true
endef

define Package/printserver-foo2/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(foreach t,$(FOO2_TOOLS),$(INSTALL_BIN) $(PKG_BUILD_DIR)/$(t) $(1)/usr/bin/;)
	$(INSTALL_DIR) $(1)/usr/share/martis-print/doc
	$(INSTALL_DATA) ./src/ORIGIN.md $(1)/usr/share/martis-print/doc/foo2zjs-ORIGIN.md
endef

$(eval $(call BuildPackage,printserver-foo2))
