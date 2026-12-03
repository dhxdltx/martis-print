#
# OpenWrt package: sane-backend-hpljm1005 - SANE backend for HP LaserJet M1005/M1120 MFP
#
# Why this package exists
# ----------------------
# The M1005 exposes two USB interfaces: interface 0 is a vendor specific scan
# channel (ff/ff/ff) and interface 1 is the printer (07/01/02, usblp). HPLIP
# drives that scan channel through its "Marvell" module, which lives in the
# closed source plugin bb_marvell.so. HP ships that plugin prebuilt for x86 and
# ARM only, so on a MIPS router hpaio simply cannot open the scanner.
#
# sane-backends has an independent, reverse engineered backend for exactly this
# machine (sane-hpljm1005, by Philippe Retornaz). It talks to interface 0 over
# plain libusb, needs no proprietary blob and is ~60 KB, which is what makes
# scanning viable on an MT7621 box at all.
#
# The sources are vendored instead of depending on the sane-backends feed
# package on purpose:
#   * the feed ships sane-backends 1.0.32, whose hpljm1005 backend predates the
#     line buffer rewrite (struct buffer_s / data_width / scanned_pixels) that
#     1.4.0 introduced; the old one mishandles the 0xFF padding the device adds
#     to the end of every line;
#   * depending on sane-backends would also drag in its "all backends"
#     metapackage on some configs, which is far too big for this target.
#
# Runtime layout: the module is dlopen()ed by libsane-dll, so it is enabled by
# dropping a one line file into /etc/sane.d/dll.d/ rather than by editing the
# conffile /etc/sane.d/dll.conf (which would fight with the libsane package).
#
# # call BuildPackage - OpenWrt buildroot signature
#
include $(TOPDIR)/rules.mk

PKG_NAME:=sane-backend-hpljm1005
PKG_VERSION:=1.4.0
PKG_RELEASE:=2
PKG_LICENSE:=GPL-2.0-or-later
PKG_MAINTAINER:=Martis <martis@example.com>

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)-$(PKG_VERSION)
PKG_BUILD_PARALLEL:=1

include $(INCLUDE_DIR)/package.mk

define Package/sane-backend-hpljm1005
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=SANE backend for HP LaserJet M1005/M1120 MFP scanner
  URL:=http://www.sane-project.org/
  DEPENDS:=+libsane +libusb-1.0
endef

define Package/sane-backend-hpljm1005/description
 SANE backend for the scanner half of the HP LaserJet M1005 / M1120 MFP.
.
These printers expose the scan head as a vendor specific USB interface
(ff/ff/ff) that only HPLIP understands, and HPLIP does it through a closed
source plugin that HP never built for MIPS. This backend talks to the same
interface directly over libusb, so a MIPS router can scan without the blob.
.
It is used together with printscan (the LuCI "test scan" button) and with
airsaned, which publishes it as an eSCL / AirScan scanner.
endef

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Configure
	# no configure script: the vendored tree is a plain set of .c/.h files
endef

define Build/Compile
	$(MAKE) -C $(PKG_BUILD_DIR) \
		CC="$(TARGET_CC)" \
		CFLAGS="$(TARGET_CFLAGS) -fPIC -I$(PKG_BUILD_DIR)/include \
			-I$(STAGING_DIR)/usr/include \
			-I$(STAGING_DIR)/usr/include/libusb-1.0" \
		LDFLAGS="$(TARGET_LDFLAGS) -L$(STAGING_DIR)/usr/lib"
	# the module is dlopen()ed, so only the dynamic symbol table is useful;
	# dropping the rest saves ~10 KB of flash
	$(TARGET_CROSS)strip --strip-unneeded $(PKG_BUILD_DIR)/libsane-hpljm1005.so.1.0.0
endef

define Package/sane-backend-hpljm1005/install
	$(INSTALL_DIR) $(1)/usr/lib/sane
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/libsane-hpljm1005.so.1.0.0 $(1)/usr/lib/sane/
	$(LN) libsane-hpljm1005.so.1.0.0 $(1)/usr/lib/sane/libsane-hpljm1005.so.1
	$(INSTALL_DIR) $(1)/etc/sane.d/dll.d
	echo hpljm1005 > $(1)/etc/sane.d/dll.d/hpljm1005
endef

$(eval $(call BuildPackage,sane-backend-hpljm1005))
