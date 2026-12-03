#
# OpenWrt package: printscan - one-shot SANE scan to BMP.
#
# Used by the LuCI "test scan" button. Kept out of the martis-print package so
# that print-only devices do not have to pull in libsane.
#
# Like the rest of the feed, the tool keeps every temporary artefact in RAM
# (/tmp/... , i.e. tmpfs) and never touches flash while running.
#
include $(TOPDIR)/rules.mk

PKG_NAME:=printscan
PKG_VERSION:=1.0.0
PKG_RELEASE:=6
PKG_LICENSE:=GPL-2.0-or-later
PKG_MAINTAINER:=Martis <martis@example.com>

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)-$(PKG_VERSION)

include $(INCLUDE_DIR)/package.mk

define Package/printscan
  SECTION:=net
  CATEGORY:=Network
  TITLE:=SANE one-shot scan to BMP (LuCI test scan)
  DEPENDS:=+libsane
endef

define Package/printscan/description
  Minimal SANE client that scans one page and writes it as a BMP file.
    - no scanimage(1)/ImageMagick dependency: the BMP writer is built in;
    - output goes to /tmp (tmpfs) only, so a scan never wears the flash;
    - rebinds usblp afterwards, because the SCAN channel resets the USB
      device and would otherwise leave the printer interface driverless
      (printing would stop working until a replug).
  Results are published as JSON in /tmp/scans/state.json for the web UI.
endef

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(MAKE) -C $(PKG_BUILD_DIR) \
		CC="$(TARGET_CC)" \
		CFLAGS="$(TARGET_CFLAGS)" \
		LDFLAGS="$(TARGET_LDFLAGS)"
endef

define Package/printscan/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/printscan $(1)/usr/bin/
	$(INSTALL_DIR) $(1)/var/run/martis-print
endef

$(eval $(call BuildPackage,printscan))
