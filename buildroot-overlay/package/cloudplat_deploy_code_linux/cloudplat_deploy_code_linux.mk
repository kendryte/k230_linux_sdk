# 手动工具 build.sh（在线训练平台模型部署，8 个任务各一个 elf）的 buildroot 化：
# 无 SOURCE/SITE/VERSION，源码构建期 rsync 进构建目录（EXTRACT_CMDS 一次供
# configure，PRE_BUILD 钩子供 make <pkg>-rebuild 增量同步）。CMake 走
# CMakeLists.txt 的 buildroot 分支（toolchainfile 判定），8 个 elf 安装到
# /root/app/cloudplat_deploy_code_linux/。中文字体（结果绘制用）不随源码携带，
# 依赖 common 数据包，安装时从 ../common 取（原 utils/ 里的副本已从仓库删除）。
CLOUDPLAT_DEPLOY_CODE_LINUX_SUPPORTS_IN_SOURCE_BUILD = NO

CLOUDPLAT_DEPLOY_CODE_LINUX_DEPENDENCIES += common


define CLOUDPLAT_DEPLOY_CODE_LINUX_rsync_source
	mkdir -p $(@D)
	rsync -au --chmod=u=rwX,go=rX $(RSYNC_VCS_EXCLUSIONS) \
		--exclude='*.mk' --exclude='*.hash' --exclude='Config.in' \
		$(realpath $(TOPDIR))/package/cloudplat_deploy_code_linux/ $(@D)/
endef

define CLOUDPLAT_DEPLOY_CODE_LINUX_EXTRACT_CMDS
	$(call CLOUDPLAT_DEPLOY_CODE_LINUX_rsync_source)
endef

CLOUDPLAT_DEPLOY_CODE_LINUX_PRE_BUILD_HOOKS += CLOUDPLAT_DEPLOY_CODE_LINUX_rsync_source

CLOUDPLAT_DEPLOY_CODE_LINUX_DEPENDENCIES += libmmz libnncase gsl-lite

ifeq ($(BR2_PACKAGE_OPENCV4), y)
CLOUDPLAT_DEPLOY_CODE_LINUX_DEPENDENCIES += opencv4 display vvcam
endif

$(eval $(cmake-package))
