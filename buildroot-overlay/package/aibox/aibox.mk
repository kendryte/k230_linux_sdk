################################################################################
#
# aibox
#
################################################################################

AIBOX_VERSION = 1.0.0
AIBOX_SITE = $(realpath $(TOPDIR))"/package/aibox/src"
AIBOX_SITE_METHOD = local
AIBOX_INSTALL_TARGET = YES
AIBOX_SUPPORTS_IN_SOURCE_BUILD = NO
AIBOX_LICENSE = Apache-2.0

# k230_drivers (its nonai2d sub-driver) is here for its header alone:
# nonai2d-v4l2-controls.h carries the control id the 2D engine is switched
# into colour conversion mode with.
# common is not linked against; it is the pack the plate models come out of.
# webrtc is libpeer and the DTLS/SRTP/SCTP stack under it, for the web
# console; cjson comes with it.
AIBOX_DEPENDENCIES = libvcodec libvpss libmux display libdrm \
	librtsp_client live555 k230_drivers libnncase gsl-lite libmmz freetype \
	webrtc cjson common

# The plate models, the person model, and the font the plate number is drawn
# with. They go next to each other under /root/app/aibox, which is where
# --ai-reco and --ai-font look by default and where the web console's model
# list finds them; the binary itself stays in /usr/bin alone, so that there is
# never a second copy of it to shadow the fresh one.
#
# All three come out of the common pack rather than being carried here, the
# way every other AI demo in the tree takes them, so that a new pack reaches
# this program at the same time as the rest. The pack is unpacked into a build
# directory of its own, a sibling of this one.
AIBOX_ASSET_DIR = $(BUILD_DIR)/common/kmodel/ai_poc

define AIBOX_INSTALL_ASSETS
	$(INSTALL) -d -m 0755 $(TARGET_DIR)/root/app/aibox
	$(INSTALL) -D -m 0644 $(AIBOX_ASSET_DIR)/kmodel/LPD_640.kmodel \
		$(TARGET_DIR)/root/app/aibox/LPD_640.kmodel
	$(INSTALL) -D -m 0644 $(AIBOX_ASSET_DIR)/kmodel/licence_reco.kmodel \
		$(TARGET_DIR)/root/app/aibox/licence_reco.kmodel
	$(INSTALL) -D -m 0644 \
		$(AIBOX_ASSET_DIR)/kmodel/person_detect_yolov5n.kmodel \
		$(TARGET_DIR)/root/app/aibox/person_detect_yolov5n.kmodel
	$(INSTALL) -D -m 0644 \
		$(AIBOX_ASSET_DIR)/utils/SourceHanSansSC-Normal-Min.ttf \
		$(TARGET_DIR)/root/app/aibox/plate_font.ttf
endef

AIBOX_POST_INSTALL_TARGET_HOOKS += AIBOX_INSTALL_ASSETS

define AIBOX_BUILD_DEB
	mkdir -p $(@D)/deb/DEBIAN
	$(call COPYFILE ,$(TARGET_DIR)/usr/bin/aibox,$(@D)/deb/usr/bin/)

	echo "Package: k230-aibox"                     > $(@D)/deb/DEBIAN/control
	echo "Version: $(AIBOX_VERSION)"               >> $(@D)/deb/DEBIAN/control
	echo "Section: base"                           >> $(@D)/deb/DEBIAN/control
	echo "Priority: optional"                      >> $(@D)/deb/DEBIAN/control
	echo "Architecture: riscv64"                   >> $(@D)/deb/DEBIAN/control
	echo "Depends: k230-libvcodec, k230-libvpss, k230-libmux" >> $(@D)/deb/DEBIAN/control
	echo "Maintainer: K230 Dev <dev@example.com>"  >> $(@D)/deb/DEBIAN/control
	echo "Description: Multi-channel RTSP decode, AI analysis and split screen display on the K230" >> $(@D)/deb/DEBIAN/control

	mkdir -p $(BINARIES_DIR)/deb
	dpkg -b $(@D)/deb $(BINARIES_DIR)/deb/$(call LOWERCASE,k230-$(PKG)).deb
endef

AIBOX_POST_INSTALL_TARGET_HOOKS += AIBOX_BUILD_DEB

$(eval $(cmake-package))
