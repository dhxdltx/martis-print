#
# Vendored Ghostscript for the Martis Print.
#
# Ghostscript has to be built from source inside our own feed because neither
# the OpenWrt 23.05 packages feed nor the Kwrt 25.12 repository ships a
# "ghostscript" package. We only compile the output devices the print pipeline
# actually invokes, and disable CUPS / X11 / GTK / fontconfig / dbus so the
# result stays small and dependency-free.
#
# Device list (martis-print -y / -c):
#   pbmraw            mono raster handed to any foo2xxx encoder
#   bitcmyk           4-plane CMYK raster handed to any foo2xxx encoder when
#                     print.color=1. MUST be present: the colour path silently
#                     degraded to "header only" jobs (a few hundred bytes, and
#                     foo2oak even exited 0) when it was missing.
#   ljet3             pcl5  (PCL5, LaserJet III, 300 dpi ceiling)
#   ljet4             pcl5e (PCL5e, LaserJet 4 and later, 600 dpi)
#   cljet5pr          pcl5c (PCL5c colour, Color LaserJet 5; the "pr" variant
#                            rotates portrait media itself, plain cljet5
#                            rejects it with a rangecheck error)
#   pxlmono/pxlcolor  pcl6/pcl6c (PCL XL)
#   ps2write          ps   (PDF -> PostScript; needs pdfwrite as well)
#   png16m/pnggray    LuCI previews and debugging only
#
# Native drivers for printers that speak neither PCL nor PostScript and are
# not host-based either -- old dot-matrix, older inkjets, a few lasers:
#   hl1250/hl1240     Brother HL-1050..1270N (1200x600) / HL-1030..1240 (600)
#   epson/eps9mid/    Epson ESC/P dot matrix (9- and 24-pin); eps9* are the
#   eps9high/ibmpro   interleaved 9-pin modes, ibmpro is the ProPrinter dialect
#   epsonc/lq850      Epson ESC/P 2 (LQ-2550, LQ-850 at 360x360)
#   oki182/okiibm     OKI MicroLine 182 and the IBM-compatible MicroLine models
#   cdj550/cdj850/    HP DeskJet PCL3 family (550/850/880/1600) and the
#   cdj880/cdj1600/   LaserJet 2200, which also speaks PCL3
#   chp2200
#   bjc600/bjc800     Canon BJC-600 / BJC-800 bubble jet
#   st800/stcolor/    Epson Stylus 800 / Stylus Color / Stylus Photo
#   photoex
#   hl7x0             Brother HL-720/730
#   lxm3200           Lexmark 3200 / Z31 / Z12
#
# NOTE on --disable-contrib: devices/dcontrib.mak is included unconditionally
# by Makefile.in, so everything above except hl1250/hl1240/lxm3200 compiles
# even with contrib disabled. Only contrib/contrib.mak sits behind the flag,
# which is why the flag is gone: those three live there.
#
# License note: Ghostscript >= 9.26 is AGPL-3.0-or-later. Distributing the
# binary obliges us to offer the corresponding source; the recipe below
# downloads exactly that source, and the tarball is kept in the build server's
# dl/ cache.
#
include $(TOPDIR)/rules.mk

PKG_NAME:=printserver-gs
PKG_VERSION:=10.05.1
PKG_RELEASE:=8

PKG_SOURCE:=ghostscript-$(PKG_VERSION).tar.gz
PKG_SOURCE_URL:=https://github.com/ArtifexSoftware/ghostpdl-downloads/releases/download/gs10051
PKG_HASH:=121861b6d29b2461dec6575c9f3cab665b810bd408d4ec02c86719fa708b0a49

PKG_LICENSE:=AGPL-3.0-or-later
PKG_LICENSE_FILES:=LICENSE
PKG_MAINTAINER:=Martis

PKG_BUILD_DIR:=$(BUILD_DIR)/ghostscript-$(PKG_VERSION)
PKG_INSTALL:=1
PKG_BUILD_PARALLEL:=1

# Same reasoning as martis-print and printserver-foo2, and more urgent here:
# every page of every job is interpreted by this binary, so it is the hottest
# code in the pipeline. MIPS16's 16-bit encoding cost the foo2 encoders ~80%
# more CPU (3.0 s vs 1.6 s per A4 page on an MT7621), and a PDF interpreter is
# if anything a better candidate for full-width instructions.
#
# This is OpenWrt's own switch: include/package.mk appends
# `-mips16 -minterlink-mips16` to TARGET_CFLAGS unless the flag is suppressed.
# It has no effect on x86_64, so the x86 packages are byte-identical without it.
PKG_BUILD_FLAGS:=no-mips16

include $(INCLUDE_DIR)/package.mk

define Package/printserver-gs
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=Ghostscript (vendored, raster-only build for martis-print)
  URL:=https://ghostscript.com/
  PROVIDES:=ghostscript
endef

define Package/printserver-gs/description
  Minimal Ghostscript used by martis-print to turn PDF/PostScript print jobs
  into whatever the attached printer speaks: XQX raster for host-based ("GDI")
  printers such as the HP LaserJet M1005 (encoded by foo2xqx), or PCL5 / PCL5c
  / PCL5e / PCL XL / PostScript for printers that understand those languages.
  Bundled here because no ghostscript package exists in the OpenWrt / Kwrt
  package repositories.
endef

# Ghostscript's auxiliary tools (echogs, genarch, geninit ...) are compiled and
# then *executed* during the build, so they must run on the build host. Point
# CCAUX at the host compiler, otherwise configure would try to run cross
# compiled binaries.
CONFIGURE_VARS += CCAUX="$(HOSTCC)"

# One list, two consumers: --with-drivers below and the runtime capability
# file /usr/share/martis-print/gs-devices.txt. Keeping them derived from the
# same variable is what stops the LuCI page from offering a device that this
# build does not contain (which would only surface as "Unknown device" at
# print time).
# A literal space, to be used as an argument to subst. `space:=` followed by
# `space+=` does NOT work: the right-hand side of += is empty, so space stays
# empty and $(subst $(space),$(comma),...) silently becomes a no-op -- which
# shipped a gs built with only the first driver in the list. This form is the
# documented one.
empty:=
space:= $(empty) $(empty)
comma:=,
PRINT_GS_DEVICES:= \
	pbmraw bitcmyk pbm pgmraw ppmraw png16m pnggray \
	ljet3 ljet4 cljet5pr pxlmono pxlcolor ps2write pdfwrite \
	hl1250 hl1240 \
	epson eps9mid eps9high ibmpro epsonc lq850 oki182 okiibm \
	cdj550 cdj850 cdj880 cdj1600 chp2200 \
	bjc600 bjc800 st800 stcolor photoex \
	hl7x0 lxm3200

CONFIGURE_ARGS += \
	--disable-cups \
	--disable-gtk \
	--disable-dbus \
	--disable-fontconfig \
	--disable-hidden-visibility \
	--without-x \
	--without-libpaper \
	--without-libidn \
	--without-ijs \
	--without-pdftoraster \
	--without-tesseract \
	--without-urf \
	--without-so \
	--without-cal \
	--with-drivers=$(subst $(space),$(comma),$(strip $(PRINT_GS_DEVICES)))

define Package/printserver-gs/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/bin/gs $(1)/usr/bin/gs
	# Unstripped gs is ~17 MB; stripping keeps it honest if a future version
	# still carries symbols.
	$(TARGET_CROSS)strip --strip-all $(1)/usr/bin/gs
	# Runtime capability list: which devices this particular build carries.
	# The LuCI page and the daemon both read it, so a build that drops a
	# driver greys the matching printer type out instead of failing at print
	# time with "Unknown device". One name per line, easy to diff.
	$(INSTALL_DIR) $(1)/usr/share/martis-print
	# No sed pass here: `printf '%s\n' <words>` already emits exactly one
	# line per word. An earlier `sed '/^$$/d'` looked harmless and was not
	# -- the OpenWrt host sed rejected the expression, which killed the
	# pipeline and produced an EMPTY list, so the daemon and the LuCI page
	# both concluded this build had no devices at all.
	printf '%s\n' $(PRINT_GS_DEVICES) | tr ' ' '\n' | sort > \
		$(1)/usr/share/martis-print/gs-devices.txt
	# NOTE: no /usr/share/ghostscript/.../Resource is installed on purpose.
	# We build with the default COMPILE_INITS=1, which packs the init files,
	# the URW base-35 fonts and the CJK CMaps straight into the ROM file
	# system inside the gs binary (that is where the ~17 MB comes from).
	# Verified on target: removing an installed Resource tree still renders
	# PDF and PostScript correctly, so shipping it again would only duplicate
	# ~16 MB of flash.
endef

$(eval $(call BuildPackage,printserver-gs))
