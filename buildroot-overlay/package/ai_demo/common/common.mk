COMMON_INSTALL_STAGING = YES
COMMON_INSTALL_TARGET = NO


# 数据源为完整大包的裁剪版（仅含各 demo 实际引用的文件，由
# tools/download/gen_kmodel_min_dl.py 从 kmodel_v<ver>.tgz 生成，
# 覆盖全部 demo 引用，含 tts_zh 子目录引用与 fonts）。
# 升级流程：新版大包放入 dl/common/ → python3 tools/download/gen_kmodel_min_dl.py
# （重新生成同名 kmodel_v<ver>_min.tgz，内容变更直接覆盖；本地 dl 缓存旧文件
#  时删掉重下）→ 上传 dl/common/kmodel_v<ver>_min.tgz 到两个镜像的
# downloads/kmodel/ 下 → 更新 common.hash → make common-dirclean 后重装
# （文件名不变 SOURCE 不用动；demo 安装实时读 ../common 数据，无需逐个 dirclean）
COMMON_SITE := https://download.kendryte.com/k230/downloads/kmodel

COMMON_SOURCE := kmodel_v2.11.0_min.tgz
COMMON_DEPENDENCIES += libmmz libnncase gsl-lite


ifeq ($(BR2_PACKAGE_OPENCV4), y)
	COMMON_DEPENDENCIES += opencv4 display vvcam
endif


COMMON_LOCAL_SRC := $(call qstrip,$(pkgdir))



# Generate a tarball if one does not already exist.
define COMMON_DOWNLOAD_KMODE_FILE
	rsync -au --chmod=u=rwX,go=rX $($(PKG)_OVERRIDE_SRCDIR_RSYNC_EXCLUSIONS) $(RSYNC_VCS_EXCLUSIONS) $(COMMON_LOCAL_SRC)/ $(@D)
	mkdir -p $(@D)/shell;rsync -au --chmod=u=rwX,go=rX $($(PKG)_OVERRIDE_SRCDIR_RSYNC_EXCLUSIONS) $(RSYNC_VCS_EXCLUSIONS) package/ai_demo/shell $(@D)/
endef
COMMON_POST_DOWNLOAD_HOOKS += COMMON_DOWNLOAD_KMODE_FILE


$(eval $(cmake-package))
