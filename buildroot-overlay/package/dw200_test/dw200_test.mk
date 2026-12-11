################################################################################
#
# dw200_test
#
################################################################################

DW200_TEST_SITE = "$(realpath $(TOPDIR))/package/dw200_test/src"
DW200_TEST_SITE_METHOD = local
DW200_TEST_LICENSE = GPL-2.0
DW200_TEST_INSTALL_TARGET = YES
DW200_TEST_SUPPORTS_IN_SOURCE_BUILD = NO

DW200_TEST_DEPENDENCIES += libdrm linux

# The driver ABI lives in the kernel tree; take it from there rather than
# keeping a second copy that can drift.
define DW200_TEST_INSTALL_UAPI_HEADER
	$(INSTALL) -D -m 0644 $(LINUX_DIR)/include/uapi/linux/k230_dw200.h \
		$(STAGING_DIR)/usr/include/linux/k230_dw200.h
endef

DW200_TEST_PRE_CONFIGURE_HOOKS += DW200_TEST_INSTALL_UAPI_HEADER

$(eval $(cmake-package))
