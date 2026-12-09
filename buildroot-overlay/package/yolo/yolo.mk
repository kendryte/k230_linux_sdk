# 元包设计：应用源码在仓库（构建期 rsync 进构建目录），kmodel 数据是镜像上的
# tarball，二者都不定义为主 SOURCE/SITE。无 SITE 时 SITE_METHOD 为空，不会进
# SITE_METHOD=local 的 override 分支（那个分支整体跳过 download，EXTRA_DOWNLOADS
# 根本不会下载），数据走 EXTRA_DOWNLOADS 完整 URL，照样有 hash 校验、
# make yolo-source 预取和 primary site 镜像探测。
# 数据升级 runbook：换 YOLO_DATA_TARBALL 文件名 + yolo.hash 加新条目 + 上传
# 镜像后，必须 make yolo-dirclean——无版本号可 bump，构建目录固定，stamp
# 不会因数据变化自动失效。
YOLO_DATA_TARBALL = yolo-20260416.tar.gz
YOLO_EXTRA_DOWNLOADS = https://download.kendryte.com/k230/downloads/dl/yolo/$(YOLO_DATA_TARBALL)

YOLO_DEPENDENCIES += libmmz libnncase gsl-lite

ifeq ($(BR2_PACKAGE_OPENCV4),y)
YOLO_DEPENDENCIES += opencv4 display vvcam
endif

# 源码目录在解析期固化为具体路径（pkgdir 是 MAKEFILE_LIST 派生的递归变量，
# recipe 运行期取值不可靠）
YOLO_REPO_DIR := $(realpath $(TOPDIR))/package/yolo

define yolo_rsync_source
	mkdir -p $(@D)
	rsync -au --chmod=u=rwX,go=rX $(RSYNC_VCS_EXCLUSIONS) \
		--exclude='*.mk' --exclude='*.hash' --exclude='Config.in' \
		$(YOLO_REPO_DIR)/ $(@D)/
endef

# tarball 是扁平布局（kmodel/test.jpg 无顶层目录），直接解进 utils/，
# CMakeLists 的 install(DIRECTORY utils/ ...) 无需改动
define YOLO_EXTRACT_CMDS
	$(call yolo_rsync_source)
	mkdir -p $(@D)/utils
	$(call suitable-extractor,$(YOLO_DATA_TARBALL)) $(YOLO_DL_DIR)/$(YOLO_DATA_TARBALL) | \
		$(TAR) -C $(@D)/utils $(TAR_OPTIONS) -
endef

# rebuild 不重跑 extract：改源码后 make yolo-rebuild 的增量同步靠 PRE_BUILD
# 钩子（rsync 幂等，与 extract 里那遍双跑无副作用）
YOLO_PRE_BUILD_HOOKS += yolo_rsync_source

define YOLO_BUILD_DEB
	# 创建目录
	mkdir -p $(@D)/deb/DEBIAN
	mkdir -p $(@D)/deb/app/

	# 拷贝应用
	$(call COPYFILE,$(TARGET_DIR)/root/app/yolo,$(@D)/deb/root/app/)

	# 写 control 文件
	echo "Package: k230-yolo"        >  $(@D)/deb/DEBIAN/control
	echo "Version: 1.0"              >> $(@D)/deb/DEBIAN/control
	echo "Section: base"             >> $(@D)/deb/DEBIAN/control
	echo "Priority: optional"        >> $(@D)/deb/DEBIAN/control
	echo "Architecture: riscv64"     >> $(@D)/deb/DEBIAN/control
	echo "Maintainer: K230 Dev <dev@example.com>" >> $(@D)/deb/DEBIAN/control
	echo "Description: YOLO application for K230" >> $(@D)/deb/DEBIAN/control

	# 打包
	mkdir -p $(BINARIES_DIR)/deb
	dpkg -b $(@D)/deb $(BINARIES_DIR)/deb/$(call LOWERCASE,k230-$(PKG)).deb
endef

YOLO_POST_INSTALL_TARGET_HOOKS += YOLO_BUILD_DEB

$(eval $(cmake-package))
