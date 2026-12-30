################################################################################
#
# libvpss
#
################################################################################

LIBVPSS_VERSION = 1.0.0
LIBVPSS_SITE = $(realpath $(TOPDIR))"/package/libvpss/src"
LIBVPSS_SITE_METHOD = local
LIBVPSS_INSTALL_STAGING = YES
LIBVPSS_INSTALL_TARGET = YES
LIBVPSS_SUPPORTS_IN_SOURCE_BUILD = NO
LIBVPSS_LICENSE = Apache-2.0

# The driver ABI's canonical copy lives with the out-of-tree k230_drivers
# package (dw200 sub-driver); take it from there rather than keeping a
# second copy that can drift.
define LIBVPSS_INSTALL_UAPI_HEADER
	$(INSTALL) -D -m 0644 $(realpath $(TOPDIR))/package/k230_drivers/src/dw200/k230_dw200.h \
		$(STAGING_DIR)/usr/include/linux/k230_dw200.h
endef

LIBVPSS_PRE_CONFIGURE_HOOKS += LIBVPSS_INSTALL_UAPI_HEADER

define LIBVPSS_BUILD_DEB
	mkdir -p $(@D)/deb/DEBIAN
	$(call COPYFILE ,$(TARGET_DIR)/usr/lib/libvpss.so*,$(@D)/deb/usr/lib/riscv64-linux-gnu/)

	echo "Package: k230-libvpss"                   >  $(@D)/deb/DEBIAN/control
	echo "Version: $(LIBVPSS_VERSION)"             >> $(@D)/deb/DEBIAN/control
	echo "Section: libs"                           >> $(@D)/deb/DEBIAN/control
	echo "Priority: optional"                      >> $(@D)/deb/DEBIAN/control
	echo "Architecture: riscv64"                   >> $(@D)/deb/DEBIAN/control
	echo "Maintainer: K230 Dev <dev@example.com>"  >> $(@D)/deb/DEBIAN/control
	echo "Description: K230 video processing sub-system library" >> $(@D)/deb/DEBIAN/control

	mkdir -p $(BINARIES_DIR)/deb
	dpkg -b $(@D)/deb $(BINARIES_DIR)/deb/$(call LOWERCASE,k230-$(PKG)).deb
endef

LIBVPSS_POST_INSTALL_TARGET_HOOKS += LIBVPSS_BUILD_DEB

$(eval $(cmake-package))
