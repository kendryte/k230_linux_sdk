# canaan_plane.c includes "k230-gdma.h" and calls canaan_gdma_rotate_sync(),
# both defined in the sibling gdma/ directory - same merged build, so no
# cross-package BUILD_DIR/KBUILD_EXTRA_SYMBOLS plumbing is needed, just
# point the compiler at the sibling directory for the header.
ccflags-y += -I$(src)/../gdma

canaan-drm-y := \
		canaan_drv.o \
		canaan_vo.o \
		canaan_crtc.o \
		canaan_plane.o \
		canaan_phy.o \
		canaan_dsi.o

obj-$(CONFIG_DRM_CANAAN) += canaan-drm.o
