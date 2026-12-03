#
# printserver-spl - SPL / QPDL support for Samsung and Xerox host-based models.
#
# foo2zjs does not cover these printers.  The CLP-300 family speaks QPDL in
# the dialect foo2qpdl implements, but the SCX-4200/4x21S/4500 line speaks
# "SPL" (Samsung Printer Language), which is a different beast: banded, with
# its own header bytes and its own compression algorithms.  The only open
# implementation is SpliX.
#
# SpliX is a CUPS filter, not a Ghostscript device: it reads a CUPS raster
# job.  So this package ships three things:
#
#   rastertoqpdl   SpliX, vendored; exactly one line differs from upstream
#                  and it is applied at build time by files/patches/
#                  (algo0x0e.cpp wrote its 0xFF padding into the input bitmap)
#   pbm2raster     our bridge: Ghostscript's P4 output -> CUPS raster
#   *.ppd          the per-model dialect (BandSize, QPDLVersion, header
#                  bytes, PJL wrappers, compression algorithm)
#
# The CUPS dependency is replaced by src/compat, which implements the 13
# libcups entry points SpliX actually calls (PPD reader + raster reader).
# That saves ~700 KB of libcups plus libpng, and it was verified to produce
# byte-identical output to the real thing on all 234 upstream PPDs --
# see bench/spl_verify.sh.
#
# Vendored from https://github.com/OpenPrinting/splix (GPL-2.0 *only*: every
# source file says "version 2 of the License" with no "or any later version"
# clause, so GPLv2 §9 gives us no upgrade option) at commit 7a80218
# (2026-08-19).  See src/ORIGIN.md.
#
include $(TOPDIR)/rules.mk

PKG_NAME:=printserver-spl
PKG_VERSION:=2.0.2
PKG_RELEASE:=7
# Upstream pins the whole binary to v2, so the package cannot be declared
# -or-later even though our own additions (pbm2raster.c, src/compat) are.
# Consequence: this package must never be linked into the same executable as
# GPLv3+/AGPL code -- it only ever talks to gs over a pipe.
PKG_LICENSE:=GPL-2.0-only
PKG_MAINTAINER:=Martis <martis@example.com>

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)-$(PKG_VERSION)

# The QPDL band encoders are the hot path; MIPS16 costs roughly 80 % more
# CPU in the arithmetic coders (same measurement as the foo2 package: 3.0 s
# vs 1.6 s per A4 page at 600 dpi on an MT7621), and -O2 beats -Os.
ifeq ($(findstring mips,$(ARCH)),mips)
  SPL_TUNE:=-mno-mips16
endif
SPL_OPT:=-O2

include $(INCLUDE_DIR)/package.mk

define Package/printserver-spl
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=SPL/QPDL encoder for Samsung, Xerox and Dell host-based printers
  URL:=https://github.com/OpenPrinting/splix
  # SpliX is C++, so the C++ runtime comes along.  Note there is no
  # libcups dependency on purpose: src/compat provides the slice SpliX
  # needs, which keeps the install ~700 KB smaller.
  DEPENDS:=+libstdcpp
endef

define Package/printserver-spl/description
  Host-based printers have no page description language of their own; the
  host has to rasterise every page and wrap it in the vendor's stream.
  foo2zjs covers most of them, but Samsung's mono lasers and a few Xerox,
  Dell and Lexmark models use SPL instead of QPDL.  This package is SpliX,
  the only open implementation of SPL, plus the glue that lets it run
  behind Ghostscript:

    Ghostscript (pbmraw) -> pbm2raster -> CUPS raster -> rastertoqpdl -> SPL

  Supported out of the box (PPDs installed under /usr/share/martis-print/spl):

    scx4521f.ppd   Samsung SCX-4x21S series -- SCX-4321, SCX-4521HS/NS,
                   SCX-4521F.  QPDL v1, band 128, header <0><2><1>,
                   compression 0x0D.
    scx4216f.ppd   Samsung SCX-4216F
    scx4200.ppd    Samsung SCX-4200
    scx4500.ppd    Samsung SCX-4500

  Any other model SpliX supports works too: drop its PPD from the upstream
  ppd/ directory into /usr/share/martis-print/spl and select it.  The
  dialect lives entirely in the PPD, so no recompilation is involved.

  Dialect note: these models speak SPL, not QPDL -- the qpdl-* types of
  printserver-foo2 do not work on them. The PPD is selected at runtime
  with print.spl_ppd (CLI: -Y), default scx4521f.ppd.

  SpliX is GPL-2.0-only and differs from upstream in exactly one line
  (0x0E encoder padding; see /usr/share/martis-print/doc/splix-ORIGIN.md).
  The CUPS API subset it links against is our own GPL-2.0-or-later
  implementation, which is why libcups is not a dependency.
endef

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
	# pstoqpdl is SpliX's second CUPS filter (PostScript -> QPDL without a
	# raster step).  We always come from Ghostscript, so it is dead weight.
	rm -f $(PKG_BUILD_DIR)/src/pstoqpdl.cpp
	# The one and only change to upstream code, and it is a one-token fix for
	# a defect we measured: algo0x0E writes its "required blanks" into the
	# input bitmap instead of the output stream, so those bytes reach the
	# printer uninitialised (two builds of identical source differed by 7
	# bytes of a 1 MiB stream).  See files/patches/ for the analysis.
	cd $(PKG_BUILD_DIR) && \
		patch -p1 --no-backup-if-mismatch \
		< $(CURDIR)/files/patches/0001-algo0x0E-pad-blanks-into-output.patch
endef

SPL_CC=$(TARGET_CC) $(TARGET_CFLAGS) $(SPL_OPT) $(SPL_TUNE)
SPL_CXX=$(TARGET_CXX) $(TARGET_CXXFLAGS) $(SPL_OPT) $(SPL_TUNE) \
	-Iinclude -Itools -Icompat -Ilibjbig -DDISABLE_THREADS

define Build/Compile
	cd $(PKG_BUILD_DIR) && \
	$(SPL_CC) -Icompat -Ilibjbig -c compat/cups_compat.c -o cups_compat.o && \
	$(SPL_CC) -Ilibjbig -c libjbig/jbig85.c -o jbig85.o && \
	$(SPL_CC) -Ilibjbig -c libjbig/jbig_ar.c -o jbig_ar.o && \
	$(SPL_CXX) -o rastertoqpdl src/*.cpp cups_compat.o jbig85.o jbig_ar.o && \
	$(SPL_CC) -Icompat -o pbm2raster pbm2raster.c cups_compat.o
endef

define Package/printserver-spl/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/rastertoqpdl $(1)/usr/bin/
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/pbm2raster $(1)/usr/bin/
	$(INSTALL_DIR) $(1)/usr/share/martis-print/spl
	$(INSTALL_DATA) ./files/ppd/*.ppd $(1)/usr/share/martis-print/spl/
	$(INSTALL_DIR) $(1)/usr/share/martis-print/doc
	$(INSTALL_DATA) ./src/ORIGIN.md $(1)/usr/share/martis-print/doc/splix-ORIGIN.md
endef

$(eval $(call BuildPackage,printserver-spl))
