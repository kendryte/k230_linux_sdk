################################################################################
#
# libopen_kws
#
################################################################################

LIBOPEN_KWS_VERSION = 1.0.0
LIBOPEN_KWS_SITE = $(realpath $(TOPDIR))"/package/libopen_kws/src"
LIBOPEN_KWS_SITE_METHOD = local
LIBOPEN_KWS_INSTALL_STAGING = YES
LIBOPEN_KWS_INSTALL_TARGET = YES
LIBOPEN_KWS_SUPPORTS_IN_SOURCE_BUILD = NO
LIBOPEN_KWS_LICENSE = BSD-3-Clause
LIBOPEN_KWS_DEPENDENCIES += libnncase libmmz gsl-lite

ifeq ($(BR2_PACKAGE_LIBOPEN_KWS_ZH),y)
LIBOPEN_KWS_CONF_OPTS += -DOPEN_KWS_ZH=ON
else
LIBOPEN_KWS_CONF_OPTS += -DOPEN_KWS_ZH=OFF
endif

ifeq ($(BR2_PACKAGE_LIBOPEN_KWS_EN),y)
LIBOPEN_KWS_CONF_OPTS += -DOPEN_KWS_EN=ON
else
LIBOPEN_KWS_CONF_OPTS += -DOPEN_KWS_EN=OFF
endif

define LIBOPEN_KWS_BUILD_DEB
	mkdir -p $(@D)/deb/DEBIAN
	$(call COPYFILE ,$(TARGET_DIR)/usr/lib/libopen_kws.so*,$(@D)/deb/usr/lib/riscv64-linux-gnu/)
	echo "Package: k230-libopen-kws"                >  $(@D)/deb/DEBIAN/control
	echo "Version: $(LIBOPEN_KWS_VERSION)"          >> $(@D)/deb/DEBIAN/control
	echo "Section: libs"                            >> $(@D)/deb/DEBIAN/control
	echo "Priority: optional"                       >> $(@D)/deb/DEBIAN/control
	echo "Architecture: riscv64"                    >> $(@D)/deb/DEBIAN/control
	echo "Maintainer: K230 Dev <dev@example.com>"   >> $(@D)/deb/DEBIAN/control
	echo "Description: K230 open-vocabulary keyword spotting library" >> $(@D)/deb/DEBIAN/control
	mkdir -p $(BINARIES_DIR)/deb
	dpkg -b $(@D)/deb $(BINARIES_DIR)/deb/$(call LOWERCASE,k230-$(PKG)).deb
endef
LIBOPEN_KWS_POST_INSTALL_TARGET_HOOKS += LIBOPEN_KWS_BUILD_DEB

$(eval $(cmake-package))
