# 元包设计：应用源码在仓库（构建期 rsync 进构建目录），测试数据 tarball 在
# 镜像上，二者都不定义为主 SOURCE/SITE。无 SITE 时 SITE_METHOD 为空，不会进
# SITE_METHOD=local 的 override 分支（那个分支整体跳过 download，EXTRA_DOWNLOADS
# 根本不会下载），数据走 EXTRA_DOWNLOADS 完整 URL，照样有 hash 校验、
# make ai2d_kpu-source 预取和 primary site 镜像探测。
# 数据升级 runbook：换 AI2D_KPU_DATA_TARBALL 文件名 + ai2d_kpu.hash 加新条目 +
# 上传镜像后，必须 make ai2d_kpu-dirclean——无版本号可 bump，构建目录固定，
# stamp 不会因数据变化自动失效。
AI2D_KPU_DATA_TARBALL = ai2d_kpu-20240725.tar.gz
AI2D_KPU_EXTRA_DOWNLOADS = https://download.kendryte.com/k230/downloads/dl/ai2d_kpu/$(AI2D_KPU_DATA_TARBALL)

AI2D_KPU_DEPENDENCIES += libmmz libnncase

# extract 把输入凑齐：rsync 仓库源码 + 解数据 tarball（扁平布局，test.kmodel
# 等 fixture 直接进构建目录，INSTALL_TARGET_CMDS 引用路径无需改动）
define AI2D_KPU_EXTRACT_CMDS
	$(call ai2d_kpu_rsync_source)
	$(call suitable-extractor,$(AI2D_KPU_DATA_TARBALL)) $(AI2D_KPU_DL_DIR)/$(AI2D_KPU_DATA_TARBALL) | \
		$(TAR) -C $(@D) $(TAR_OPTIONS) -
endef

# 源码目录在解析期固化为具体路径（pkgdir 是 MAKEFILE_LIST 派生的递归变量，
# recipe 运行期取值不可靠）
AI2D_KPU_REPO_DIR := $(realpath $(TOPDIR))/package/ai2d_kpu

define ai2d_kpu_rsync_source
	mkdir -p $(@D)
	rsync -au --chmod=u=rwX,go=rX $(RSYNC_VCS_EXCLUSIONS) \
		--exclude='*.mk' --exclude='*.hash' --exclude='Config.in' \
		$(AI2D_KPU_REPO_DIR)/ $(@D)/
endef

# rebuild 不重跑 extract：改源码后 make ai2d_kpu-rebuild 的增量同步靠 PRE_BUILD
# 钩子（rsync 幂等，与 extract 里那遍双跑无副作用）
AI2D_KPU_PRE_BUILD_HOOKS += ai2d_kpu_rsync_source

define AI2D_KPU_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) CXX="$(TARGET_CXX)" CXXFLAGS="$(TARGET_CXXFLAGS)" -C $(@D)
endef

define AI2D_KPU_INSTALL_TARGET_CMDS
	mkdir -p $(TARGET_DIR)/root/app/ai2d_kpu
	$(INSTALL) -m 0755 $(@D)/ai2d_kpu.elf $(TARGET_DIR)/root/app/ai2d_kpu
	$(INSTALL) -m 0755 $(@D)/test.kmodel $(TARGET_DIR)/root/app/ai2d_kpu
	$(INSTALL) -m 0755 $(@D)/ai2d_input.bin $(TARGET_DIR)/root/app/ai2d_kpu
	$(INSTALL) -m 0755 $(@D)/input.bin $(TARGET_DIR)/root/app/ai2d_kpu
	$(INSTALL) -m 0755 $(@D)/result.bin $(TARGET_DIR)/root/app/ai2d_kpu
	$(INSTALL) -m 0755 $(@D)/run.sh $(TARGET_DIR)/root/app/ai2d_kpu
endef

$(eval $(generic-package))
