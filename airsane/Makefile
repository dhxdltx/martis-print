#
# OpenWrt package Makefile for AirSane (eSCL / AirScan scan server).
# AirSane publishes local SANE scanners to Mopria Scan, Apple Image Capture,
# Windows built-in scanning and NAPS2 via the standard eSCL protocol.
#
# Source is pinned to a specific upstream commit for reproducible builds.
# The hash is the sha256 of that commit's tarball. To bump:
#   git ls-remote https://github.com/SimulPiscator/AirSane <branch>
#   sha256sum <commit>.tar.gz
#
include $(TOPDIR)/rules.mk

PKG_NAME:=airsane
PKG_VERSION:=2026-01-01
PKG_RELEASE:=3
PKG_LICENSE:=GPL-3.0-or-later
PKG_LICENSE_FILES:=LICENSE
PKG_MAINTAINER:=Martis <martis@example.com>

PKG_SOURCE:=f420e2c26961329382cd68d359d565a24ecb25c6.tar.gz
PKG_SOURCE_URL:=https://github.com/SimulPiscator/AirSane/archive
PKG_HASH:=3dab1ec6f9b5a1d663c423db2a364990c32386e4e7f40e82a84eec1880c3b633
PKG_BUILD_DIR:=$(BUILD_DIR)/AirSane-f420e2c26961329382cd68d359d565a24ecb25c6

PKG_BUILD_DEPENDS:=cmake/host

include $(INCLUDE_DIR)/package.mk
include $(INCLUDE_DIR)/cmake.mk

define Package/airsane
  SECTION:=net
  CATEGORY:=Network
  TITLE:=AirSane eSCL/AirScan scan server
  # NOTE: in OpenWrt 23.05+ libavahi-common is merged into libavahi-client and the
  # shared libavahi-common.so ships in the base firmware image; there is no installable
  # package literally named "libavahi-common", so we must depend only on +libavahi-client.
  #
  # No SANE *backend* is depended on.  airsane is a generic eSCL server: it publishes
  # whatever scanners the installed backends report.  Pinning sane-backend-hpljm1005
  # (the M1005/M1120 backend) meant every user got an HP-only backend regardless of
  # the scanner they actually own.  Install the backend that matches the hardware;
  # without one, airsaned still starts but answers 404 on /eSCL/ScannerCapabilities
  # because SANE reports no scanner at all -- which is why the LuCI status page
  # names the missing piece instead of installing it for you.
  DEPENDS:=+libavahi-client +libjpeg +libpng \
           +libsane +libusb-1.0 +libpthread +libstdcpp +libatomic \
           +avahi-daemon
endef

define Package/airsane/description
  AirSane is a SANE frontend that publishes scanners over the eSCL (Apple
  AirScan / Mopria Scan) protocol, letting phones and PCs scan over the net.
endef

define Package/airsane/conffiles
/etc/config/airsane
endef

CMAKE_OPTIONS += -DCMAKE_BUILD_TYPE=MinSizeRel

# Upstream's install() uses absolute /etc paths that do not honour DESTDIR, so
# we install the artefacts manually instead of relying on `make install`.
define Build/Install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/airsaned $(1)/usr/bin/
	$(INSTALL_DIR) $(1)/etc/airsane
	$(CP) $(PKG_BUILD_DIR)/etc/access.conf $(1)/etc/airsane/
	$(CP) $(PKG_BUILD_DIR)/etc/ignore.conf $(1)/etc/airsane/
	$(CP) $(PKG_BUILD_DIR)/etc/options.conf $(1)/etc/airsane/
endef

define Package/airsane/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/airsaned $(1)/usr/bin/
	$(INSTALL_DIR) $(1)/etc/airsane
	$(INSTALL_CONF) $(PKG_BUILD_DIR)/etc/access.conf $(1)/etc/airsane/
	$(INSTALL_CONF) $(PKG_BUILD_DIR)/etc/ignore.conf $(1)/etc/airsane/
	$(INSTALL_CONF) $(PKG_BUILD_DIR)/etc/options.conf $(1)/etc/airsane/
	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/airsaned.init $(1)/etc/init.d/airsaned
	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_CONF) ./files/airsane.config $(1)/etc/config/airsane
endef

$(eval $(call BuildPackage,airsane))
