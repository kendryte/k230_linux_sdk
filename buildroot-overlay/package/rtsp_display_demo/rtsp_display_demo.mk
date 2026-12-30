################################################################################
#
# rtsp_display_demo
#
################################################################################

RTSP_DISPLAY_DEMO_VERSION = 1.0.0
RTSP_DISPLAY_DEMO_SITE = $(realpath $(TOPDIR))"/package/rtsp_display_demo/src"
RTSP_DISPLAY_DEMO_SITE_METHOD = local
RTSP_DISPLAY_DEMO_INSTALL_TARGET = YES
RTSP_DISPLAY_DEMO_SUPPORTS_IN_SOURCE_BUILD = NO
RTSP_DISPLAY_DEMO_LICENSE = Apache-2.0

# k230_drivers (its nonai2d sub-driver) is here for its header alone:
# nonai2d-v4l2-controls.h carries the control id the 2D engine is switched
# into colour conversion mode with.
RTSP_DISPLAY_DEMO_DEPENDENCIES = libvcodec display libdrm librtsp_client live555 \
	k230_drivers

define RTSP_DISPLAY_DEMO_BUILD_DEB
	mkdir -p $(@D)/deb/DEBIAN
	$(call COPYFILE ,$(TARGET_DIR)/usr/bin/rtsp_display,$(@D)/deb/usr/bin/)
	$(call COPYFILE ,$(TARGET_DIR)/usr/bin/rtsp_display_multi,$(@D)/deb/usr/bin/)

	echo "Package: k230-rtsp-display-demo"              > $(@D)/deb/DEBIAN/control
	echo "Version: $(RTSP_DISPLAY_DEMO_VERSION)"        >> $(@D)/deb/DEBIAN/control
	echo "Section: base"                                >> $(@D)/deb/DEBIAN/control
	echo "Priority: optional"                           >> $(@D)/deb/DEBIAN/control
	echo "Architecture: riscv64"                        >> $(@D)/deb/DEBIAN/control
	echo "Depends: k230-libvcodec"                      >> $(@D)/deb/DEBIAN/control
	echo "Maintainer: K230 Dev <dev@example.com>"       >> $(@D)/deb/DEBIAN/control
	echo "Description: RTSP decode and split screen display on the K230 VPU" >> $(@D)/deb/DEBIAN/control

	mkdir -p $(BINARIES_DIR)/deb
	dpkg -b $(@D)/deb $(BINARIES_DIR)/deb/$(call LOWERCASE,k230-$(PKG)).deb
endef

RTSP_DISPLAY_DEMO_POST_INSTALL_TARGET_HOOKS += RTSP_DISPLAY_DEMO_BUILD_DEB

$(eval $(cmake-package))
