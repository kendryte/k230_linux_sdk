################################################################################
#
# edge_ai_box_demo
#
################################################################################

EDGE_AI_BOX_DEMO_VERSION = 1.0.0
EDGE_AI_BOX_DEMO_SITE = $(realpath $(TOPDIR))"/package/edge_ai_box_demo/src"
EDGE_AI_BOX_DEMO_SITE_METHOD = local
EDGE_AI_BOX_DEMO_INSTALL_TARGET = YES
EDGE_AI_BOX_DEMO_SUPPORTS_IN_SOURCE_BUILD = NO
EDGE_AI_BOX_DEMO_LICENSE = Apache-2.0

# k230_drivers (its nonai2d sub-driver) is here for its header alone:
# nonai2d-v4l2-controls.h carries the control id the 2D engine is switched
# into colour conversion mode with.
# common is not linked against; it is the pack the plate models come out of.
EDGE_AI_BOX_DEMO_DEPENDENCIES = libvcodec libvpss libmux display libdrm \
	librtsp_client live555 k230_drivers libnncase gsl-lite libmmz freetype \
	common

# The plate models and the font the plate number is drawn with. They go next
# to each other under /root/app/edge_ai_box, which is where --ai-reco and
# --ai-font look by default; the binary itself stays in /usr/bin alone, so
# that there is never a second copy of it to shadow the fresh one.
#
# All three come out of the common pack rather than being carried here, the
# way every other AI demo in the tree takes them, so that a new pack reaches
# this demo at the same time as the rest. The pack is unpacked into a build
# directory of its own, a sibling of this one.
EDGE_AI_BOX_DEMO_ASSET_DIR = $(BUILD_DIR)/common/kmodel/ai_poc

define EDGE_AI_BOX_DEMO_INSTALL_ASSETS
	$(INSTALL) -d -m 0755 $(TARGET_DIR)/root/app/edge_ai_box
	$(INSTALL) -D -m 0644 $(EDGE_AI_BOX_DEMO_ASSET_DIR)/kmodel/LPD_640.kmodel \
		$(TARGET_DIR)/root/app/edge_ai_box/LPD_640.kmodel
	$(INSTALL) -D -m 0644 $(EDGE_AI_BOX_DEMO_ASSET_DIR)/kmodel/licence_reco.kmodel \
		$(TARGET_DIR)/root/app/edge_ai_box/licence_reco.kmodel
	$(INSTALL) -D -m 0644 \
		$(EDGE_AI_BOX_DEMO_ASSET_DIR)/utils/SourceHanSansSC-Normal-Min.ttf \
		$(TARGET_DIR)/root/app/edge_ai_box/plate_font.ttf
endef

EDGE_AI_BOX_DEMO_POST_INSTALL_TARGET_HOOKS += EDGE_AI_BOX_DEMO_INSTALL_ASSETS

define EDGE_AI_BOX_DEMO_BUILD_DEB
	mkdir -p $(@D)/deb/DEBIAN
	$(call COPYFILE ,$(TARGET_DIR)/usr/bin/edge_ai_box,$(@D)/deb/usr/bin/)

	echo "Package: k230-edge-ai-box-demo"          > $(@D)/deb/DEBIAN/control
	echo "Version: $(EDGE_AI_BOX_DEMO_VERSION)"    >> $(@D)/deb/DEBIAN/control
	echo "Section: base"                           >> $(@D)/deb/DEBIAN/control
	echo "Priority: optional"                      >> $(@D)/deb/DEBIAN/control
	echo "Architecture: riscv64"                   >> $(@D)/deb/DEBIAN/control
	echo "Depends: k230-libvcodec, k230-libvpss, k230-libmux" >> $(@D)/deb/DEBIAN/control
	echo "Maintainer: K230 Dev <dev@example.com>"  >> $(@D)/deb/DEBIAN/control
	echo "Description: RTSP decode, VPSS fan-out and split screen display on the K230" >> $(@D)/deb/DEBIAN/control

	mkdir -p $(BINARIES_DIR)/deb
	dpkg -b $(@D)/deb $(BINARIES_DIR)/deb/$(call LOWERCASE,k230-$(PKG)).deb
endef

EDGE_AI_BOX_DEMO_POST_INSTALL_TARGET_HOOKS += EDGE_AI_BOX_DEMO_BUILD_DEB

$(eval $(cmake-package))
