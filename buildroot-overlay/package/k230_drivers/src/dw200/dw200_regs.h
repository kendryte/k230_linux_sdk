/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Register map of the K230 DW200 video scale engine.
 *
 * Offsets are relative to the DW200 aperture at 0x90008000. Only the scale
 * engine half of the block is described here; the dewarp engine is not used.
 *
 * Copyright (c) 2025, Canaan Bright Sight Co., Ltd
 */
#ifndef _K230_DW200_REGS_H
#define _K230_DW200_REGS_H

#include <linux/bits.h>

/* --- top level --- */
#define VSE_REG_ID			0x0000
#define VSE_REG_CTRL			0x0004
#define VSE_REG_IN_SIZE			0x0008

#define VSE_CTRL_ENABLE			GENMASK(7, 0)	/* one bit per path */
#define VSE_CTRL_SOFT_RESET		BIT(8)
#define VSE_CTRL_INPUT_FORMAT		GENMASK(10, 9)
#define VSE_CTRL_INPUT_SELECT		GENMASK(13, 11)
#define VSE_CTRL_DMA_FRAME_START	BIT(14)
#define VSE_CTRL_CONFIG_UPDATE		BIT(15)
#define VSE_CTRL_AUTO_UPDATE		BIT(16)

/* Read the input frame straight from DDR instead of from the dewarp engine. */
#define VSE_INPUT_SELECT_DMA		5

#define VSE_IN_SIZE_H			GENMASK(12, 0)
#define VSE_IN_SIZE_V			GENMASK(28, 16)

/* --- resize block, one per path --- */
#define VSE_RSZ_BASE(c)			(0x0400 + (c) * 0x0100)
#define VSE_RSZ_CTRL			0x0000
#define VSE_RSZ_SCALE_HY		0x0004
#define VSE_RSZ_SCALE_HCB		0x0008
#define VSE_RSZ_SCALE_HCR		0x000c
#define VSE_RSZ_SCALE_VY		0x0010
#define VSE_RSZ_SCALE_VC		0x0014
#define VSE_RSZ_CROP_XDIR		0x0058
#define VSE_RSZ_CROP_YDIR		0x005c
#define VSE_RSZ_FORMAT_CONV		0x006c

#define VSE_RSZ_CTRL_SCALE_HY_ENABLE	BIT(0)
#define VSE_RSZ_CTRL_SCALE_HC_ENABLE	BIT(1)
#define VSE_RSZ_CTRL_SCALE_VY_ENABLE	BIT(2)
#define VSE_RSZ_CTRL_SCALE_VC_ENABLE	BIT(3)
#define VSE_RSZ_CTRL_SCALE_HY_UP	BIT(4)
#define VSE_RSZ_CTRL_SCALE_HC_UP	BIT(5)
#define VSE_RSZ_CTRL_SCALE_VY_UP	BIT(6)
#define VSE_RSZ_CTRL_SCALE_VC_UP	BIT(7)
#define VSE_RSZ_CTRL_CROP_ENABLE	BIT(8)
#define VSE_RSZ_CTRL_CONFIG_UPDATE	BIT(9)
#define VSE_RSZ_CTRL_AUTO_UPDATE	BIT(10)

#define VSE_CROP_START			GENMASK(12, 0)
#define VSE_CROP_END			GENMASK(28, 16)

#define VSE_FMTCONV_INPUT_FORMAT	GENMASK(1, 0)
#define VSE_FMTCONV_OUTPUT_FORMAT	GENMASK(4, 2)
#define VSE_FMTCONV_Y_FULL		BIT(5)
#define VSE_FMTCONV_CBCR_FULL		BIT(6)
#define VSE_FMTCONV_422NOCOSITED	BIT(7)
#define VSE_FMTCONV_EXPAND_8TO10	BIT(8)
#define VSE_FMTCONV_PACK		BIT(10)

/* --- memory interface --- */
#define VSE_REG_MI_CTRL			0x0800
#define VSE_MI_CTRL_PATH0		BIT(0)
#define VSE_MI_CTRL_PATH1		BIT(1)
#define VSE_MI_CTRL_PATH2		BIT(2)
#define VSE_MI_CTRL_RDMA_ENABLE		BIT(3)
#define VSE_MI_CTRL_RDMA_START		BIT(4)

/* The three write paths are not evenly spaced. */
#define VSE_MI_BASE(c)			((c) == 0 ? 0x0810 : ((c) == 1 ? 0x08b0 : 0x0950))
#define VSE_MI_CTRL_PATH		0x0000
#define VSE_MI_FMT			0x0004
#define VSE_MI_Y_BASE_ADDR_INIT		0x0014
#define VSE_MI_Y_SIZE_INIT		0x0018
#define VSE_MI_Y_OFFSET_COUNT_INIT	0x001c
#define VSE_MI_Y_LENGTH			0x0020
#define VSE_MI_Y_PIC_WIDTH		0x0024
#define VSE_MI_Y_PIC_HEIGHT		0x0028
#define VSE_MI_Y_PIC_SIZE		0x002c
#define VSE_MI_CB_BASE_ADDR_INIT	0x0030
#define VSE_MI_CB_SIZE_INIT		0x0034
#define VSE_MI_CR_BASE_ADDR_INIT	0x003c
#define VSE_MI_CR_SIZE_INIT		0x0040

#define VSE_MI_PATH_PINGPONG		BIT(0)
#define VSE_MI_PATH_AUTO_UPDATE		BIT(1)
#define VSE_MI_PATH_SKIP		BIT(2)
#define VSE_MI_PATH_CONFIG_UPDATE	BIT(3)
#define VSE_MI_PATH_INIT_BASE_EN	BIT(4)
#define VSE_MI_PATH_INIT_OFFSET_EN	BIT(5)

#define VSE_MI_FMT_WR_YUV_10BIT		BIT(0)
#define VSE_MI_FMT_WR_YUV_FMT		GENMASK(2, 1)
#define VSE_MI_FMT_WR_YUV_STR		GENMASK(4, 3)
#define VSE_MI_FMT_WR_FMT_ALIGNED	BIT(5)
#define VSE_MI_FMT_WORD_ALIGNED		BIT(9)

/* --- DDR read path, used when VSE_CTRL_INPUT_SELECT is VSE_INPUT_SELECT_DMA --- */
#define VSE_REG_DMA_CTRL		0x09e8
#define VSE_DMA_CTRL_SOFT_UPD		BIT(0)
#define VSE_DMA_CTRL_SOFT_RST		BIT(1)
#define VSE_DMA_CTRL_FRAME_START	BIT(2)

#define VSE_REG_DMA_FORMAT		0x09ec
#define VSE_DMA_FMT_RD_YUV_10BIT	BIT(0)
#define VSE_DMA_FMT_RD_YUV_FMT		GENMASK(2, 1)
#define VSE_DMA_FMT_RD_YUV_STR		GENMASK(4, 3)
#define VSE_DMA_FMT_RD_FMT_ALIGNED	BIT(5)
#define VSE_DMA_FMT_WORD_ALIGNED	BIT(9)
#define VSE_DMA_FMT_RD_IMG_HSIZE_BN	GENMASK(29, 16)

#define VSE_REG_DMA_Y_PIC_WIDTH		0x09f0
#define VSE_REG_DMA_Y_PIC_HEIGHT	0x09f4
#define VSE_REG_DMA_Y_PIC_STRIDE	0x09f8
#define VSE_REG_Y_PIC_START_ADDR	0x09fc
#define VSE_REG_CB_PIC_START_ADDR	0x0a00
#define VSE_REG_CR_PIC_START_ADDR	0x0a04

/* --- AXI bus tuning --- */
#define VSE_REG_MI0_BUS_CONFIG		0x0a20
#define VSE_REG_MI0_BUS_ID		0x0a24
#define VSE_REG_MI0_BUS_TIME_OUT	0x0a28
#define VSE_REG_MI1_BUS_CONFIG		0x0a30
#define VSE_REG_MI1_BUS_ID		0x0a34
#define VSE_REG_MI1_BUS_TIME_OUT	0x0a38

/*
 * 16 beat bursts, 8 outstanding write ids starting at 1, and the longest
 * watchdog the bus unit accepts. The masters stay idle until these are set.
 */
#define DW200_MI_BUS_ID			0x01000108
#define DW200_MI0_BUS_CONFIG		0x001000fa
#define DW200_MI1_BUS_CONFIG		0x100000fa
#define DW200_MI_BUS_TIME_OUT		0x924c5214

/* --- interrupts --- */
#define VSE_REG_MI_IMSC			0x0a40
#define VSE_REG_MI_IMSC1		0x0a44
#define VSE_REG_MI_MSI			0x0a50
#define VSE_REG_MI_MSI1			0x0a54
#define VSE_REG_MI_ICR			0x0a58
#define VSE_REG_MI_ICR1			0x0a5c

#define VSE_ISR_MI0_FRAME_END		BIT(0)
#define VSE_ISR_MI1_FRAME_END		BIT(1)
#define VSE_ISR_MI2_FRAME_END		BIT(2)
#define VSE_ISR_DMA_YCBCR_READY		BIT(12)
/*
 * Raised when the input reader has consumed the whole source frame. A cropped
 * channel finishes writing before that happens, so this is the only bit that
 * says the engine is free again.
 */
#define VSE_ISR_DMA_READ_DONE		BIT(13)

#define VSE_FRAME_IRQ_MASK		GENMASK(2, 0)
#define VSE_IRQ_MASK			(VSE_FRAME_IRQ_MASK | \
					 VSE_ISR_DMA_YCBCR_READY | \
					 VSE_ISR_DMA_READ_DONE)
#define VSE_ERROR_IRQ_MASK		GENMASK(5, 0)

#endif /* _K230_DW200_REGS_H */
