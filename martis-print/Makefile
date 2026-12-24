#
# OpenWrt package Makefile for Martis Print -- the daemon "本体":
# Provides: eSCL (AirScan) scanning via AirSane + a pluggable consumables
# (toner / ink) status abstraction layer.
#
include $(TOPDIR)/rules.mk

PKG_NAME:=martis-print
PKG_VERSION:=1.0.0
PKG_RELEASE:=5
PKG_LICENSE:=GPL-2.0-or-later
PKG_MAINTAINER:=Martis <martis@example.com>

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)-$(PKG_VERSION)

# Same reasoning as foo2xqx: the daemon's own hot path (splitting the PBM
# stream into pages and pushing them at the encoders) is measurably faster
# without MIPS16's 16-bit instruction encoding.
ifeq ($(findstring mips,$(ARCH)),mips)
  PRINT_TUNE:=-mno-mips16
endif

include $(INCLUDE_DIR)/package.mk

define Package/martis-print
  SECTION:=net
  CATEGORY:=Network
  TITLE:=Martis Print (9100 print + eSCL scan + consumables)
  # avahi-daemon is what actually publishes _ipp._tcp: the init script only drops
  # /etc/avahi/services/martis-print-ipp.service, so without the daemon AirPrint/
  # Mopria clients never see the printer. Kwrt splits the package into
  # avahi-dbus-daemon / avahi-nodbus-daemon, but both PROVIDES avahi-daemon,
  # so depending on the virtual name works on vanilla OpenWrt and Kwrt alike.
  # NOTE on printserver-foo2: NOT a dependency any more (1.2.3). The raster
  # encoders only matter to host-based printers; a box driving a PCL/PCL XL/
  # PostScript printer needs none of them, and forcing nine encoders onto it
  # made "PCL works without any driver package" impossible to express. The
  # daemon probes for the encoder at job time and refuses a host-based job
  # with an actionable message ("install printserver-foo2") instead.
  # NOTE on printserver-gs (2026-12-19): NOT a dependency any more either.
  # The PWG Raster / Apple URF paths decode and encode in the daemon without
  # Ghostscript (and print.mode=raw never touched it), so a device that only
  # serves driverless rasters runs without the 11 MB gs package. The daemon
  # probes /usr/bin/gs at start (pj.gs_ok) and simply stops advertising PDF /
  # PostScript / JPEG; a job that still needs rendering is refused with an
  # actionable message ("missing Ghostscript ... reinstall printserver-gs").
  DEPENDS:=+libusb-1.0 +kmod-usb-printer +avahi-daemon
  # NOTE: the optional SNMP consumables backend (backend_snmp.c) needs the
  # net-snmp library when PACKAGE_martis-print_WITH_SNMP is enabled. It is NOT
  # declared as a hard dependency because the default build (WITH_SNMP=0) does
  # not link net-snmp at all; enabling the backend requires the packages feed's
  # libnetsnmp and is documented in README.md.
endef

define Package/martis-print/config
  config PACKAGE_martis-print_WITH_SNMP
    bool "Enable SNMP consumables backend (printers with counting chips)"
    depends on PACKAGE_martis-print
    default n
endef

define Package/martis-print/description
  Martis Print -- print & scan server for legacy USB printers.
  Provides
    - a raw 9100 (HP JetDirect / "socket") print service that streams jobs to
      /dev/usb/lpN: PDF/PostScript are rendered by Ghostscript (optional
      printserver-gs package) into the language the attached printer speaks,
      and printer-native streams are passed through untouched. PWG Raster
      (image/pwg-raster) and Apple URF (image/urf) are decoded in-process and
      need no Ghostscript;
    - an eSCL (AirScan) scan server via AirSane;
    - a pluggable consumables (toner / ink) status abstraction layer.
  Standard languages (PCL5, PCL5c, PCL5e, PCL6/PCL XL, PostScript) work with
  this package alone. Host-based ("GDI") printers additionally need the
  optional encoder package for their family - printserver-foo2 (foo2zjs
  family, e.g. HP LaserJet M1005) or printserver-spl (Samsung SPL) - and the
  daemon names the missing package in the job error if it is absent.
  Printers without a consumable counting chip (HP M1005, pre-2008 small
  lasers, ink-tank, dot-matrix and label printers) are uniformly reported as
  "no counting chip" so the UI shows a single friendly message instead of a
  bogus value. Chip-equipped printers are supported via a pluggable backend.
endef

define Package/martis-print/conffiles
/etc/config/martis-print
endef

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(MAKE) -C $(PKG_BUILD_DIR) \
		CC="$(TARGET_CC)" \
		CFLAGS="$(TARGET_CFLAGS) $(PRINT_TUNE)" \
		LDFLAGS="$(TARGET_LDFLAGS)" \
		WITH_SNMP=$(if $(CONFIG_PACKAGE_martis-print_WITH_SNMP),1,0)
endef

define Package/martis-print/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/martis-print $(1)/usr/bin/
	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/martis-print.init $(1)/etc/init.d/martis-print
	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_CONF) ./files/martis-print.config $(1)/etc/config/martis-print
	# Device table for the "legacy" printer type. Data, not code: the daemon
	# and the LuCI dropdown both read this one file, so retuning a raster
	# grid is an edit here rather than a rebuild.
	$(INSTALL_DIR) $(1)/usr/share/martis-print/legacy
	$(INSTALL_DATA) ./files/legacy/devices.tsv $(1)/usr/share/martis-print/legacy/devices.tsv
	$(INSTALL_DIR) $(1)/var/run/martis-print
endef

$(eval $(call BuildPackage,martis-print))
