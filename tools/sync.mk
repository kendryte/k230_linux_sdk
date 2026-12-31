
BR_TAR_NAME=$(BR_NAME).tar.xz

BR_SITES = $(BR2_PRIMARY_SITE)  \
			https://buildroot.org/downloads/

BR_SITES_FOR_DL =  $(addprefix  -u https+, $(BR_SITES))

BR_OVERLAY_FS:=$(shell find $(BR_OVERLAY_DIR) -type f -a -not -path  *u-boot-2022.10-overlay*  -a -not -path *linux-6.6.22*  -not -name .overlay_sync)
UBOOT_OVERLAY_FS:=$(shell find $(BR_OVERLAY_DIR)/boot/uboot/u-boot-2022.10-overlay/  -type f )
#LINUX_OVERLAY_FS=$(shell find $(BR_OVERLAY_DIR)/linux/linux-6.6.22-overlay/  -type f )

OPENSBI_OVERLAY_FS:=$(shell find $(BR_OVERLAY_DIR)/boot/opensbi/opensbi-1.4-overlay/  -type f )


$(BR_OVERLAY_FS)  $(UBOOT_OVERLAY_FS) :
	@:
$(BR_SRC_DIR)/.download_extract:
	@mkdir -p output  $(dir $(BR_SRC_DIR)) dl
	@BUILD_DIR=$(CURDIR)/output/ ./tools/download/dl-wrapper  -f $(BR_TAR_NAME) -H tools/download/buildroot.hash -o  dl/$(BR_TAR_NAME) $(BR_SITES_FOR_DL)  --
	@rm -rf $(BR_SRC_DIR)/ ; tar -xf dl/$(BR_TAR_NAME) -C $(dir $(BR_SRC_DIR))  ;   rm -rf $(BR_SRC_DIR)/package/python3;  rm -rf $(BR_SRC_DIR)/package/ffmpeg;
	@touch $@

# $(error $(BR_OVERLAY_FS))
$(BR_SRC_DIR)/.overlay_sync: $(BR_SRC_DIR)/.download_extract $(BR_OVERLAY_FS)
	rsync -a  $(BR_OVERLAY_DIR)/ $(BR_SRC_DIR)/ --exclude "*-overlay"  --exclude "linux-6.6.22"
	@touch $@

# rsync -a never deletes, so renaming/removing a file in the overlay leaves a
# stale copy behind in BR_SRC_DIR forever (e.g. two linux/*.patch covering the
# same change can both end up applied, and fail to patch). We can't just add
# --delete to the rsync above: BR_SRC_DIR also holds plain upstream Buildroot
# files the overlay never touches (most of package/, arch/, etc.), and
# --delete would wipe those too. Instead, diff the current overlay file list
# against the manifest saved by the previous sync: a path that dropped out of
# it was renamed/removed in the overlay, so its stale copy here needs to go
# too. This has to be a .PHONY step run on every `make`, not a target keyed
# off $(BR_OVERLAY_FS): a plain deletion just shrinks that prerequisite list
# with no file left newer than .overlay_sync, so it would never be noticed by
# make's normal "prerequisite newer than target" staleness check.
.PHONY: overlay-prune
overlay-prune: $(BR_SRC_DIR)/.download_extract
	@cd $(BR_OVERLAY_DIR) && find . \( -type d \( -name "*-overlay" -o -name "linux-6.6.22" \) -prune \) -o -type f -print | sed 's#^\./##' | LC_ALL=C sort > $(CURDIR)/$(BR_SRC_DIR)/.overlay_manifest.new
	@if [ -f $(BR_SRC_DIR)/.overlay_manifest ]; then \
		LC_ALL=C comm -23 $(BR_SRC_DIR)/.overlay_manifest $(BR_SRC_DIR)/.overlay_manifest.new | while read -r f; do \
			[ -e "$(BR_SRC_DIR)/$$f" ] || continue; \
			echo "sync: remove stale overlay file $$f"; \
			rm -f "$(BR_SRC_DIR)/$$f"; \
		done; \
	fi
	@mv $(BR_SRC_DIR)/.overlay_manifest.new $(BR_SRC_DIR)/.overlay_manifest

output/.uboot_overlay_sync:$(UBOOT_OVERLAY_FS)
	mkdir -p $(@D);touch $@

# output/.linux_overlay_sync:$(LINUX_OVERLAY_FS)
# 	mkdir -p $(@D);touch $@

output/.opensbi_overlay_sync:$(OPENSBI_OVERLAY_FS)
	mkdir -p $(@D);touch $@

.PHONY:sync
sync :$(BR_SRC_DIR)/.overlay_sync  output/.uboot_overlay_sync  output/.opensbi_overlay_sync  overlay-prune
	@:
