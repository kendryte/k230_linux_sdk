################################################################################
#
# libmux
#
################################################################################

LIBMUX_VERSION = 1.0.0
LIBMUX_SITE = $(realpath $(TOPDIR))"/package/libmux/src"
LIBMUX_SITE_METHOD = local
LIBMUX_INSTALL_STAGING = YES
LIBMUX_INSTALL_TARGET = YES
LIBMUX_SUPPORTS_IN_SOURCE_BUILD = NO
LIBMUX_LICENSE = Apache-2.0

LIBMUX_DEPENDENCIES = media_server

LIBMUX_CONF_OPTS = \
	-DMEDIA_SERVER_INCLUDE_DIR=$(STAGING_DIR)/usr/include/media-server \
	-DMEDIA_SERVER_LIBRARY=$(STAGING_DIR)/usr/lib/libmediacontainer.a \
	-DBUILD_SELFTEST=ON

define LIBMUX_BUILD_DEB
	mkdir -p $(@D)/deb/DEBIAN
	$(call COPYFILE ,$(TARGET_DIR)/usr/lib/libmux.so*,$(@D)/deb/usr/lib/riscv64-linux-gnu/)

	echo "Package: k230-libmux"                    >  $(@D)/deb/DEBIAN/control
	echo "Version: $(LIBMUX_VERSION)"              >> $(@D)/deb/DEBIAN/control
	echo "Section: libs"                           >> $(@D)/deb/DEBIAN/control
	echo "Priority: optional"                      >> $(@D)/deb/DEBIAN/control
	echo "Architecture: riscv64"                   >> $(@D)/deb/DEBIAN/control
	echo "Maintainer: K230 Dev <dev@example.com>"  >> $(@D)/deb/DEBIAN/control
	echo "Description: K230 container muxer and demuxer (MP4/fMP4/TS)" >> $(@D)/deb/DEBIAN/control

	mkdir -p $(BINARIES_DIR)/deb
	dpkg -b $(@D)/deb $(BINARIES_DIR)/deb/$(call LOWERCASE,k230-$(PKG)).deb
endef

LIBMUX_POST_INSTALL_TARGET_HOOKS += LIBMUX_BUILD_DEB

$(eval $(cmake-package))
