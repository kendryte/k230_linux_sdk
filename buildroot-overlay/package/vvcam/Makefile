# SPDX-License-Identifier: GPL-2.0

ccflags-y	+= -g
ccflags-y	+= -DVVCAM_ISP0_BASE=0x90000000
ccflags-y	+= -DVVCAM_ISP_REG_SIZE=0x10000
ccflags-y	+= -DVVCAM_ISP0_IRQ=129
ccflags-y	+= -DVVCAM_ISP0_MI_IRQ=127
ccflags-y	+= -DVVCAM_ISP0_FE_IRQ=128
ccflags-y	+= -DVVCAM_PLATFORM_REGISTER
ccflags-y	+= -DVVCAM_ISP_DEV_MAX=1
ccflags-y	+= -I$(src)/drivers/include
ccflags-y	+= -I$(src)/drivers/isp/v4l2
ccflags-y	+= -I$(src)/drivers/isp/ctrl
ccflags-y	+= -I$(src)/drivers/sensor
ccflags-y	+= -I$(src)/include

ifeq ($(BR2_PACKAGE_VVCAM_DEF_SENSOR), ov5647)
ccflags-y += -DBR2_PACKAGE_VVCAM_DEF_SENSOR_OV5647
else ifeq ($(BR2_PACKAGE_VVCAM_DEF_SENSOR), gc2093)
ccflags-y += -DBR2_PACKAGE_VVCAM_DEF_SENSOR_GC2093
else ifeq ($(BR2_PACKAGE_VVCAM_DEF_SENSOR), gc2053)
ccflags-y += -DBR2_PACKAGE_VVCAM_DEF_SENSOR_GC2053
else ifeq ($(BR2_PACKAGE_VVCAM_DEF_SENSOR), imx335)
ccflags-y += -DBR2_PACKAGE_VVCAM_DEF_SENSOR_IMX335
endif

ccflags-y	+= -DVVCAM_ISP1_BASE=0x90000000
ccflags-y	+= -DVVCAM_ISP1_IRQ=129
ccflags-y	+= -DVVCAM_ISP1_MI_IRQ=127
ccflags-y	+= -DVVCAM_ISP1_FE_IRQ=128
ccflags-y	+= -DVVCAM_TPG0=0xDE308300
ccflags-y	+= -DVVCAM_TPG1=0xDE308300
ccflags-y	+= -DVVCAM_TPG_SIZE=0x4
ccflags-y	+= -DISP_AE_V3 -I$(src)/drivers/isp/ctrl/ae/ae_v3
ccflags-y	+= -DISP_AWB_V3 -I$(src)/drivers/isp/ctrl/awb/awb_v3
ccflags-y	+= -DISP_AF_V3 -I$(src)/drivers/isp/ctrl/af/af_v3
ccflags-y	+= -DISP_BLS -I$(src)/drivers/isp/ctrl/bls/bls
ccflags-y	+= -DISP_CCM -I$(src)/drivers/isp/ctrl/ccm/ccm
ccflags-y	+= -DISP_DPCC -I$(src)/drivers/isp/ctrl/dpcc/dpcc
ccflags-y	+= -DISP_GE -I$(src)/drivers/isp/ctrl/ge/ge
ccflags-y	+= -DISP_LSC_V3 -I$(src)/drivers/isp/ctrl/lsc/lsc_v3
ccflags-y	+= -DISP_WB -I$(src)/drivers/isp/ctrl/wb/wb
ccflags-y	+= -DISP_DG -I$(src)/drivers/isp/ctrl/dg/dg
ccflags-y	+= -DISP_CPROC -I$(src)/drivers/isp/ctrl/cproc/cproc
ccflags-y	+= -DISP_EE_V2 -I$(src)/drivers/isp/ctrl/ee/ee_v2
ccflags-y	+= -DISP_GC_V2 -I$(src)/drivers/isp/ctrl/gc/gc_v2
ccflags-y	+= -DISP_AFM_V1 -I$(src)/drivers/isp/ctrl/afm/afm_v1
ccflags-y	+= -DISP_DMSC_V2 -I$(src)/drivers/isp/ctrl/dmsc/dmsc_v2
ccflags-y	+= -DISP_EXP_V2 -I$(src)/drivers/isp/ctrl/exp/exp_v2
ccflags-y	+= -I$(src)/drivers/isp/ctrl/sensor/sensor
ccflags-y	+= -I$(src)/drivers/isp/ctrl/exposure

vvcam_mipi-objs := drivers/vicap/vvcam_mipi_driver.o drivers/vicap/k230_csi.o drivers/vicap/k230_vi.o
obj-m += vvcam_mipi.o

vvcam_isp-objs := drivers/isp/legacy/vvcam_isp_driver.o drivers/isp/legacy/vvcam_isp_hal.o \
	drivers/isp/legacy/vvcam_isp_procfs.o drivers/isp/legacy/vvcam_event.o
obj-m += vvcam_isp.o

vvcam_vb-objs := drivers/vb/vvcam_vb_platform.o drivers/vb/vvcam_cma.o drivers/vb/vvcam_vb_driver.o \
	drivers/vb/vvcam_vb_procfs.o drivers/vb/vvcam_mmz.o
obj-m += vvcam_vb.o

vvcam_isp_subdev-objs := drivers/isp/v4l2/vvcam_isp_procfs.o
vvcam_isp_subdev-objs += drivers/isp/v4l2/vvcam_isp_event.o
vvcam_isp_subdev-objs += drivers/isp/v4l2/vvcam_isp_platform.o
vvcam_isp_subdev-objs += drivers/isp/v4l2/vvcam_isp_driver.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/vvcam_isp_ctrl.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/ee/ee_v2/vvcam_isp_ee.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/lsc/lsc_v3/vvcam_isp_lsc.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/dpcc/dpcc/vvcam_isp_dpcc.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/exp/exp_v2/vvcam_isp_exp.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/afm/afm_v1/vvcam_isp_afm.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/ge/ge/vvcam_isp_ge.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/cproc/cproc/vvcam_isp_cproc.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/wb/wb/vvcam_isp_wb.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/dmsc/dmsc_v2/vvcam_isp_dmsc.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/gc/gc_v2/vvcam_isp_gc.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/dg/dg/vvcam_isp_dg.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/af/af_v3/vvcam_isp_af.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/ae/ae_v3/vvcam_isp_ae.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/ccm/ccm/vvcam_isp_ccm.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/bls/bls/vvcam_isp_bls.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/awb/awb_v3/vvcam_isp_awb.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/sensor/sensor/vvcam_isp_sensor.o
vvcam_isp_subdev-objs += drivers/isp/ctrl/exposure/vvcam_isp_exposure.o
obj-m += vvcam_isp_subdev.o

vvcam_video-objs := drivers/video/vvcam_video_platform.o drivers/video/vvcam_video_register.o \
	drivers/video/vvcam_video_event.o drivers/video/vvcam_video_m2m_register.o \
	drivers/video/vvcam_video_driver.o
obj-m += vvcam_video.o

include $(src)/drivers/sensor/Kbuild
