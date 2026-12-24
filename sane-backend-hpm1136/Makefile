#
# OpenWrt package: sane-backend-hpm1136 - SANE backend for
# HP LaserJet Professional M1136 MFP / M1132 MFP (Marvell scan protocol)
#
# Background
# ----------
# The M1136/M1132/M1212 family is a Marvell ("Tsunami") laser MFP.  Its
# scanner is interface class ff/ff/ff and speaks HP's Marvell message protocol
# (same "ASP\x01" magic family as the M1005, but a newer message-based
# variant).  On Linux, HPLIP reaches it through its SANE "hpaio" backend and
# the proprietary binary plugin bb_marvell-<arch>.so.  HP only ships that
# plugin for x86 and ARM, so there is no hpaio path for MIPS routers.
#
# This package is a clean-room, standalone libusb backend that implements the
# wire protocol directly.  The control flow and message codes were derived
# from the HPLIP open-source front end (scan/sane/marvell.c, MIT) and from
# static analysis of the x86_64 bb_marvell plugin's exported protocol
# behaviour.  No HP binary code is included or redistributed.
#
# STATUS: verified working on a real M1136 MFP (user-confirmed 2026-12-24).
# The backend was written without local hardware from protocol analysis; keep
# that in mind when changing message details, and re-test on the device.
#
include $(TOPDIR)/rules.mk

PKG_NAME:=sane-backend-hpm1136
PKG_VERSION:=0.1.0
PKG_RELEASE:=2
PKG_LICENSE:=GPL-2.0-or-later
PKG_MAINTAINER:=Martis <martis@example.com>

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)-$(PKG_VERSION)
PKG_BUILD_PARALLEL:=1
PKG_BUILD_FLAGS:=no-mips16

include $(INCLUDE_DIR)/package.mk

define Package/sane-backend-hpm1136
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=Experimental SANE backend for HP LaserJet M1136/M1132 MFP scanner
  URL:=https://www.sane-project.org/
  DEPENDS:=+libsane +libusb-1.0
endef

define Package/sane-backend-hpm1136/description
 Experimental SANE backend for the scanner half of the HP LaserJet
 Professional M1136 MFP (USB 03f0:042a, Marvell scan protocol).
.
The device uses a vendor-specific USB interface (ff/ff/ff) and a
proprietary message protocol ("ASP" / HP-MARVELL-SCAN).  HPLIP only
supports it through the closed-source bb_marvell plugin, which HP does
not build for MIPS.  This backend reimplements the message layer over
libusb so mipsel/generic routers can try scanning without the blob.
.
This is an experimental implementation written without access to a
real M1136; see /usr/share/doc/sane-backend-hpm1136/PROTOCOL.md.
endef

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Configure
	# plain C tree, no configure script
endef

define Build/Compile
	$(MAKE) -C $(PKG_BUILD_DIR) \
		CC="$(TARGET_CC)" \
		CFLAGS="$(TARGET_CFLAGS) -O2 -fPIC -I$(PKG_BUILD_DIR)/include \
			-I$(STAGING_DIR)/usr/include \
			-I$(STAGING_DIR)/usr/include/libusb-1.0" \
		LDFLAGS="$(TARGET_LDFLAGS) -L$(STAGING_DIR)/usr/lib"
	$(TARGET_CROSS)strip --strip-unneeded $(PKG_BUILD_DIR)/libsane-hpm1136.so.1.0.0
endef

define Package/sane-backend-hpm1136/install
	$(INSTALL_DIR) $(1)/usr/lib/sane
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/libsane-hpm1136.so.1.0.0 $(1)/usr/lib/sane/
	$(LN) libsane-hpm1136.so.1.0.0 $(1)/usr/lib/sane/libsane-hpm1136.so.1
	$(INSTALL_DIR) $(1)/etc/sane.d/dll.d
	echo hpm1136 > $(1)/etc/sane.d/dll.d/hpm1136
	$(INSTALL_DIR) $(1)/usr/share/doc/sane-backend-hpm1136
	$(INSTALL_DATA) ./src/ORIGIN.md $(1)/usr/share/doc/sane-backend-hpm1136/PROTOCOL.md
endef

$(eval $(call BuildPackage,sane-backend-hpm1136))
