################################################################################
#
# open_kws_demo
#
################################################################################

OPEN_KWS_DEMO_VERSION = 1.0.0
OPEN_KWS_DEMO_SITE = $(realpath $(TOPDIR))"/package/open_kws_demo/src"
OPEN_KWS_DEMO_SITE_METHOD = local
OPEN_KWS_DEMO_SUPPORTS_IN_SOURCE_BUILD = NO
OPEN_KWS_DEMO_LICENSE = BSD-3-Clause
OPEN_KWS_DEMO_DEPENDENCIES += libopen_kws lvgl freetype alsa-lib json-for-modern-cpp

# The UI drives LVGL 9 through k230_driver_init(), which only the K230 build
# of lvgl at this version provides.
OPEN_KWS_DEMO_REQUIRED_LVGL_VERSION = 97a99a8affe966617f048830a007bbf8bea63da6
ifeq ($(BR2_PACKAGE_OPEN_KWS_DEMO),y)
ifneq ($(call qstrip,$(BR2_PACKAGE_LVGL_CUSTOM_VERSION)),$(OPEN_KWS_DEMO_REQUIRED_LVGL_VERSION))
$(error open_kws_demo requires lvgl version $(OPEN_KWS_DEMO_REQUIRED_LVGL_VERSION), \
	but BR2_PACKAGE_LVGL_CUSTOM_VERSION is set to "$(call qstrip,$(BR2_PACKAGE_LVGL_CUSTOM_VERSION))". \
	Please change the lvgl version in menuconfig (Target packages -> Graphics -> lvgl))
endif
endif

define OPEN_KWS_DEMO_BUILD_DEB
	mkdir -p $(@D)/deb/DEBIAN
	mkdir -p $(@D)/deb/root/app/
	$(call COPYFILE,$(TARGET_DIR)/root/app/open_kws,$(@D)/deb/root/app/)
	echo "Package: k230-open-kws-demo"              >  $(@D)/deb/DEBIAN/control
	echo "Version: $(OPEN_KWS_DEMO_VERSION)"        >> $(@D)/deb/DEBIAN/control
	echo "Section: base"                            >> $(@D)/deb/DEBIAN/control
	echo "Priority: optional"                       >> $(@D)/deb/DEBIAN/control
	echo "Architecture: riscv64"                    >> $(@D)/deb/DEBIAN/control
	echo "Maintainer: K230 Dev <dev@example.com>"   >> $(@D)/deb/DEBIAN/control
	echo "Depends: k230-libopen-kws"                >> $(@D)/deb/DEBIAN/control
	echo "Description: Open-vocabulary keyword spotting demo for K230" >> $(@D)/deb/DEBIAN/control
	mkdir -p $(BINARIES_DIR)/deb
	dpkg -b $(@D)/deb $(BINARIES_DIR)/deb/$(call LOWERCASE,k230-$(PKG)).deb
endef
OPEN_KWS_DEMO_POST_INSTALL_TARGET_HOOKS += OPEN_KWS_DEMO_BUILD_DEB

$(eval $(cmake-package))
