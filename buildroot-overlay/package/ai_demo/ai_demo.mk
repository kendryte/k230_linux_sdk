#dir_lo dir_up
# demo 包不定义 SITE/SOURCE/VERSION：构建目录与 PROJECT_NAME 均为纯 <demo>，
# 安装路径 /root/app/<demo>/ 不带版本。源码构建期 rsync 进构建目录：EXTRACT_CMDS
# 内一次（configure 要先读 CMakeLists），PRE_BUILD 钩子一次供 make <demo>-rebuild
# 增量同步（rsync -au 幂等，双跑无副作用）。模型/图片等数据由 common 包下载
# 解压到 build/common/kmodel/ai_poc/，各 demo 经 ai_demo_app.cmake 的
# ${AIDEMO_*_DIR} 相对路径引用，数据升级只需 make common-dirclean 后重装。
define ai_mk_common
$(2)_SUPPORTS_IN_SOURCE_BUILD = NO

define $(1)_rsync_source
	mkdir -p $$(@D)
	rsync -au --chmod=u=rwX,go=rX $$(RSYNC_VCS_EXCLUSIONS) \
		--exclude='*.mk' --exclude='*.hash' --exclude='Config.in' \
		$(realpath $(TOPDIR))/package/ai_demo/$(1)/ $$(@D)/
endef

define $(2)_EXTRACT_CMDS
	$$(call $(1)_rsync_source)
endef

$(2)_PRE_BUILD_HOOKS += $(1)_rsync_source

$(2)_DEPENDENCIES += libmmz libnncase gsl-lite

ifeq ($(BR2_PACKAGE_COMMON),y)
	$(2)_DEPENDENCIES += common
endif

ifeq ($(BR2_PACKAGE_OPENCV4), y)
	$(2)_DEPENDENCIES += opencv4 display vvcam
endif

endef


AI_DEMO_MKF_COMMON=$(eval $(call ai_mk_common,$(pkgname),$(call UPPERCASE,$(pkgname))) ) \
					$(eval $(cmake-package))

include $(sort $(wildcard package/ai_demo/*/*.mk))
