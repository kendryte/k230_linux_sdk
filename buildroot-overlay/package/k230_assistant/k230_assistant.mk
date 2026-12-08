################################################################################
#
# k230_assistant
#
################################################################################

K230_ASSISTANT_VERSION = 20251208
K230_ASSISTANT_SITE = https://download.kendryte.com/k230/downloads/dl
K230_ASSISTANT_SOURCE = k230_assistant-$(K230_ASSISTANT_VERSION).tar.gz
K230_ASSISTANT_DEPENDENCIES = alsa-lib cjson libcurl opus webrtc-audio-processing
K230_ASSISTANT_INSTALL_TARGET = YES

define K230_ASSISTANT_INSTALL_CONFIG
	$(INSTALL) -D -m 0755 $(@D)/src/k230_assistant.elf $(TARGET_DIR)/root/app/k230_assistant/k230_assistant.elf
	$(INSTALL) -D -m 0644 $(@D)/config/config.json $(TARGET_DIR)/root/app/k230_assistant/config.json
endef
K230_ASSISTANT_POST_INSTALL_TARGET_HOOKS += K230_ASSISTANT_INSTALL_CONFIG

$(eval $(cmake-package))
