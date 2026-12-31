################################################################################
#
# opensbi
#
################################################################################

OPENSBI_VERSION = $(call qstrip,$(BR2_TARGET_OPENSBI_VERSION))

ifeq ($(BR2_TARGET_OPENSBI_CUSTOM_TARBALL),y)
# Handle custom OpenSBI tarballs as specified by the configuration
OPENSBI_TARBALL = $(call qstrip,$(BR2_TARGET_OPENSBI_CUSTOM_TARBALL_LOCATION))
OPENSBI_SITE = $(patsubst %/,%,$(dir $(OPENSBI_TARBALL)))
OPENSBI_SOURCE = $(notdir $(OPENSBI_TARBALL))
else ifeq ($(BR2_TARGET_OPENSBI_CUSTOM_GIT),y)
OPENSBI_SITE = $(call qstrip,$(BR2_TARGET_OPENSBI_CUSTOM_REPO_URL))
OPENSBI_SITE_METHOD = git
else
# Handle official OpenSBI versions
OPENSBI_SITE = $(call github,riscv,opensbi,v$(OPENSBI_VERSION))
endif

OPENSBI_LICENSE = BSD-2-Clause
ifeq ($(BR2_TARGET_OPENSBI_LATEST_VERSION),y)
OPENSBI_LICENSE_FILES = COPYING.BSD
endif
OPENSBI_INSTALL_TARGET = NO
OPENSBI_INSTALL_STAGING = YES

ifeq ($(BR2_TARGET_OPENSBI)$(BR2_TARGET_OPENSBI_LATEST_VERSION),y)
BR_NO_CHECK_HASH_FOR += $(OPENSBI_SOURCE)
endif

OPENSBI_MAKE_ENV = \
	CROSS_COMPILE=$(TARGET_CROSS) \
	$(call qstrip,$(BR2_TARGET_OPENSBI_ADDITIONAL_VARIABLES))

OPENSBI_PLAT = $(call qstrip,$(BR2_TARGET_OPENSBI_PLAT))
ifneq ($(OPENSBI_PLAT),)
OPENSBI_MAKE_ENV += PLATFORM=$(OPENSBI_PLAT)
endif

ifeq ($(BR2_TARGET_OPENSBI_LINUX_PAYLOAD),y)
OPENSBI_DEPENDENCIES += linux
OPENSBI_MAKE_ENV += FW_PAYLOAD_PATH="$(BINARIES_DIR)/Image"
endif

ifeq ($(BR2_TARGET_OPENSBI_UBOOT_PAYLOAD),y)
OPENSBI_DEPENDENCIES += uboot
OPENSBI_MAKE_ENV += FW_PAYLOAD_PATH="$(BINARIES_DIR)/u-boot.bin"
ifeq ($(BR2_TARGET_OPENSBI_FW_FDT_PATH),y)
OPENSBI_MAKE_ENV += FW_FDT_PATH="$(BINARIES_DIR)/u-boot.dtb"
endif
endif

define OPENSBI_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(OPENSBI_MAKE_ENV) $(MAKE) -e -C $(@D)
endef

ifeq ($(BR2_TARGET_OPENSBI_INSTALL_DYNAMIC_IMG),y)
OPENSBI_INSTALL_IMAGES = YES
OPENSBI_FW_IMAGES += dynamic
endif

ifeq ($(BR2_TARGET_OPENSBI_INSTALL_JUMP_IMG),y)
OPENSBI_INSTALL_IMAGES = YES
OPENSBI_FW_IMAGES += jump
endif

ifeq ($(BR2_TARGET_OPENSBI_INSTALL_PAYLOAD_IMG),y)
OPENSBI_INSTALL_IMAGES = YES
OPENSBI_FW_IMAGES += payload
endif

ifneq ($(OPENSBI_PLAT),)
define OPENSBI_INSTALL_IMAGES_CMDS
	$(foreach f,$(OPENSBI_FW_IMAGES),\
		$(INSTALL) -m 0644 -D $(@D)/build/platform/$(OPENSBI_PLAT)/firmware/fw_$(f).bin \
			$(BINARIES_DIR)/fw_$(f).bin
		$(INSTALL) -m 0644 -D $(@D)/build/platform/$(OPENSBI_PLAT)/firmware/fw_$(f).elf \
			$(BINARIES_DIR)/fw_$(f).elf
	)
endef
endif

# libsbi.a is not a library meant to be linked in user-space code, but
# with bare metal code, which is why we don't install it in
# $(STAGING_DIR)/usr/lib
define OPENSBI_INSTALL_STAGING_CMDS
	$(INSTALL) -m 0644 -D $(@D)/build/lib/libsbi.a $(STAGING_DIR)/usr/share/opensbi/libsbi.a
endef

$(eval $(generic-package))


OPENSBI_OVERLAY_DIRS=$(TOPDIR)/../../buildroot-overlay/boot/opensbi/opensbi-1.4-overlay


$(OPENSBI_DIR)/.overlay_sync: $(OPENSBI_DIR)/.stamp_patched
$(OPENSBI_DIR)/.stamp_configured:  $(OPENSBI_DIR)/.overlay_sync
$(OPENSBI_DIR)/.stamp_dotconfig:  $(OPENSBI_DIR)/.overlay_sync

# The rsync below never deletes, so removing a file from opensbi-1.4-overlay/
# would otherwise leave a stale copy stuck in $(OPENSBI_DIR) forever. This is
# the same gap tools/sync.mk's overlay-prune closes for the main overlay, but
# these files bypass BR_SRC_DIR entirely and land straight in this
# per-defconfig build dir, so that fix doesn't reach them. Diff the current
# overlay file list against the manifest saved by the previous sync and
# remove whatever dropped out. Has to be .PHONY, run on every make: a plain
# deletion just shrinks $(OPENSBI_OVERLAY_FS) with nothing left newer than
# .overlay_sync, so normal "prerequisite newer than target" staleness
# tracking would never notice it.
.PHONY: opensbi-overlay-prune
opensbi-overlay-prune: $(OPENSBI_DIR)/.stamp_patched
	@cd $(OPENSBI_OVERLAY_DIRS) && find . -type f | sed 's#^\./##' | LC_ALL=C sort > $(OPENSBI_DIR)/.overlay_manifest.new
	@if [ -f $(OPENSBI_DIR)/.overlay_manifest ]; then \
		LC_ALL=C comm -23 $(OPENSBI_DIR)/.overlay_manifest $(OPENSBI_DIR)/.overlay_manifest.new | while read -r f; do \
			[ -e "$(OPENSBI_DIR)/$$f" ] || continue; \
			echo "opensbi: remove stale overlay file $$f"; \
			rm -f "$(OPENSBI_DIR)/$$f"; \
		done; \
	fi
	@mv $(OPENSBI_DIR)/.overlay_manifest.new $(OPENSBI_DIR)/.overlay_manifest

$(OPENSBI_DIR)/.overlay_sync:$(TOPDIR)/../.opensbi_overlay_sync  $(OPENSBI_DIR)/.stamp_patched | opensbi-overlay-prune
	rsync -a $(OPENSBI_OVERLAY_DIRS)/ $(OPENSBI_DIR)/
	touch $@
