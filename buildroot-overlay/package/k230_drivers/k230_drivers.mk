################################################################################
#
# k230_drivers
#
################################################################################

K230_DRIVERS_SITE = $(realpath $(TOPDIR))"/package/k230_drivers/src"
K230_DRIVERS_SITE_METHOD = local
K230_DRIVERS_SUPPORTS_IN_SOURCE_BUILD = NO

# Each of these drivers' own Makefile still gates its module on the Kconfig
# symbol it had in-tree (obj-$(CONFIG_FOO) := ...), unchanged from the
# in-tree copy it was moved out of. The kernel's own .config now disables
# all of them (see board/canaan/k230-soc/fragment/linux.fragment), so force
# the enabled ones back on here, for this out-of-tree build only, via the
# make command line - same approach vvcam uses for its own Kconfig symbols.
ifeq ($(BR2_PACKAGE_K230_DRIVERS_AUDIO),y)
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_SND_SOC_CANAAN_K230_AUDIO=m
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_SND_SOC_CANAAN_K230_INNO=m
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_SND_SOC_CANAAN_K230_PDM=m
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_CANAAN_SND_DESIGNWARE_I2S=m
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_CANAAN_SND_DESIGNWARE_PCM=y
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_SND_SOC_K230_INNO=m
endif

ifeq ($(BR2_PACKAGE_K230_DRIVERS_GDMA),y)
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_SOC_K230_GDMA=m
endif

ifeq ($(BR2_PACKAGE_K230_DRIVERS_DRM),y)
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_DRM_CANAAN=m
endif

ifeq ($(BR2_PACKAGE_K230_DRIVERS_DW200),y)
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_K230_DW200_DRIVER=m
endif

ifeq ($(BR2_PACKAGE_K230_DRIVERS_GNNE),y)
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_K230_GNNE_DRIVER=m
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_K230_AI2D_DRIVER=m
endif

ifeq ($(BR2_PACKAGE_K230_DRIVERS_PANEL_CANAAN),y)
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_DRM_PANEL_CANAAN_UNIVERSAL=m
endif

ifeq ($(BR2_PACKAGE_K230_DRIVERS_VPU),y)
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_VPU_CANAAN=m
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_VPU_CANAAN_PRINT_FILE=y
endif

ifeq ($(BR2_PACKAGE_K230_DRIVERS_NOC),y)
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_K230_DRIVERS_NOC=m
endif

ifeq ($(BR2_PACKAGE_K230_DRIVERS_NONAI2D),y)
K230_DRIVERS_MODULE_MAKE_OPTS += CONFIG_K230_DRIVERS_NONAI2D=m

K230_DRIVERS_INSTALL_STAGING = YES
define K230_DRIVERS_INSTALL_STAGING_CMDS
	$(INSTALL) -D -m 0644 $(@D)/nonai2d/nonai2d-v4l2-controls.h \
		$(STAGING_DIR)/usr/include/nonai2d-v4l2-controls.h
endef
endif

$(eval $(kernel-module))
$(eval $(generic-package))
