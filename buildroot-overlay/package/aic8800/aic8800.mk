################################################################################
#
# aic8800
#
################################################################################

AIC8800_VERSION = 20241213
AIC8800_SITE = https://download.kendryte.com/k230/downloads/dl/aic8800/
AIC8800_SOURCE = aic8800-$(AIC8800_VERSION).tar.gz
AIC8800_INSTALL_STAGING = YES
AIC8800_INSTALL_TARGET = YES
AIC8800_SUPPORTS_IN_SOURCE_BUILD = NO


define AIC8800_INSTALL_TARGET_CMDS
	mkdir -p $(TARGET_DIR)/lib/firmware/
	mkdir -p $(TARGET_DIR)/etc/init.d/
	cp -rf $(@D)/fw/* $(TARGET_DIR)/lib/firmware/
endef

$(eval $(kernel-module))
$(eval $(generic-package))
