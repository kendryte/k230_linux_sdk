// SPDX-License-Identifier: GPL-2.0
/*
 * K230 DW200 video scale engine driver.
 *
 * The DW200 block at 0x90008000 holds a dewarp engine (DWE) and a video scale
 * engine (VSE). This driver drives the VSE alone, with VSE_CTRL.input_select
 * set to 5 so the engine fetches its input frame straight from DDR instead of
 * from the DWE. In that mode it is a plain DDR to DDR scaler: one input frame
 * in, up to three independently cropped, scaled and format converted frames
 * out. The DWE half of the block is never touched.
 *
 * Frame memory is always imported from dma-buf. The driver allocates none of
 * it, which is what keeps the decode -> scale -> display path free of copies.
 *
 * Copyright (c) 2025, Canaan Bright Sight Co., Ltd
 */
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/dma-buf.h>
#include <linux/fs.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/reset.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/soc/canaan/k230-dma-addr.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#include "k230_dw200.h"

#include "dw200_regs.h"

#ifdef MODULE_IMPORT_NS
MODULE_IMPORT_NS(DMA_BUF);
#endif

#define DW200_DRV_NAME "k230-dw200"

/*
 * SYSCTL clock gates. The Linux clock driver has no entries for the ISP
 * aperture, so the gates DW200 needs are opened here and never closed; ISP
 * shares some of them and must not be cut off behind its back.
 */
#define SYSCTL_ISP_CLKEN_CFG	0x64
#define DW200_CLK_GATES		(BIT(0)  | /* ISP cfg    */ \
				 BIT(12) | /* ISP        */ \
				 BIT(13) | /* ISP hclk   */ \
				 BIT(14) | /* ISP aclk   */ \
				 BIT(15) | /* DWE        */ \
				 BIT(16) | /* VSE        */ \
				 BIT(17) | /* ISP mcm    */ \
				 BIT(18) | /* DW hclk    */ \
				 BIT(19))  /* DW aclk    */

/* NoC port priority for the DW200 master. */
#define DW200_NOC_QOS_OFFSET	0x020c
#define DW200_NOC_QOS_VALUE	0x2

#define DW200_MAX_WIDTH		8191
#define DW200_MAX_HEIGHT	8191
#define DW200_DEFAULT_TIMEOUT_MS 1000

struct dw200_dmabuf {
	struct list_head list;
	int fd;
	struct dma_buf *dmabuf;
	struct dma_buf_attachment *attachment;
	struct sg_table *sgt;
	dma_addr_t phys;
};

struct dw200_dev {
	struct device *dev;
	void __iomem *regs;
	void __iomem *sysctl;
	void __iomem *noc;
	int irq;
	struct reset_control *rst;
	struct miscdevice misc;

	unsigned long open_flag;

	/* serialises configuration and frame submission */
	struct mutex lock;

	struct mutex dmabuf_lock;
	struct list_head dmabufs;

	struct dw200_config cfg;
	bool configured;
	bool need_program;
	/* per channel, per plane byte counts derived from @cfg */
	u32 plane_size[DW200_MAX_CHN][3];

	/* throwaway destination for channels the caller skips */
	void *scratch_cpu;
	dma_addr_t scratch_dma;
	size_t scratch_size;

	spinlock_t irq_lock;
	bool frame_running;
	/* set until the input reader reports it has finished the source frame */
	bool read_pending;
	u32 pending_mask;
	u32 done_mask;
	u32 error_mask;
	/* channels the caller asked for, a subset of the enabled paths */
	u32 report_mask;
	wait_queue_head_t wq;
};

static inline u32 dw200_rd(struct dw200_dev *d, u32 reg)
{
	return readl(d->regs + reg);
}

static inline void dw200_wr(struct dw200_dev *d, u32 reg, u32 val)
{
	writel(val, d->regs + reg);
}

/* ------------------------------------------------------------------ */
/* format helpers                                                      */
/* ------------------------------------------------------------------ */

/*
 * Code written into the format conversion block. Indexed by DW200_FMT_*.
 */
static u32 dw200_fmtconv_code(u32 format)
{
	static const u32 map[] = { 2, 2, 1, 3, 6, 6 };

	if (format >= ARRAY_SIZE(map))
		return 0;
	return map[format];
}

/* Memory interface write format and storage fields, indexed by DW200_FMT_*. */
static void dw200_mi_fmt_fields(u32 format, u32 *yuv_fmt, u32 *yuv_str)
{
	switch (format) {
	case DW200_FMT_YUV422SP:
		*yuv_fmt = 1;
		*yuv_str = 0;
		break;
	case DW200_FMT_YUV422I:
		*yuv_fmt = 1;
		*yuv_str = 1;
		break;
	case DW200_FMT_YUV420SP:
		*yuv_fmt = 0;
		*yuv_str = 0;
		break;
	case DW200_FMT_YUV444:
	case DW200_FMT_RGB888P:
		*yuv_fmt = 2;
		*yuv_str = 2;
		break;
	case DW200_FMT_RGB888:
		*yuv_fmt = 2;
		*yuv_str = 1;
		break;
	default:
		*yuv_fmt = 0;
		*yuv_str = 0;
		break;
	}
}

static u32 dw200_default_stride(u32 format, u32 width)
{
	u32 bpp = format == DW200_FMT_RGB888 ? 3 :
		  format == DW200_FMT_YUV422I ? 2 : 1;

	/*
	 * Samples per line, aligned, times the bytes each sample occupies.
	 * Aligning the sample count rather than the byte count keeps the
	 * stride a whole number of samples, which the write ports count
	 * lines in.
	 */
	return ALIGN(width, DW200_STRIDE_ALIGN) * bpp;
}

/* Byte count of each plane, given the line length in bytes. */
static void dw200_plane_sizes(u32 format, u32 stride, u32 height, u32 sizes[3])
{
	u32 pixels = stride * height;

	sizes[0] = 0;
	sizes[1] = 0;
	sizes[2] = 0;

	switch (format) {
	case DW200_FMT_YUV422SP:
		sizes[0] = pixels;
		sizes[1] = pixels;
		break;
	case DW200_FMT_YUV420SP:
		sizes[0] = pixels;
		sizes[1] = pixels / 2;
		break;
	case DW200_FMT_YUV444:
	case DW200_FMT_RGB888P:
		sizes[0] = pixels;
		sizes[1] = pixels;
		sizes[2] = pixels;
		break;
	case DW200_FMT_YUV422I:
	case DW200_FMT_RGB888:
		/* Packed, one plane; the stride already carries the bytes
		 * per sample. */
		sizes[0] = pixels;
		break;
	default:
		break;
	}
}

/*
 * 16.16 fixed point ratio the resize block expects. Downscale and upscale use
 * different forms; the +1 on the upscale branch is what the hardware wants.
 */
static u32 dw200_scale_factor(u32 source, u32 destination)
{
	if (source < 2 || destination < 2)
		return 0;
	if (destination >= source)
		return (65536 * (source - 1)) / (destination - 1);
	return ((65536 * (destination - 1)) / (source - 1)) + 1;
}

/* ------------------------------------------------------------------ */
/* register programming                                                */
/* ------------------------------------------------------------------ */

static void dw200_soft_reset(struct dw200_dev *d)
{
	u32 ctrl = dw200_rd(d, VSE_REG_CTRL);

	dw200_wr(d, VSE_REG_CTRL, ctrl | VSE_CTRL_SOFT_RESET);
}

static void dw200_arm_irq(struct dw200_dev *d)
{
	/*
	 * Clear anything left over before unmasking, or the stale status
	 * would be reported as this frame's completion. The clear has to be
	 * unconditional: the raw status latches while masked, but MSI only
	 * shows what the mask lets through, so clearing what MSI reports
	 * would leave exactly those stale bits behind.
	 */
	dw200_wr(d, VSE_REG_MI_ICR, ~0u);
	dw200_wr(d, VSE_REG_MI_ICR1, ~0u);
	dw200_wr(d, VSE_REG_MI_IMSC, VSE_IRQ_MASK);
	dw200_wr(d, VSE_REG_MI_IMSC1, VSE_ERROR_IRQ_MASK);
}

static void dw200_mask_irq(struct dw200_dev *d)
{
	dw200_wr(d, VSE_REG_MI_IMSC, 0);
	dw200_wr(d, VSE_REG_MI_IMSC1, 0);
	dw200_wr(d, VSE_REG_MI_ICR, ~0u);
	dw200_wr(d, VSE_REG_MI_ICR1, ~0u);
}

static void dw200_program_channel(struct dw200_dev *d, unsigned int i)
{
	const struct dw200_config *cfg = &d->cfg;
	const struct dw200_chn *chn = &cfg->chn[i];
	u32 rsz = VSE_RSZ_BASE(i);
	u32 mi = VSE_MI_BASE(i);
	u32 ctrl = VSE_RSZ_CTRL_CONFIG_UPDATE;
	u32 stride = chn->stride ? chn->stride :
				   dw200_default_stride(chn->format, chn->width);
	u32 src_w = cfg->in_width;
	u32 src_h = cfg->in_height;
	u32 dst_w = chn->width;
	u32 dst_h = chn->height;
	u32 crop_w, crop_h, val, yuv_fmt, yuv_str;

	if (!chn->enable) {
		dw200_wr(d, rsz + VSE_RSZ_CTRL, ctrl);
		return;
	}

	ctrl |= VSE_RSZ_CTRL_AUTO_UPDATE;

	crop_w = chn->crop.right - chn->crop.left + 1;
	crop_h = chn->crop.bottom - chn->crop.top + 1;
	if (crop_w > 1 && crop_h > 1) {
		ctrl |= VSE_RSZ_CTRL_CROP_ENABLE;

		val = FIELD_PREP(VSE_CROP_START, chn->crop.left) |
		      FIELD_PREP(VSE_CROP_END, chn->crop.right);
		dw200_wr(d, rsz + VSE_RSZ_CROP_XDIR, val);

		val = FIELD_PREP(VSE_CROP_START, chn->crop.top) |
		      FIELD_PREP(VSE_CROP_END, chn->crop.bottom);
		dw200_wr(d, rsz + VSE_RSZ_CROP_YDIR, val);

		src_w = crop_w;
		src_h = crop_h;
	}

	/*
	 * Full range on both Y and CbCr, cosited chroma, packed output. The
	 * conversion block's input format follows the output: a 4:2:0 output
	 * is produced from a 4:2:0 intermediate, everything else from 4:2:2.
	 */
	val = VSE_FMTCONV_PACK | VSE_FMTCONV_Y_FULL | VSE_FMTCONV_CBCR_FULL |
	      FIELD_PREP(VSE_FMTCONV_OUTPUT_FORMAT, dw200_fmtconv_code(chn->format)) |
	      FIELD_PREP(VSE_FMTCONV_INPUT_FORMAT,
			 dw200_fmtconv_code(chn->format == DW200_FMT_YUV420SP ?
					    DW200_FMT_YUV420SP : DW200_FMT_YUV422SP));
	dw200_wr(d, rsz + VSE_RSZ_FORMAT_CONV, val);

	dw200_wr(d, rsz + VSE_RSZ_SCALE_HY, dw200_scale_factor(src_w, dst_w));
	dw200_wr(d, rsz + VSE_RSZ_SCALE_VY, dw200_scale_factor(src_h, dst_h));
	if (src_w != dst_w)
		ctrl |= VSE_RSZ_CTRL_SCALE_HY_ENABLE;
	if (dst_w > src_w)
		ctrl |= VSE_RSZ_CTRL_SCALE_HY_UP;
	if (src_h != dst_h)
		ctrl |= VSE_RSZ_CTRL_SCALE_VY_ENABLE;
	if (dst_h > src_h)
		ctrl |= VSE_RSZ_CTRL_SCALE_VY_UP;

	/* Chroma is subsampled horizontally on both sides, and vertically
	 * only where the format in question is 4:2:0.
	 */
	src_w /= 2;
	dst_w /= 2;
	if (chn->format == DW200_FMT_YUV420SP)
		dst_h /= 2;
	if (cfg->in_format == DW200_FMT_YUV420SP)
		src_h /= 2;

	dw200_wr(d, rsz + VSE_RSZ_SCALE_HCB, dw200_scale_factor(src_w, dst_w));
	dw200_wr(d, rsz + VSE_RSZ_SCALE_HCR, dw200_scale_factor(src_w, dst_w));
	dw200_wr(d, rsz + VSE_RSZ_SCALE_VC, dw200_scale_factor(src_h, dst_h));
	if (src_w != dst_w)
		ctrl |= VSE_RSZ_CTRL_SCALE_HC_ENABLE;
	if (dst_w > src_w)
		ctrl |= VSE_RSZ_CTRL_SCALE_HC_UP;
	if (src_h != dst_h)
		ctrl |= VSE_RSZ_CTRL_SCALE_VC_ENABLE;
	if (dst_h > src_h)
		ctrl |= VSE_RSZ_CTRL_SCALE_VC_UP;

	/* The resize control word goes last; it latches the rest. */
	dw200_wr(d, rsz + VSE_RSZ_CTRL, ctrl);

	/*
	 * The write ports count a packed line in samples, not bytes: an
	 * RGB888 line of stride S bytes is S/3 samples, a YUYV line S/2.
	 * Every other format is one byte per sample and the two are the same
	 * number. Giving bytes here makes the port wait for three times the
	 * samples the scaler produces, and the frame never ends.
	 */
	u32 samples = stride;

	if (chn->format == DW200_FMT_RGB888)
		samples = stride / 3;
	else if (chn->format == DW200_FMT_YUV422I)
		samples = stride / 2;

	dw200_wr(d, mi + VSE_MI_Y_LENGTH, samples);
	dw200_wr(d, mi + VSE_MI_Y_PIC_WIDTH, chn->width);
	dw200_wr(d, mi + VSE_MI_Y_PIC_HEIGHT, chn->height);
	dw200_wr(d, mi + VSE_MI_Y_PIC_SIZE, samples * chn->height);

	dw200_mi_fmt_fields(chn->format, &yuv_fmt, &yuv_str);
	val = FIELD_PREP(VSE_MI_FMT_WR_YUV_FMT, yuv_fmt) |
	      FIELD_PREP(VSE_MI_FMT_WR_YUV_STR, yuv_str);
	dw200_wr(d, mi + VSE_MI_FMT, val);

	dw200_wr(d, mi + VSE_MI_CTRL_PATH,
		 VSE_MI_PATH_INIT_OFFSET_EN | VSE_MI_PATH_INIT_BASE_EN |
		 VSE_MI_PATH_CONFIG_UPDATE | VSE_MI_PATH_AUTO_UPDATE);
}

/* Write everything that does not change from frame to frame. */
static void dw200_program_static(struct dw200_dev *d)
{
	const struct dw200_config *cfg = &d->cfg;
	u32 in_stride = cfg->in_stride ? cfg->in_stride :
					 ALIGN(cfg->in_width, DW200_STRIDE_ALIGN);
	u32 enable_mask = 0;
	unsigned int i;
	u32 val, yuv_fmt, yuv_str;

	dw200_wr(d, VSE_REG_IN_SIZE,
		 FIELD_PREP(VSE_IN_SIZE_H, ALIGN(cfg->in_width, 16)) |
		 FIELD_PREP(VSE_IN_SIZE_V, ALIGN(cfg->in_height, 8)));

	for (i = 0; i < DW200_MAX_CHN; i++) {
		dw200_program_channel(d, i);
		if (cfg->chn[i].enable)
			enable_mask |= BIT(i);
	}

	dw200_wr(d, VSE_REG_CTRL,
		 VSE_CTRL_AUTO_UPDATE | VSE_CTRL_CONFIG_UPDATE |
		 FIELD_PREP(VSE_CTRL_ENABLE, enable_mask) |
		 FIELD_PREP(VSE_CTRL_INPUT_SELECT, VSE_INPUT_SELECT_DMA) |
		 FIELD_PREP(VSE_CTRL_INPUT_FORMAT, cfg->in_format));

	dw200_wr(d, VSE_REG_MI_CTRL,
		 VSE_MI_CTRL_PATH0 | VSE_MI_CTRL_PATH1 | VSE_MI_CTRL_PATH2 |
		 VSE_MI_CTRL_RDMA_ENABLE);

	dw200_mi_fmt_fields(cfg->in_format, &yuv_fmt, &yuv_str);
	val = FIELD_PREP(VSE_DMA_FMT_RD_IMG_HSIZE_BN, cfg->in_width) |
	      FIELD_PREP(VSE_DMA_FMT_RD_YUV_FMT, yuv_fmt) |
	      FIELD_PREP(VSE_DMA_FMT_RD_YUV_STR, yuv_str);
	dw200_wr(d, VSE_REG_DMA_FORMAT, val);
	dw200_wr(d, VSE_REG_DMA_Y_PIC_WIDTH, cfg->in_width);
	dw200_wr(d, VSE_REG_DMA_Y_PIC_HEIGHT, cfg->in_height);
	dw200_wr(d, VSE_REG_DMA_Y_PIC_STRIDE, in_stride);

	/*
	 * Burst length, outstanding transaction ids and the bus watchdog for
	 * the two write masters. These come up as zero, which leaves the
	 * masters unable to issue a single transaction: without them every
	 * path reports a bus error instead of a frame end.
	 */
	dw200_wr(d, VSE_REG_MI0_BUS_ID, DW200_MI_BUS_ID);
	dw200_wr(d, VSE_REG_MI0_BUS_CONFIG, DW200_MI0_BUS_CONFIG);
	dw200_wr(d, VSE_REG_MI0_BUS_TIME_OUT, DW200_MI_BUS_TIME_OUT);
	dw200_wr(d, VSE_REG_MI1_BUS_ID, DW200_MI_BUS_ID);
	dw200_wr(d, VSE_REG_MI1_BUS_CONFIG, DW200_MI1_BUS_CONFIG);
	dw200_wr(d, VSE_REG_MI1_BUS_TIME_OUT, DW200_MI_BUS_TIME_OUT);

	d->need_program = false;
}

/* ------------------------------------------------------------------ */
/* dma-buf import                                                      */
/* ------------------------------------------------------------------ */

static void dw200_unmap_dmabuf(struct dw200_dmabuf *m)
{
	list_del(&m->list);
	if (!IS_ERR_OR_NULL(m->sgt))
		dma_buf_unmap_attachment(m->attachment, m->sgt, DMA_BIDIRECTIONAL);
	if (!IS_ERR_OR_NULL(m->attachment))
		dma_buf_detach(m->dmabuf, m->attachment);
	if (!IS_ERR_OR_NULL(m->dmabuf))
		dma_buf_put(m->dmabuf);
	kfree(m);
}

static int dw200_import_dmabuf(struct dw200_dev *d, int fd, u64 *phys)
{
	struct dw200_dmabuf *m;
	int ret;

	m = kzalloc(sizeof(*m), GFP_KERNEL);
	if (!m)
		return -ENOMEM;

	INIT_LIST_HEAD(&m->list);
	m->fd = fd;
	m->dmabuf = dma_buf_get(fd);
	if (IS_ERR(m->dmabuf)) {
		ret = PTR_ERR(m->dmabuf);
		goto err;
	}

	m->attachment = dma_buf_attach(m->dmabuf, d->dev);
	if (IS_ERR(m->attachment)) {
		ret = PTR_ERR(m->attachment);
		goto err;
	}

	m->sgt = dma_buf_map_attachment(m->attachment, DMA_BIDIRECTIONAL);
	if (IS_ERR(m->sgt)) {
		ret = PTR_ERR(m->sgt);
		goto err;
	}

	/* The engine takes a bare physical address, so a scattered buffer is
	 * no use to it. Reject it loudly rather than hand back a fragment.
	 */
	if (m->sgt->nents != 1) {
		dev_err(d->dev, "fd %d is not physically contiguous (%u segments)\n",
			fd, m->sgt->nents);
		ret = -EINVAL;
		goto err;
	}

	m->phys = sg_dma_address(m->sgt->sgl);
	if (!k230_dma_addr_in_ddr(m->phys, sg_dma_len(m->sgt->sgl))) {
		dev_err(d->dev, "fd %d maps to 0x%pad len 0x%x, outside DDR\n",
			fd, &m->phys, sg_dma_len(m->sgt->sgl));
		ret = -ERANGE;
		goto err;
	}

	mutex_lock(&d->dmabuf_lock);
	list_add(&m->list, &d->dmabufs);
	mutex_unlock(&d->dmabuf_lock);

	*phys = m->phys;
	return 0;

err:
	dw200_unmap_dmabuf(m);
	return ret;
}

static int dw200_release_dmabuf(struct dw200_dev *d, int fd)
{
	struct dw200_dmabuf *m, *tmp;
	int ret = -EINVAL;

	mutex_lock(&d->dmabuf_lock);
	list_for_each_entry_safe(m, tmp, &d->dmabufs, list) {
		if (m->fd == fd) {
			dw200_unmap_dmabuf(m);
			ret = 0;
			break;
		}
	}
	mutex_unlock(&d->dmabuf_lock);

	return ret;
}

static void dw200_release_all_dmabufs(struct dw200_dev *d)
{
	struct dw200_dmabuf *m, *tmp;

	mutex_lock(&d->dmabuf_lock);
	list_for_each_entry_safe(m, tmp, &d->dmabufs, list)
		dw200_unmap_dmabuf(m);
	mutex_unlock(&d->dmabuf_lock);
}

/* ------------------------------------------------------------------ */
/* frame submission                                                    */
/* ------------------------------------------------------------------ */

static int dw200_check_config(struct dw200_dev *d, const struct dw200_config *cfg)
{
	unsigned int packed = 0;
	unsigned int i;

	if (cfg->in_width < 2 || cfg->in_height < 2 ||
	    cfg->in_width > DW200_MAX_WIDTH || cfg->in_height > DW200_MAX_HEIGHT)
		return -EINVAL;

	if (cfg->in_format != DW200_FMT_YUV422SP &&
	    cfg->in_format != DW200_FMT_YUV422I &&
	    cfg->in_format != DW200_FMT_YUV420SP) {
		dev_err(d->dev, "input format %u is not readable from DDR\n",
			cfg->in_format);
		return -EINVAL;
	}

	if (cfg->in_stride &&
	    (cfg->in_stride < cfg->in_width ||
	     !IS_ALIGNED(cfg->in_stride, DW200_STRIDE_ALIGN)))
		return -EINVAL;

	for (i = 0; i < DW200_MAX_CHN; i++) {
		const struct dw200_chn *chn = &cfg->chn[i];
		u32 crop_w, crop_h;

		if (!chn->enable)
			continue;

		if (chn->width < 2 || chn->height < 2 ||
		    chn->width > DW200_MAX_WIDTH ||
		    chn->height > DW200_MAX_HEIGHT)
			return -EINVAL;

		if (chn->format > DW200_FMT_RGB888P)
			return -EINVAL;

		if (chn->format == DW200_FMT_YUV422I ||
		    chn->format == DW200_FMT_RGB888 ||
		    chn->format == DW200_FMT_RGB888P)
			packed++;

		if (chn->stride) {
			u32 bpp = chn->format == DW200_FMT_RGB888 ? 3 :
				  chn->format == DW200_FMT_YUV422I ? 2 : 1;

			if (chn->stride < chn->width * bpp ||
			    !IS_ALIGNED(chn->stride, DW200_STRIDE_ALIGN) ||
			    chn->stride % bpp)
				return -EINVAL;
		}

		crop_w = chn->crop.right - chn->crop.left + 1;
		crop_h = chn->crop.bottom - chn->crop.top + 1;
		if (crop_w > 1 && crop_h > 1 &&
		    (chn->crop.right >= cfg->in_width ||
		     chn->crop.bottom >= cfg->in_height ||
		     chn->crop.left > chn->crop.right ||
		     chn->crop.top > chn->crop.bottom))
			return -EINVAL;
	}

	/*
	 * The three scalers share one sample packing stage, so a frame can
	 * carry at most one interleaved or RGB output. Asking for two never
	 * completes: no channel of that frame reports a frame end, including
	 * the ones left on a planar format, and the engine stays unable to
	 * finish the frame after it. Refuse here rather than let the caller
	 * wait out the timeout.
	 */
	if (packed > 1) {
		dev_err(d->dev,
			"at most one channel per frame may output yuyv, rgb888 or rgb888p\n");
		return -EINVAL;
	}

	return 0;
}

static void dw200_free_scratch(struct dw200_dev *d)
{
	if (!d->scratch_cpu)
		return;

	dma_free_coherent(d->dev, d->scratch_size, d->scratch_cpu,
			  d->scratch_dma);
	d->scratch_cpu = NULL;
	d->scratch_size = 0;
}

/*
 * A destination for the channels a caller leaves out of a frame. The engine
 * drops a frame on any path whose enable bit goes from zero to one, so the
 * set of enabled paths has to stay fixed for as long as a configuration
 * lives; skipped channels write here and their result is discarded. One
 * buffer is enough for all three, because what lands in it is never read.
 */
static void dw200_alloc_scratch(struct dw200_dev *d)
{
	size_t need = 0;
	unsigned int i;

	for (i = 0; i < DW200_MAX_CHN; i++) {
		size_t sz;

		if (!d->cfg.chn[i].enable)
			continue;

		sz = (size_t)d->plane_size[i][0] + d->plane_size[i][1] +
		     d->plane_size[i][2];
		if (sz > need)
			need = sz;
	}

	if (need <= d->scratch_size)
		return;

	dw200_free_scratch(d);
	d->scratch_cpu = dma_alloc_coherent(d->dev, need, &d->scratch_dma,
					    GFP_KERNEL);
	if (!d->scratch_cpu) {
		dev_warn(d->dev,
			 "no scratch buffer, skipping a channel will cost a frame\n");
		return;
	}
	d->scratch_size = need;
}

static int dw200_config(struct dw200_dev *d, const struct dw200_config *cfg)
{
	unsigned int i;
	int ret;

	ret = dw200_check_config(d, cfg);
	if (ret)
		return ret;

	mutex_lock(&d->lock);

	if (d->frame_running) {
		mutex_unlock(&d->lock);
		return -EBUSY;
	}

	d->cfg = *cfg;
	for (i = 0; i < DW200_MAX_CHN; i++) {
		const struct dw200_chn *chn = &d->cfg.chn[i];
		u32 stride = chn->stride ? chn->stride :
					   dw200_default_stride(chn->format,
								chn->width);

		dw200_plane_sizes(chn->format, stride, chn->height,
				  d->plane_size[i]);
	}

	dw200_alloc_scratch(d);
	dw200_program_static(d);
	d->configured = true;

	mutex_unlock(&d->lock);

	return 0;
}

static int dw200_start_frame(struct dw200_dev *d, const struct dw200_frame *f)
{
	u32 enable_mask = 0;
	u32 report_mask = 0;
	unsigned int i;
	unsigned long flags;
	int ret = 0;

	mutex_lock(&d->lock);

	if (!d->configured) {
		ret = -EINVAL;
		goto out;
	}
	if (d->frame_running) {
		ret = -EBUSY;
		goto out;
	}
	if (!f->in_y) {
		ret = -EINVAL;
		goto out;
	}

	if (d->need_program)
		dw200_program_static(d);

	for (i = 0; i < DW200_MAX_CHN; i++) {
		u32 mi = VSE_MI_BASE(i);
		dma_addr_t y, cb, cr;
		u32 path;

		if (!d->cfg.chn[i].enable)
			continue;

		y = f->out_y[i];
		cb = f->out_cb[i];
		cr = f->out_cr[i];

		if (y) {
			report_mask |= BIT(i);
		} else if (d->scratch_cpu) {
			y = d->scratch_dma;
			cb = y + d->plane_size[i][0];
			cr = cb + d->plane_size[i][1];
		} else {
			continue;
		}

		enable_mask |= BIT(i);

		dw200_wr(d, mi + VSE_MI_Y_BASE_ADDR_INIT, lower_32_bits(y));
		dw200_wr(d, mi + VSE_MI_Y_SIZE_INIT, d->plane_size[i][0]);
		dw200_wr(d, mi + VSE_MI_CB_BASE_ADDR_INIT, lower_32_bits(cb));
		dw200_wr(d, mi + VSE_MI_CB_SIZE_INIT, d->plane_size[i][1]);
		dw200_wr(d, mi + VSE_MI_CR_BASE_ADDR_INIT, lower_32_bits(cr));
		dw200_wr(d, mi + VSE_MI_CR_SIZE_INIT, d->plane_size[i][2]);

		path = dw200_rd(d, mi + VSE_MI_CTRL_PATH);
		path |= VSE_MI_PATH_AUTO_UPDATE | VSE_MI_PATH_CONFIG_UPDATE;
		dw200_wr(d, mi + VSE_MI_CTRL_PATH, path);
	}

	if (!report_mask) {
		ret = -EINVAL;
		goto out;
	}
	d->report_mask = report_mask;

	dw200_wr(d, VSE_REG_CTRL,
		 (dw200_rd(d, VSE_REG_CTRL) & ~VSE_CTRL_ENABLE) |
		 FIELD_PREP(VSE_CTRL_ENABLE, enable_mask));
	dw200_wr(d, VSE_REG_MI_CTRL, enable_mask | VSE_MI_CTRL_RDMA_ENABLE);

	spin_lock_irqsave(&d->irq_lock, flags);
	d->pending_mask = enable_mask;
	d->done_mask = 0;
	d->error_mask = 0;
	d->read_pending = true;
	d->frame_running = true;
	spin_unlock_irqrestore(&d->irq_lock, flags);

	/*
	 * Unmask before starting. A small frame can finish inside the few
	 * cycles it would take to unmask afterwards, and the frame-end status
	 * is the only notification there is.
	 */
	dw200_arm_irq(d);

	dw200_wr(d, VSE_REG_Y_PIC_START_ADDR, lower_32_bits(f->in_y));
	dw200_wr(d, VSE_REG_CB_PIC_START_ADDR, lower_32_bits(f->in_cb));
	dw200_wr(d, VSE_REG_CR_PIC_START_ADDR, lower_32_bits(f->in_cr));

	dw200_wr(d, VSE_REG_CTRL,
		 dw200_rd(d, VSE_REG_CTRL) | VSE_CTRL_DMA_FRAME_START);
	dw200_wr(d, VSE_REG_DMA_CTRL,
		 VSE_DMA_CTRL_SOFT_UPD | VSE_DMA_CTRL_FRAME_START);

out:
	mutex_unlock(&d->lock);
	return ret;
}

static bool dw200_frame_settled(struct dw200_dev *d)
{
	unsigned long flags;
	bool settled;

	spin_lock_irqsave(&d->irq_lock, flags);
	settled = d->frame_running &&
		  ((!d->pending_mask && !d->read_pending) || d->error_mask);
	spin_unlock_irqrestore(&d->irq_lock, flags);

	return settled;
}

static int dw200_wait_frame(struct dw200_dev *d, struct dw200_wait *w)
{
	unsigned int timeout = w->timeout_ms ? w->timeout_ms :
					       DW200_DEFAULT_TIMEOUT_MS;
	unsigned long flags;
	long left;

	if (!READ_ONCE(d->frame_running))
		return -EINVAL;

	left = wait_event_interruptible_timeout(d->wq, dw200_frame_settled(d),
						msecs_to_jiffies(timeout));
	if (left < 0)
		return left;

	mutex_lock(&d->lock);

	spin_lock_irqsave(&d->irq_lock, flags);
	/* channels written to the scratch buffer are not the caller's */
	w->done_mask = d->done_mask & d->report_mask;
	w->error_mask = d->error_mask;
	if (left == 0)
		w->error_mask |= DW200_ERR_TIMEOUT;
	d->frame_running = false;
	d->pending_mask = 0;
	d->read_pending = false;
	spin_unlock_irqrestore(&d->irq_lock, flags);

	dw200_mask_irq(d);

	if (w->error_mask) {
		dev_err(d->dev, "frame failed, done 0x%x error 0x%x\n",
			w->done_mask, w->error_mask);
		dw200_soft_reset(d);
		/* The reset drops the static configuration with it. */
		d->need_program = true;
	}

	mutex_unlock(&d->lock);

	return 0;
}

static irqreturn_t dw200_isr(int irq, void *data)
{
	struct dw200_dev *d = data;
	u32 status, error;

	status = dw200_rd(d, VSE_REG_MI_MSI);
	error = dw200_rd(d, VSE_REG_MI_MSI1);
	dw200_wr(d, VSE_REG_MI_ICR, status);
	dw200_wr(d, VSE_REG_MI_ICR1, error);

	if (!status && !error)
		return IRQ_NONE;

	spin_lock(&d->irq_lock);
	if (d->frame_running) {
		d->done_mask |= status & VSE_FRAME_IRQ_MASK;
		d->pending_mask &= ~(status & VSE_FRAME_IRQ_MASK);
		d->error_mask |= error & VSE_ERROR_IRQ_MASK;
		if (status & VSE_ISR_DMA_READ_DONE)
			d->read_pending = false;
	}
	spin_unlock(&d->irq_lock);

	wake_up_interruptible(&d->wq);

	return IRQ_HANDLED;
}

/* ------------------------------------------------------------------ */
/* character device                                                    */
/* ------------------------------------------------------------------ */

static struct dw200_dev *dw200_from_file(struct file *file)
{
	return container_of(file->private_data, struct dw200_dev, misc);
}

static int dw200_open(struct inode *inode, struct file *file)
{
	struct dw200_dev *d = dw200_from_file(file);

	if (!capable(CAP_SYS_RAWIO))
		return -EPERM;

	/* One user at a time: the engine has a single register set and no
	 * queue, so sharing it would mean interleaving two frames.
	 */
	if (test_and_set_bit(0, &d->open_flag))
		return -EBUSY;

	return 0;
}

static int dw200_close(struct inode *inode, struct file *file)
{
	struct dw200_dev *d = dw200_from_file(file);

	mutex_lock(&d->lock);
	dw200_mask_irq(d);
	dw200_soft_reset(d);
	d->frame_running = false;
	d->configured = false;
	d->need_program = true;
	mutex_unlock(&d->lock);

	dw200_release_all_dmabufs(d);
	clear_bit(0, &d->open_flag);

	return 0;
}

static long dw200_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct dw200_dev *d = dw200_from_file(file);
	void __user *uarg = (void __user *)arg;

	switch (cmd) {
	case DW200_IOC_IMPORT_DMABUF: {
		struct dw200_import_dmabuf imp;
		int ret;

		if (copy_from_user(&imp, uarg, sizeof(imp)))
			return -EFAULT;
		ret = dw200_import_dmabuf(d, imp.fd, &imp.phys_addr);
		if (ret)
			return ret;
		if (copy_to_user(uarg, &imp, sizeof(imp))) {
			dw200_release_dmabuf(d, imp.fd);
			return -EFAULT;
		}
		return 0;
	}
	case DW200_IOC_RELEASE_DMABUF: {
		__s32 fd;

		if (copy_from_user(&fd, uarg, sizeof(fd)))
			return -EFAULT;
		return dw200_release_dmabuf(d, fd);
	}
	case DW200_IOC_CONFIG: {
		struct dw200_config cfg;

		if (copy_from_user(&cfg, uarg, sizeof(cfg)))
			return -EFAULT;
		return dw200_config(d, &cfg);
	}
	case DW200_IOC_START_FRAME: {
		struct dw200_frame frame;

		if (copy_from_user(&frame, uarg, sizeof(frame)))
			return -EFAULT;
		return dw200_start_frame(d, &frame);
	}
	case DW200_IOC_WAIT_FRAME: {
		struct dw200_wait wait;
		int ret;

		if (copy_from_user(&wait, uarg, sizeof(wait)))
			return -EFAULT;
		ret = dw200_wait_frame(d, &wait);
		if (ret)
			return ret;
		if (copy_to_user(uarg, &wait, sizeof(wait)))
			return -EFAULT;
		return 0;
	}
	case DW200_IOC_RESET:
		mutex_lock(&d->lock);
		dw200_mask_irq(d);
		dw200_soft_reset(d);
		d->frame_running = false;
		d->need_program = true;
		mutex_unlock(&d->lock);
		return 0;
	default:
		return -ENOTTY;
	}
}

static __poll_t dw200_poll(struct file *file, struct poll_table_struct *wait)
{
	struct dw200_dev *d = dw200_from_file(file);

	poll_wait(file, &d->wq, wait);

	return dw200_frame_settled(d) ? (EPOLLIN | EPOLLRDNORM) : 0;
}

static const struct file_operations dw200_fops = {
	.owner = THIS_MODULE,
	.open = dw200_open,
	.release = dw200_close,
	.unlocked_ioctl = dw200_ioctl,
	.compat_ioctl = dw200_ioctl,
	.poll = dw200_poll,
};

/* ------------------------------------------------------------------ */
/* platform driver                                                     */
/* ------------------------------------------------------------------ */

static void dw200_enable_clocks(struct dw200_dev *d)
{
	u32 val;

	if (!d->sysctl)
		return;

	val = readl(d->sysctl + SYSCTL_ISP_CLKEN_CFG);
	writel(val | DW200_CLK_GATES, d->sysctl + SYSCTL_ISP_CLKEN_CFG);
}

static void dw200_setup_noc(struct dw200_dev *d)
{
	if (!d->noc)
		return;

	writel(DW200_NOC_QOS_VALUE, d->noc + DW200_NOC_QOS_OFFSET);
}

/*
 * None of the three windows is claimed exclusively. The scale engine's page
 * falls inside the range the ISP node describes and which the ISP driver hands
 * to userspace, while SYSCTL and the NoC are wide windows shared with several
 * blocks. Claiming any of them would either fail or break an existing user.
 */
static void __iomem *dw200_map_shared(struct platform_device *pdev,
				      const char *name)
{
	struct resource *res;

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, name);
	if (!res)
		return NULL;

	return devm_ioremap(&pdev->dev, res->start, resource_size(res));
}

/*
 * The engine discards the first frame it is given after coming out of its
 * hardware reset, and reports neither a frame end nor an error for it. Spend
 * that frame here on a buffer nobody is waiting for, so the first frame a
 * caller submits is the first one that counts.
 */
static void dw200_warm_up(struct dw200_dev *d)
{
	static const u32 in_w = 64, in_h = 64, out_w = 32, out_h = 32;
	size_t in_size = in_w * in_h * 3 / 2;
	size_t out_size = out_w * out_h * 3 / 2;
	struct dw200_config cfg = { };
	struct dw200_frame f = { };
	struct dw200_wait w = { };
	dma_addr_t in_dma, out_dma;
	void *in_cpu, *out_cpu;

	in_cpu = dma_alloc_coherent(d->dev, in_size, &in_dma, GFP_KERNEL);
	if (!in_cpu)
		return;
	out_cpu = dma_alloc_coherent(d->dev, out_size, &out_dma, GFP_KERNEL);
	if (!out_cpu) {
		dma_free_coherent(d->dev, in_size, in_cpu, in_dma);
		return;
	}
	memset(in_cpu, 0, in_size);

	cfg.in_width = in_w;
	cfg.in_height = in_h;
	cfg.in_format = DW200_FMT_YUV420SP;
	cfg.chn[0].enable = 1;
	cfg.chn[0].width = out_w;
	cfg.chn[0].height = out_h;
	cfg.chn[0].format = DW200_FMT_YUV420SP;

	f.in_y = in_dma;
	f.in_cb = in_dma + in_w * in_h;
	f.out_y[0] = out_dma;
	f.out_cb[0] = out_dma + out_w * out_h;
	w.timeout_ms = 50;

	if (!dw200_config(d, &cfg) && !dw200_start_frame(d, &f))
		dw200_wait_frame(d, &w);

	mutex_lock(&d->lock);
	dw200_free_scratch(d);
	memset(&d->cfg, 0, sizeof(d->cfg));
	memset(d->plane_size, 0, sizeof(d->plane_size));
	d->configured = false;
	d->need_program = true;
	mutex_unlock(&d->lock);

	dma_free_coherent(d->dev, out_size, out_cpu, out_dma);
	dma_free_coherent(d->dev, in_size, in_cpu, in_dma);
}

static int dw200_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct dw200_dev *d;
	int ret;

	d = devm_kzalloc(dev, sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;

	d->dev = dev;
	mutex_init(&d->lock);
	mutex_init(&d->dmabuf_lock);
	spin_lock_init(&d->irq_lock);
	init_waitqueue_head(&d->wq);
	INIT_LIST_HEAD(&d->dmabufs);
	d->need_program = true;

	d->regs = dw200_map_shared(pdev, "vse");
	if (!d->regs)
		return dev_err_probe(dev, -ENXIO, "cannot map the vse window\n");

	d->sysctl = dw200_map_shared(pdev, "sysctl");
	d->noc = dw200_map_shared(pdev, "noc");

	d->irq = platform_get_irq(pdev, 0);
	if (d->irq < 0)
		return d->irq;

	d->rst = devm_reset_control_get_optional_exclusive(dev, NULL);
	if (IS_ERR(d->rst))
		return dev_err_probe(dev, PTR_ERR(d->rst), "no reset control\n");

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;

	dw200_enable_clocks(d);

	if (d->rst) {
		ret = reset_control_reset(d->rst);
		if (ret)
			return dev_err_probe(dev, ret, "reset failed\n");
	}

	dw200_setup_noc(d);
	dw200_mask_irq(d);

	ret = devm_request_irq(dev, d->irq, dw200_isr, 0, DW200_DRV_NAME, d);
	if (ret)
		return dev_err_probe(dev, ret, "cannot claim irq %d\n", d->irq);

	dw200_warm_up(d);

	d->misc.minor = MISC_DYNAMIC_MINOR;
	d->misc.name = "dw200";
	d->misc.fops = &dw200_fops;
	d->misc.parent = dev;

	ret = misc_register(&d->misc);
	if (ret)
		return dev_err_probe(dev, ret, "cannot register /dev/dw200\n");

	platform_set_drvdata(pdev, d);

	dev_info(dev, "video scale engine ready, id 0x%08x\n",
		 dw200_rd(d, VSE_REG_ID));

	return 0;
}

static int dw200_remove(struct platform_device *pdev)
{
	struct dw200_dev *d = platform_get_drvdata(pdev);

	misc_deregister(&d->misc);
	dw200_mask_irq(d);
	dw200_release_all_dmabufs(d);
	dw200_free_scratch(d);

	return 0;
}

static const struct of_device_id dw200_of_match[] = {
	{ .compatible = "canaan,k230-dw200" },
	{ }
};
MODULE_DEVICE_TABLE(of, dw200_of_match);

static struct platform_driver dw200_driver = {
	.probe = dw200_probe,
	.remove = dw200_remove,
	.driver = {
		.name = DW200_DRV_NAME,
		.of_match_table = dw200_of_match,
	},
};
module_platform_driver(dw200_driver);

MODULE_DESCRIPTION("K230 DW200 video scale engine");
MODULE_LICENSE("GPL");
