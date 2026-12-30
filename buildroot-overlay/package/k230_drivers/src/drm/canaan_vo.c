// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2022, Canaan Bright Sight Co., Ltd
 *
 * All enquiries to https://www.canaan-creative.com/
 *
 */

#include <linux/version.h>
#include <linux/module.h>
#include <linux/component.h>
#include <linux/of_graph.h>
#include <linux/of_platform.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/delay.h>
#include <linux/hrtimer.h>
#include <linux/ktime.h>
#include <linux/math64.h>

#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_of.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_dma_helper.h>
#include <drm/drm_fb_dma_helper.h>
#include <drm/drm_vblank.h>
#include <drm/drm_ioctl.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_print.h>
#include <drm/drm_gem.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_fb_helper.h>
#include <drm/drm_drv.h>
#include <drm/drm_crtc.h>
#include <drm/drm_crtc_helper.h>
#include <drm/drm_plane.h>
#include <drm/drm_plane_helper.h>
#include <drm/drm_probe_helper.h>

#include "canaan_vo.h"
#include "canaan_vo_regs.h"
#include "canaan_vo_table.h"
#include "canaan_crtc.h"
#include "canaan_plane.h"

#define CANAAN_PLANE_ROTATIONS	(DRM_MODE_ROTATE_90 | \
				 DRM_MODE_ROTATE_180 | \
				 DRM_MODE_ROTATE_270 | \
				 DRM_MODE_REFLECT_X | \
				 DRM_MODE_REFLECT_Y)

static void canaan_vo_get_scanout(struct drm_plane_state *plane_state,
				  dma_addr_t addr[DRM_FORMAT_MAX_PLANES],
				  u32 pitch[DRM_FORMAT_MAX_PLANES],
				  u32 *width, u32 *height)
{
	struct canaan_plane_state *canaan_state =
		to_canaan_plane_state(plane_state);
	struct drm_framebuffer *fb = plane_state->fb;
	int i;

	if (canaan_state->width && canaan_state->height) {
		for (i = 0; i < DRM_FORMAT_MAX_PLANES; i++) {
			addr[i] = canaan_state->addr[i];
			pitch[i] = canaan_state->pitch[i];
		}

		*width = canaan_state->width;
		*height = canaan_state->height;
		return;
	}

	memset(addr, 0, sizeof(dma_addr_t) * DRM_FORMAT_MAX_PLANES);
	memset(pitch, 0, sizeof(u32) * DRM_FORMAT_MAX_PLANES);

	for (i = 0; i < fb->format->num_planes; i++) {
		struct drm_gem_dma_object *obj = drm_fb_dma_get_gem_obj(fb, i);

		addr[i] = obj->dma_addr + fb->offsets[i];
		pitch[i] = fb->pitches[i];
	}

	*width = plane_state->src_w >> 16;
	*height = plane_state->src_h >> 16;
}

static inline void canaan_vo_write(struct canaan_vo *vo, u32 reg, u32 val)
{
	writel(val, vo->reg_base + reg);
}

static inline u32 canaan_vo_read(struct canaan_vo *vo, u32 reg)
{
	return readl(vo->reg_base + reg);
}

/*
 * Program a plane's frame base directly from the atomic commit.  The base
 * registers are not GO-gated: hardware samples them at the layer's latch point
 * (video2/3 and OSD at the frame top, video1/RDMA a little before the frame
 * end).  Writing them here, long before any latch point, keeps all layers in
 * step; the VFP timer then only reports the vblank.  Both base slots are set to
 * the same address so every layer runs as a single buffer.
 *
 * The multi-register write can, very rarely, race the latch and produce a
 * single-frame chroma tear (both buffers are valid, so it self-heals).
 */
static void canaan_vo_write_base(struct canaan_vo *vo,
				 struct canaan_plane *canaan_plane,
				 dma_addr_t base0, dma_addr_t base1)
{
	uint32_t off = canaan_plane->config->plane_offset;

	/* Same layer dispatch as canaan_vo_update_plane(). */
	if (vo->canaan_plane[0]->id == canaan_plane->id ||
	    vo->canaan_plane[5]->id == canaan_plane->id) {		/* video2/3 */
		writel(base0, vo->reg_base + off + VO_LAYER2_3_Y_ADDR0_REG_OFFSET);
		writel(base0, vo->reg_base + off + VO_LAYER2_3_Y_ADDR1_REG_OFFSET);
		writel(base1, vo->reg_base + off + VO_LAYER2_3_UV_ADDR0_REG_OFFSET);
		writel(base1, vo->reg_base + off + VO_LAYER2_3_UV_ADDR1_REG_OFFSET);
	} else if (vo->canaan_plane[6]->id == canaan_plane->id) {	/* RDMA layer1 */
		writel(base0, vo->reg_base + off + VO_LAYER1_Y_ADDR0);
		writel(base0, vo->reg_base + off + VO_LAYER1_Y_ADDR1);
		writel(base1, vo->reg_base + off + VO_LAYER1_UV_ADDR0);
		writel(base1, vo->reg_base + off + VO_LAYER1_UV_ADDR1);
	} else {							/* osd */
		writel(base0, vo->reg_base + off + VO_OSD0_7_VLU_ADDR0_REG_OFFSET);
		writel(base0, vo->reg_base + off + VO_OSD0_7_ALP_ADDR0_REG_OFFSET);
		writel(base0, vo->reg_base + off + VO_OSD0_7_VLU_ADDR1_REG_OFFSET);
		writel(base0, vo->reg_base + off + VO_OSD0_7_ALP_ADDR1_REG_OFFSET);
	}
}

static void canaan_vo_update_video(struct canaan_vo *vo,
				   struct canaan_plane *canaan_plane,
				   struct drm_display_mode *adj_mode)
{
	uint32_t reg_val = 0x00;
	struct drm_plane_state *plane_state = canaan_plane->base.state;
	struct drm_framebuffer *fb = plane_state->fb;
	struct canaan_plane_config *config = canaan_plane->config;
	uint32_t plane_offset = config->plane_offset;
	uint32_t plane_enable_bit = config->plane_enable_bit;
	uint32_t xctl_reg_offset = config->xctl_reg_offset;
	uint32_t yctl_reg_offset = config->yctl_reg_offset;
	uint32_t actual_w, start_w, offset_w;
	uint32_t actual_h, start_h, offset_h;
	uint32_t y_addr, uv_addr;
	uint32_t stride = 0x00;
	uint32_t disp_en = 0x00;
	dma_addr_t scanout_addr[DRM_FORMAT_MAX_PLANES];
	u32 scanout_pitch[DRM_FORMAT_MAX_PLANES];

	switch (fb->format->format) {
	case DRM_FORMAT_NV12:
		reg_val = 1 + (1 << 8) + (1 << 12) + (3 << 16) + (0 << 28);
		break;
	case DRM_FORMAT_NV21:
		reg_val = 1 + (1 << 8) + (1 << 12) + (2 << 16) + (0 << 28);
		break;
	case DRM_FORMAT_NV16:
		reg_val = 1 + (1 << 4) + (1 << 12) + (3 << 16) + (0 << 28);
		break;
	case DRM_FORMAT_NV61:
		reg_val = 1 + (1 << 4) + (1 << 12) + (2 << 16) + (0 << 28);
		break;
	default:
		DRM_DEV_ERROR(vo->dev, "Invalid pixel format %d\n",
			      fb->format->format);
		return;
	}
	writel(reg_val,
	       vo->reg_base + plane_offset + VO_LAYER2_3_CTL_REG_OFFSET);

	canaan_vo_get_scanout(plane_state, scanout_addr, scanout_pitch,
			      &actual_w, &actual_h);
	reg_val = (actual_w - 1) | (actual_h << 16);
	writel(reg_val,
	       vo->reg_base + plane_offset + VO_LAYER2_3_ACT_SIZE_REG_OFFSET);

	offset_w = plane_state->crtc_x;
	start_w = readl(vo->reg_base + VO_DISP_XZONE_CTL) & 0x1fff;
	reg_val = ((start_w + offset_w + actual_w - 1) << 16) +
		  (start_w + offset_w);
	writel(reg_val, vo->reg_base + xctl_reg_offset);

	offset_h = plane_state->crtc_y;
	start_h = readl(vo->reg_base + VO_DISP_YZONE_CTL) & 0x1fff;
	reg_val = ((start_h + offset_h + actual_h - 1) << 16) +
		  (start_h + offset_h);
	writel(reg_val, vo->reg_base + yctl_reg_offset);

	y_addr = scanout_addr[0];
	uv_addr = scanout_addr[1];
	canaan_vo_write_base(vo, canaan_plane, y_addr, uv_addr);

	stride = (scanout_pitch[0] / 8 - 1) | (actual_h << 16);
	writel(stride,
	       vo->reg_base + plane_offset + VO_LAYER2_3_STRIDE_REG_OFFSET);

	writel(0x00, vo->reg_base + plane_offset +
			     VO_LAYER2_3_IMG_IN_OFFSET_REG_OFFSET);
	writel(0x0f,
	       vo->reg_base + plane_offset + VO_LAYER2_3_BLENTH_REG_OFFSET);
	/*
	 * Auto address mode (0x00): the two frame-base slots are programmed to the
	 * same address above, so the layer runs as a single buffer.
	 */
	writel(0x00, vo->reg_base + plane_offset +
			     VO_LAYER2_3_ADDR_SEL_MODE_REG_OFFSET);

	disp_en = readl(vo->reg_base + VO_DISP_ENABLE);
	disp_en |= 1 << plane_enable_bit;
	writel(disp_en, vo->reg_base + VO_DISP_ENABLE);

	DRM_DEBUG_DRIVER("VIDEO_CTL_REG: 0x%02x\n",
			 readl(vo->reg_base + plane_offset +
			       VO_LAYER2_3_CTL_REG_OFFSET));
	DRM_DEBUG_DRIVER("VIDEO_ACT_SIZE_REG: 0x%02x\n",
			 readl(vo->reg_base + plane_offset +
			       VO_LAYER2_3_ACT_SIZE_REG_OFFSET));
	DRM_DEBUG_DRIVER("VIDEO_Y_ADDR0_REG: 0x%02x\n",
			 readl(vo->reg_base + plane_offset +
			       VO_LAYER2_3_Y_ADDR0_REG_OFFSET));
	DRM_DEBUG_DRIVER("VIDEO_UV_ADDR0_REG: 0x%02x\n",
			 readl(vo->reg_base + plane_offset +
			       VO_LAYER2_3_UV_ADDR0_REG_OFFSET));
	DRM_DEBUG_DRIVER("VIDEO_STRIDE_REG: 0x%02x\n",
			 readl(vo->reg_base + plane_offset +
			       VO_LAYER2_3_STRIDE_REG_OFFSET));
}

static void canaan_vo_update_osd(struct canaan_vo *vo,
				 struct canaan_plane *canaan_plane,
				 struct drm_display_mode *adj_mode)
{
	uint32_t reg_val = 0x00;
	struct drm_plane_state *plane_state = canaan_plane->base.state;
	struct drm_framebuffer *fb = plane_state->fb;
	struct canaan_plane_config *config = canaan_plane->config;
	uint32_t plane_offset = config->plane_offset;
	uint32_t plane_enable_bit = config->plane_enable_bit;
	uint32_t xctl_reg_offset = config->xctl_reg_offset;
	uint32_t yctl_reg_offset = config->yctl_reg_offset;
	uint32_t actual_w, start_w, offset_w;
	uint32_t actual_h, start_h, offset_h;
	dma_addr_t paddr = 0x00;
	uint32_t stride = 0x00;
	uint32_t disp_en = 0x00;
	uint32_t rb_swap;
	dma_addr_t scanout_addr[DRM_FORMAT_MAX_PLANES];
	u32 scanout_pitch[DRM_FORMAT_MAX_PLANES];

	switch (fb->format->format) {
	case DRM_FORMAT_ARGB8888:
		reg_val = 0x53;
		rb_swap = 0x4F;
		break;
	case DRM_FORMAT_ARGB4444:
		reg_val = 0x54;
		rb_swap = 0x4F;
		break;
	case DRM_FORMAT_ARGB1555:
		reg_val = 0x55;
		rb_swap = 0x4F;
		break;
	case DRM_FORMAT_RGB888:
		reg_val = 0x00;
		rb_swap = 0x4F;
		break;
	case DRM_FORMAT_BGR888:
		reg_val = 0x00;
		rb_swap = 0xF;
		break;
	case DRM_FORMAT_RGB565:
		reg_val = 0x02;
		rb_swap = 0x4F;
		break;
	default:
		DRM_DEV_ERROR(vo->dev, "Invalid pixel format %d\n",
			      fb->format->format);
		return;
	}
	writel(reg_val,
	       vo->reg_base + plane_offset + VO_OSD0_7_INFO_REG_OFFSET);

	canaan_vo_get_scanout(plane_state, scanout_addr, scanout_pitch,
			      &actual_w, &actual_h);
	reg_val = actual_w | actual_h << 16;
	writel(reg_val,
	       vo->reg_base + plane_offset + VO_OSD0_7_SIZE_REG_OFFSET);

	offset_w = plane_state->crtc_x;
	start_w = readl(vo->reg_base + VO_DISP_XZONE_CTL) & 0x1fff;
	reg_val = ((start_w + offset_w + actual_w - 1) << 16) +
		  (start_w + offset_w);
	writel(reg_val, vo->reg_base + xctl_reg_offset);

	offset_h = plane_state->crtc_y;
	start_h = readl(vo->reg_base + VO_DISP_YZONE_CTL) & 0x1fff;
	reg_val = ((start_h + offset_h + actual_h - 1) << 16) +
		  (start_h + offset_h);
	writel(reg_val, vo->reg_base + yctl_reg_offset);

	paddr = scanout_addr[0];
	canaan_vo_write_base(vo, canaan_plane, paddr, paddr);

	stride = scanout_pitch[0] / 8;
	writel(stride,
	       vo->reg_base + plane_offset + VO_OSD0_7_STRIDE_REG_OFFSET);

	writel(rb_swap, vo->reg_base + plane_offset + VO_OSD0_7_DMA_CTRL_REG_OFFSET);

	/* Auto address mode (0x00): both base slots set equal -> single buffer. */
	writel(0x00, vo->reg_base + plane_offset +
			      VO_OSD0_7_ADDR_SEL_MODE_REG_OFFSET);

	disp_en = readl(vo->reg_base + VO_DISP_ENABLE);
	disp_en |= 1 << plane_enable_bit;
	writel(disp_en, vo->reg_base + VO_DISP_ENABLE);

	DRM_DEBUG_DRIVER(
		"OSD_INFO_REG: 0x%02x\n",
		readl(vo->reg_base + plane_offset + VO_OSD0_7_INFO_REG_OFFSET));
	DRM_DEBUG_DRIVER(
		"OSD_SIZE_REG: 0x%02x\n",
		readl(vo->reg_base + plane_offset + VO_OSD0_7_SIZE_REG_OFFSET));
	DRM_DEBUG_DRIVER("OSD_VLU_ADDR0_REG: 0x%02x\n",
			 readl(vo->reg_base + plane_offset +
			       VO_OSD0_7_VLU_ADDR0_REG_OFFSET));
	DRM_DEBUG_DRIVER("OSD_ALP_ADDR0_REG: 0x%02x\n",
			 readl(vo->reg_base + plane_offset +
			       VO_OSD0_7_ALP_ADDR0_REG_OFFSET));
	DRM_DEBUG_DRIVER("OSD_STRIDE_REG: 0x%02x\n",
			 readl(vo->reg_base + plane_offset +
			       VO_OSD0_7_STRIDE_REG_OFFSET));
}


static void canaan_vo_update_layer1(struct canaan_vo *vo,
				   struct canaan_plane *canaan_plane,
				   struct drm_display_mode *adj_mode)
{
	uint32_t reg_val = 0x00;
	struct drm_plane_state *plane_state = canaan_plane->base.state;
	struct drm_framebuffer *fb = plane_state->fb;
	struct canaan_plane_config *config = canaan_plane->config;
	uint32_t plane_offset = config->plane_offset;
	uint32_t plane_enable_bit = config->plane_enable_bit;
	uint32_t xctl_reg_offset = config->xctl_reg_offset;
	uint32_t yctl_reg_offset = config->yctl_reg_offset;
	uint32_t actual_w, start_w, offset_w;
	uint32_t actual_h, start_h, offset_h;
	uint32_t y_addr, uv_addr;
	uint32_t stride = 0x00;
	uint32_t disp_en = 0x00;
	dma_addr_t scanout_addr[DRM_FORMAT_MAX_PLANES];
	u32 scanout_pitch[DRM_FORMAT_MAX_PLANES];

	reg_val = readl(vo->reg_base + plane_offset + VO_LAYER1_CTL);
	reg_val = (reg_val & ~(GENMASK(3, 0))) | (7 + (0 << 3));

	switch (fb->format->format) {
	case DRM_FORMAT_NV12:
		reg_val = (reg_val & ~(GENMASK(9, 8))) | ((0 << 9) + (0 << 8));
		break;
	case DRM_FORMAT_NV21:
		reg_val = (reg_val & ~(GENMASK(9, 8))) | ((1 << 9) + (0 << 8));
		break;
	case DRM_FORMAT_NV16:
		reg_val = (reg_val & ~(GENMASK(9, 8))) | ((0 << 9) + (1 << 8));
		break;
	case DRM_FORMAT_NV61:
		reg_val = (reg_val & ~(GENMASK(9, 8))) | ((1 << 9) + (1 << 8));
		break;
	default:
		DRM_DEV_ERROR(vo->dev, "Invalid pixel format %d\n",
			      fb->format->format);
		return;
	}
	reg_val &= ~(GENMASK(7, 4));
	canaan_vo_get_scanout(plane_state, scanout_addr, scanout_pitch,
			      &actual_w, &actual_h);

	writel(reg_val, vo->reg_base + plane_offset + VO_LAYER1_CTL);

	reg_val = (actual_w) | (actual_h << 16);
	writel(reg_val, vo->reg_base + plane_offset + VO_LAYER1_ACT_SIZE);

	offset_w = plane_state->crtc_x;
	start_w = readl(vo->reg_base + VO_DISP_XZONE_CTL) & 0x1fff;
	reg_val = ((start_w + offset_w + actual_w - 1) << 16) +
		  (start_w + offset_w);
	writel(reg_val, vo->reg_base + xctl_reg_offset);

	offset_h = plane_state->crtc_y;
	start_h = readl(vo->reg_base + VO_DISP_YZONE_CTL) & 0x1fff;
	reg_val = ((start_h + offset_h + actual_h - 1) << 16) +
		  (start_h + offset_h);
	writel(reg_val, vo->reg_base + yctl_reg_offset);

	y_addr = scanout_addr[0];
	uv_addr = scanout_addr[1];
	canaan_vo_write_base(vo, canaan_plane, y_addr, uv_addr);

	stride = scanout_pitch[0] | (scanout_pitch[1] << 16);
	writel(stride, vo->reg_base + plane_offset + VO_LAYER1_STRIDE);

	disp_en = readl(vo->reg_base + VO_DISP_ENABLE);
	disp_en |= 1 << plane_enable_bit;
	writel(disp_en, vo->reg_base + VO_DISP_ENABLE);

	/*
	 * LAYER1 ADDR_SEL (0xA3c): bit16 = layer-enable, rest 0 (auto address mode,
	 * single buffer) -- same style as video2/3.  Clearing bit16 disables the
	 * layer -> underrun / green screen.
	 */
	writel(BIT(16),
	       vo->reg_base + VO_LAYER1_OFFSET + VO_LAYER1_ADDR_SEL_MODE);

	writel(0x11,  vo->reg_base + VO_REG_LOAD_CTL);

	DRM_DEBUG_DRIVER("VIDEO_CTL_REG: 0x%02x\n",
			 readl(vo->reg_base + plane_offset +
			       VO_LAYER2_3_CTL_REG_OFFSET));
	DRM_DEBUG_DRIVER("VIDEO_ACT_SIZE_REG: 0x%02x\n",
			 readl(vo->reg_base + plane_offset +
			       VO_LAYER2_3_ACT_SIZE_REG_OFFSET));
	DRM_DEBUG_DRIVER("VIDEO_Y_ADDR0_REG: 0x%02x\n",
			 readl(vo->reg_base + plane_offset +
			       VO_LAYER2_3_Y_ADDR0_REG_OFFSET));
	DRM_DEBUG_DRIVER("VIDEO_UV_ADDR0_REG: 0x%02x\n",
			 readl(vo->reg_base + plane_offset +
			       VO_LAYER2_3_UV_ADDR0_REG_OFFSET));
	DRM_DEBUG_DRIVER("VIDEO_STRIDE_REG: 0x%02x\n",
			 readl(vo->reg_base + plane_offset +
			       VO_LAYER2_3_STRIDE_REG_OFFSET));
}


#define FRAC_16_16(mult, div)    (((mult) << 16) / (div))

int canaan_vo_check_plane(struct canaan_vo *vo,
			  struct canaan_plane *canaan_plane,
			  struct drm_plane_state *plane_state)
{
	int ret = 0;
	struct drm_crtc_state *crtc_state = NULL;
	int min_scale = FRAC_16_16(1, 8);
	int max_scale = FRAC_16_16(8, 1);

	crtc_state = drm_atomic_get_crtc_state(plane_state->state,
					       plane_state->crtc);
	if (IS_ERR(crtc_state)) {
		DRM_DEV_ERROR(vo->dev, "Failed to get crtc_state\n");
		return PTR_ERR(crtc_state);
	}

	ret = drm_atomic_helper_check_plane_state(plane_state, crtc_state,
						  min_scale,
						  max_scale, true,
						  true);
	if (ret) {
		DRM_DEV_ERROR(vo->dev, "Failed to check plane_state\n");
		return ret;
	}

	return 0;
}

void canaan_vo_update_plane(struct canaan_vo *vo,
			    struct canaan_plane *canaan_plane,
			    struct drm_plane_state *plane_state)
{
	struct drm_crtc_state *crtc_state = plane_state->crtc->state;
	struct drm_display_mode *adj_mode = &crtc_state->adjusted_mode;

	if ((vo->canaan_plane[0]->id == canaan_plane->id) ||
		(vo->canaan_plane[5]->id == canaan_plane->id))
		canaan_vo_update_video(vo, canaan_plane, adj_mode);
	else if (vo->canaan_plane[6]->id == canaan_plane->id) {
		canaan_vo_update_layer1(vo, canaan_plane, adj_mode);
		/*
		 * Mark the layer active and enable IRQ0 only after its config is fully
		 * written, so the first handler-driven first_load re-arm never latches a
		 * half-written config.  IRQ0 may have no vblank subscriber of its own;
		 * the handler re-arms first_load every frame while rdma_active is set.
		 */
		atomic_set(&vo->rdma_active, 1);
		canaan_vo_write(vo, VO_DISP_IRQ0_CTL,
				canaan_vo_read(vo, VO_DISP_IRQ0_CTL) | (1 << 20));
	} else
		canaan_vo_update_osd(vo, canaan_plane, adj_mode);
}

void canaan_vo_disable_plane(struct canaan_vo *vo,
			     struct canaan_plane *canaan_plane)
{
	struct canaan_plane_config *config = canaan_plane->config;
	uint32_t plane_enable_bit = config->plane_enable_bit;
	uint32_t disp_en = 0x00;
	uint32_t reg = 0;

	if (vo->canaan_plane[6]->id == canaan_plane->id) {
		reg = readl(vo->reg_base + 0xA3c);
		reg = (reg & ~(BIT_MASK(16))) | (0 << 16);
		writel(reg, vo->reg_base + 0xA3c);
		atomic_set(&vo->rdma_active, 0);
		if (!atomic_read(&vo->vsync_enabled))
			canaan_vo_write(vo, VO_DISP_IRQ0_CTL, 0x0);
	}

	disp_en = readl(vo->reg_base + VO_DISP_ENABLE);
	disp_en &= ~(1 << plane_enable_bit);
	writel(disp_en, vo->reg_base + VO_DISP_ENABLE);
}

/*
 * Armed by the vsync IRQ to fire inside the vertical front porch.  The ONLY
 * thing it does is drm_crtc_handle_vblank() -- the frame base (BADDR) is
 * written directly in the atomic commit and latched by hardware at the frame
 * boundary (video1 fetches slightly ahead, near the end of the frame).
 *
 * The vblank is reported from the VFP (after the active region), NOT from the
 * vsync IRQ at the frame top.  DRM's buffer cleanup
 * (drm_atomic_helper_wait_for_vblanks) is gated on the vblank count, and the
 * currently-displayed framebuffer is only finished being scanned at the end of
 * its active region.  Reporting the vblank in the VFP therefore guarantees the
 * old framebuffer is released only after its active scan-out is done -- no
 * use-after-free.  (Reporting at the frame top would be too early: active has
 * not even started there, and for RDMA a one-frame-late flip could free a
 * buffer that is about to be displayed.)
 */
static enum hrtimer_restart canaan_vo_vfp_timer_cb(struct hrtimer *timer)
{
	struct canaan_vo *vo = container_of(timer, struct canaan_vo, vfp_timer);
	struct canaan_crtc *canaan_crtc = vo->canaan_crtc;

	if (canaan_crtc && atomic_read(&vo->vsync_enabled))
		drm_crtc_handle_vblank(&canaan_crtc->base);

	return HRTIMER_NORESTART;
}

static irqreturn_t canaan_vo_irq_handler(int irq, void *dev_id)
{
	struct canaan_vo *vo = dev_id;
	struct canaan_crtc *canaan_crtc = vo->canaan_crtc;
	u32 status;

	/*
	 * VO_DISP_IRQ status/clear: bits 0..2 are write-1-to-clear
	 * (IRQ0 vsync / IRQ1 line / IRQ2 underrun).  Clear exactly the bits
	 * that are pending; do not blindly write 0xffffffff.
	 */
	status = canaan_vo_read(vo, VO_DISP_IRQ_STATUS);
	canaan_vo_write(vo, VO_DISP_IRQ_STATUS, status & 0x7);

	/* IRQ0 = vsync (frame start, line 0): arm the VFP vblank timer. */
	if (status & BIT(0)) {
		/* Re-arm video1/RDMA first_load (hw clears it every frame_rst). */
		if (atomic_read(&vo->rdma_active))
			canaan_vo_write(vo, VO_REG_LOAD_CTL, 0x11);

		if (vo->vfp_delay_ns) {
			/*
			 * The base is already in HW (written in the commit), so
			 * the timer is needed only to report the vblank.  Arm it
			 * only when a vblank is subscribed; otherwise let the CPU
			 * idle instead of running an hrtimer every frame.
			 */
			if (atomic_read(&vo->vsync_enabled))
				hrtimer_start(&vo->vfp_timer,
					      ns_to_ktime(vo->vfp_delay_ns),
					      HRTIMER_MODE_REL);
		} else {
			/*
			 * No valid delay: degenerate fallback that reports the
			 * vblank at the frame top (old timing).  This is the
			 * early-report path the VFP scheme exists to avoid, so
			 * surface it once -- RDMA (video1) may tear here.
			 */
			dev_warn_once(vo->dev,
				      "vfp_delay_ns=0: vblank reported at frame top (degenerate timing)\n");
			if (canaan_crtc && atomic_read(&vo->vsync_enabled))
				drm_crtc_handle_vblank(&canaan_crtc->base);
		}
	}

	return IRQ_HANDLED;
}

int canaan_vo_enable_vblank(struct canaan_vo *vo)
{
	u32 val;

	atomic_set(&vo->vsync_enabled, 1);

	/* vsync IRQ (IRQ0). It is normally already on from enable_crtc. */
	val = canaan_vo_read(vo, VO_DISP_IRQ0_CTL);
	val |= (1 << 20);
	canaan_vo_write(vo, VO_DISP_IRQ0_CTL, val);

	return 0;
}

void canaan_vo_disable_vblank(struct canaan_vo *vo)
{
	atomic_set(&vo->vsync_enabled, 0);

	/* Keep IRQ0 on while video1/RDMA is active (needs per-frame first_load). */
	if (!atomic_read(&vo->rdma_active))
		canaan_vo_write(vo, VO_DISP_IRQ0_CTL, 0x0);
}

static void canaan_vo_init(struct canaan_vo *vo)
{
	int i = 0;
	u32 reg = 0;

	canaan_vo_write(vo, VO_DMA_SW_CTL, 0x11);
	canaan_vo_write(vo, VO_DMA_RD_CTL_OUT, 0x88);
	canaan_vo_write(vo, VO_DMA_ARB_MODE, 0x0);

	for (i = 0; i < 8; i++)
		canaan_vo_write(vo, 0x14 + (4 * i), 0x1010101);

	canaan_vo_write(vo, 0x34, 0x76543210);
	canaan_vo_write(vo, 0x3c, 0x76543210);
	canaan_vo_write(vo, 0x44, 0x76543210);
	canaan_vo_write(vo, VO_DMA_ID_RD_0, 0x76543210);

	canaan_vo_write(vo, 0x38, 0xfedcba98);
	canaan_vo_write(vo, 0x40, 0xfedcba98);
	canaan_vo_write(vo, 0x48, 0xfedcba98);
	canaan_vo_write(vo, 0x50, 0xfedcba98);

	for (i = 0; i < 10; i++)
		canaan_vo_write(vo, VO_LAYER0_LINE0_BD_CTL + (4 * i), 0x701);

	canaan_vo_write(vo, 0x800, 0x701);
	canaan_vo_write(vo, 0x804, 0x701);
	canaan_vo_write(vo, 0x808, 0x701);
	canaan_vo_write(vo, 0x80c, 0x701);
	canaan_vo_write(vo, 0x810, 0x701);

	canaan_vo_write(vo, VO_DISP_ENABLE, 0x0);

	canaan_vo_write(vo, VO_DISP_MIX_LAYER_GLB_EN, 0x7f);
	canaan_vo_write(vo, VO_DISP_MIX_LAYER_GLB_ALPHA0, 0xffffffff);
	canaan_vo_write(vo, VO_DISP_MIX_LAYER_GLB_ALPHA1, 0xffffffff);
	canaan_vo_write(vo, 0x940, 0xffffffff);

	reg = 0 + (1 << 4) + (2 << 8) + (3 << 12);
	canaan_vo_write(vo, VO_DISP_MIX_SEL, reg);

	reg = 4UL + (5UL << 4) + (6UL << 8) + (7UL << 12) + (8UL << 16) +
	      (9UL << 20) + (10UL << 24) + (11UL << 28);
	canaan_vo_write(vo, 0x950, reg);

	canaan_vo_write(vo, VO_DISP_YUV2RGB_CTL, 0x1);
	canaan_vo_write(vo, VO_DISP_CLUT_CTL, 0x0);
	canaan_vo_write(vo, VO_DISP_DITH_CTL, 0x1);
	canaan_vo_write(vo, VO_OSD_RGB2YUV_CTL, 0x11111111);
	canaan_vo_write(vo, VO_DISP_MIX_LAYER_GLB_EN, 0xff);

	//close vo irq
	canaan_vo_write(vo, VO_DISP_IRQ0_CTL, 0x0);
	canaan_vo_write(vo, VO_DISP_IRQ1_CTL, 0x0);
	canaan_vo_write(vo, VO_DISP_IRQ2_CTL, 0x0);

	for (i = 0; i < 64; i++) {
		canaan_vo_write(vo, VO_VSCALE_BASE + ((i * 2) << 2),
				V_Coef[i * 2]);
		canaan_vo_write(vo, VO_VSCALE_BASE + ((i * 2 + 1) << 2),
				V_Coef[i * 2 + 1]);
	}

	// init HSCALE
	for (i = 0; i < 64; i++) {
		canaan_vo_write(vo, VO_HSCALE_BASE + ((i * 4) << 2),
				H_Coef[i * 3]);
		canaan_vo_write(vo, VO_HSCALE_BASE + ((i * 4 + 1) << 2),
				H_Coef[i * 3 + 1]);
		canaan_vo_write(vo, VO_HSCALE_BASE + ((i * 4 + 2) << 2),
				H_Coef[i * 3 + 2]);
	}
}

static void canaan_vo_set_timing(struct canaan_vo *vo,
				 struct drm_display_mode *mode)
{
	u32 htotal, hsa, hbp, hact, vsa, vbp, vfp, vact, vtotal;
	u32 reg = 0;
	u32 delay_lines;
	u64 pclk_hz;

	htotal = mode->htotal;
	hsa = mode->hsync_end - mode->hsync_start;
	hbp = mode->htotal - mode->hsync_end;
	hact = mode->hdisplay;

	vsa = mode->vsync_end - mode->vsync_start;
	vbp = mode->vtotal - mode->vsync_end;
	vact = mode->vdisplay;
	vfp = mode->vtotal - vsa - vbp - vact;
	vtotal = mode->vtotal;

	// 0 - 12 start ; 16 - 28 end
	reg = (0x5 << 16) + 0x2;
	canaan_vo_write(vo, VO_DISP_HSYNC_CTL, reg);

	reg = (0x5 << 16) + 0x2;
	canaan_vo_write(vo, VO_DISP_HSYNC1_CTL, reg);

	reg = (0x5 << 16) + 0x2;
	canaan_vo_write(vo, VO_DISP_HSYNC2_CTL, reg);

	reg = (0x0 << 16) + 0x0;
	canaan_vo_write(vo, VO_DISP_VSYNC1_CTL, reg);

	reg = (0x0 << 16) + 0x0;
	canaan_vo_write(vo, VO_DISP_VSYNC2_CTL, reg);

	reg = (hbp) + ((hact + hbp - 1) << 16);
	canaan_vo_write(vo, VO_DISP_XZONE_CTL, reg);

	// set yzone
	reg = 0;
	reg = (vbp ) + (((vact + (vbp)) - 1) << 16);
	canaan_vo_write(vo, VO_DISP_YZONE_CTL, reg);

	// set total size
	reg = 0;
	reg = (htotal) + ((vtotal) << 16);
	canaan_vo_write(vo, VO_DISP_TOTAL_SIZE, reg);

	// set draw
	reg = 0;
	reg = (hact - 1) + ((vact - 1) << 16) + (0x1 << 15);
	canaan_vo_write(vo, 0x780, reg); // enalbe remap  0x77f8437

	/*
	 * The 2^n line interrupt (IRQ1) is no longer used.  Report the vblank at
	 * the end of the active region (= vtotal - vfp lines after the frame top):
	 * the framebuffer displayed this frame has just finished being read out
	 * (video2/3 to the last pixel, video1 a little earlier), so this is the
	 * earliest point at which the old buffer is safe to release.
	 */
	delay_lines = vtotal - vfp;
	pclk_hz = (u64)mode->clock * 1000;
	if (pclk_hz && htotal)
		vo->vfp_delay_ns = div64_u64((u64)delay_lines * htotal *
						     1000000000ULL,
					     pclk_hz);
	else
		vo->vfp_delay_ns = 0;

	/*
	 * video1 (RDMA) fetches each frame a little ahead and latches the next
	 * frame's address near the end of the current frame.  A very short vertical
	 * front porch (vfp <= 32, e.g. HDMI 1080p/720p) only shortens the time left
	 * to pre-fetch the next frame: the layer still updates every frame and does
	 * not tear; only under heavy memory-bandwidth contention could a frame's
	 * first lines occasionally arrive late.  video2/3 and OSD are unaffected.
	 */
	if (vfp <= 32)
		dev_dbg(vo->dev,
			"vfp=%u <= 32: video1 prefetch window tight (fine unless memory-bandwidth starved)\n",
			vfp);
}

int  kd_vo_software_reset(void)
{
	void *vo_reg;
	vo_reg = ioremap(0x90840000, 0x10000);

    writel(0x0f, vo_reg + 0);
    writel(0x00, vo_reg + 0x8);
    writel(0x00, vo_reg + 0x4);

	iounmap(vo_reg);
    return 0;
}

int k230_display_rst(void)
{

	void *rst;
	rst = ioremap(0x91101090, 4);
	writel(0, rst);
	msleep(1);
	writel(0xffffffff, rst);
	iounmap(rst);

	msleep(1);
	// dsi_write(dsi, 0x4, 0);

	kd_vo_software_reset();
    return 0;
}

void canaan_vo_enable_crtc(struct canaan_vo *vo,
			struct canaan_crtc *canaan_crtc,
			struct drm_display_mode *adjusted_mode)
{

	k230_display_rst();

	canaan_vo_init(vo);
	// set timing
	canaan_vo_set_timing(vo, adjusted_mode);
	// set background
	canaan_vo_write(vo, VO_DISP_BACKGROUND,
			vo->background); // enalbe remap  0x77f8437

	/* Clean slate each modeset; update_plane re-sets it if a video1/RDMA plane is active. */
	atomic_set(&vo->rdma_active, 0);

	/* IRQ0 off here; enable_vblank turns it on, disable_vblank keeps it on while rdma_active. */
	canaan_vo_write(vo, VO_DISP_IRQ0_CTL, 0x0);

	// enable vo (first load)
	canaan_vo_write(vo, VO_REG_LOAD_CTL, 0x11);
}

void canaan_vo_disable_crtc(struct canaan_vo *vo,
			    struct canaan_crtc *canaan_crtc)
{
	void *rst;

	/*
	 * Stop the vsync IRQ and the pending VFP latch before resetting.  Masking
	 * IRQ0 only blocks new interrupts; an ISR already running on another CPU
	 * can still re-arm vfp_timer after hrtimer_cancel().  synchronize_irq()
	 * waits for that handler to finish so the cancel below is final and the
	 * timer cannot fire into the reset.
	 */
	canaan_vo_write(vo, VO_DISP_IRQ0_CTL, 0x0);
	synchronize_irq(vo->irq);
	hrtimer_cancel(&vo->vfp_timer);

	rst = ioremap(0x91101090, 4);
	writel(0x0, rst);
	fsleep(1000);
	writel(0xffffffff, rst);
	iounmap(rst);
}

void canaan_vo_flush_config(struct canaan_vo *vo)
{
	writel(0x11, vo->reg_base + VO_REG_LOAD_CTL);
}

static const uint32_t video_plane_formats[] = {
	DRM_FORMAT_NV12,
	DRM_FORMAT_NV21,
	DRM_FORMAT_NV16,
	DRM_FORMAT_NV61,
};

static const uint32_t osd_plane_formats[] = {
	DRM_FORMAT_ARGB8888, DRM_FORMAT_ARGB4444, DRM_FORMAT_ARGB1555,
	DRM_FORMAT_RGB888,   DRM_FORMAT_RGB565, DRM_FORMAT_BGR888
};

static struct canaan_plane_config
	canaan_plane_configurations[CANAAN_PLANE_NUMBER] = {
		{
			.id = 0,
			.name = "video_3",
			.supported_rotations = CANAAN_PLANE_ROTATIONS,
			.formats = video_plane_formats,
			.num_formats = ARRAY_SIZE(video_plane_formats),
			.plane_type = DRM_PLANE_TYPE_OVERLAY,
			.plane_offset = VO_LAYER3_OFFSET,
			.plane_enable_bit = 3,
			.xctl_reg_offset = VO_DISP_LAYER3_XCTL,
			.yctl_reg_offset = VO_DISP_LAYER3_YCTL,
		},
		{
			.id = 1,
			.name = "OSD4",
			.supported_rotations = CANAAN_PLANE_ROTATIONS,
			.formats = osd_plane_formats,
			.num_formats = ARRAY_SIZE(osd_plane_formats),
			.plane_type = DRM_PLANE_TYPE_PRIMARY,
			.plane_offset = VO_OSD4_OFFSET,
			.plane_enable_bit = 8,
			.xctl_reg_offset = VO_DISP_OSD4_XCTL,
			.yctl_reg_offset = VO_DISP_OSD4_YCTL,
		},
		{
			.id = 2,
			.name = "OSD5",
			.supported_rotations = CANAAN_PLANE_ROTATIONS,
			.formats = osd_plane_formats,
			.num_formats = ARRAY_SIZE(osd_plane_formats),
			.plane_type = DRM_PLANE_TYPE_CURSOR,
			.plane_offset = VO_OSD5_OFFSET,
			.plane_enable_bit = 9,
			.xctl_reg_offset = VO_DISP_OSD5_XCTL,
			.yctl_reg_offset = VO_DISP_OSD5_YCTL,
		},
		{
			.id = 3,
			.name = "OSD6",
			.supported_rotations = CANAAN_PLANE_ROTATIONS,
			.formats = osd_plane_formats,
			.num_formats = ARRAY_SIZE(osd_plane_formats),
			.plane_type = DRM_PLANE_TYPE_OVERLAY,
			.plane_offset = VO_OSD6_OFFSET,
			.plane_enable_bit = 10,
			.xctl_reg_offset = VO_DISP_OSD6_XCTL,
			.yctl_reg_offset = VO_DISP_OSD6_YCTL,
		},
		{
			.id = 4,
			.name = "OSD7",
			.supported_rotations = CANAAN_PLANE_ROTATIONS,
			.formats = osd_plane_formats,
			.num_formats = ARRAY_SIZE(osd_plane_formats),
			.plane_type = DRM_PLANE_TYPE_OVERLAY,
			.plane_offset = VO_OSD7_OFFSET,
			.plane_enable_bit = 11,
			.xctl_reg_offset = VO_DISP_OSD7_XCTL,
			.yctl_reg_offset = VO_DISP_OSD7_YCTL,
		},
		{
			.id = 5,
			.name = "video_2",
			.supported_rotations = CANAAN_PLANE_ROTATIONS,
			.formats = video_plane_formats,
			.num_formats = ARRAY_SIZE(video_plane_formats),
			.plane_type = DRM_PLANE_TYPE_OVERLAY,
			.plane_offset = VO_LAYER2_OFFSET,
			.plane_enable_bit = 2,
			.xctl_reg_offset = VO_DISP_LAYER2_XCTL,
			.yctl_reg_offset = VO_DISP_LAYER2_YCTL,
		},
		{
			.id = 6,
			.name = "video_1",
			.supported_rotations = CANAAN_PLANE_ROTATIONS,
			.formats = video_plane_formats,
			.num_formats = ARRAY_SIZE(video_plane_formats),
			.plane_type = DRM_PLANE_TYPE_OVERLAY,
			.plane_offset = VO_LAYER1_OFFSET,
			.plane_enable_bit = 1,
			.xctl_reg_offset = VO_DISP_LAYER1_XCTL,
			.yctl_reg_offset = VO_DISP_LAYER1_YCTL,
		}
	};

static int canaan_vo_bind(struct device *dev, struct device *master, void *data)
{
	int i = 0;
	int ret = 0;
	struct canaan_vo *vo = NULL;
	struct drm_device *drm_dev = data;
	struct platform_device *pdev = to_platform_device(dev);
	struct resource *res = NULL;
	struct canaan_plane_config *config;
	struct device_node *np = dev->of_node;
	struct drm_plane *primary;
	struct drm_plane *cursor;

	vo = devm_kzalloc(dev, sizeof(*vo), GFP_KERNEL);
	vo->dev = dev;
	vo->drm_dev = drm_dev;
	dev_set_drvdata(dev, vo);

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res) {
		DRM_DEV_ERROR(dev, "Failed to get register resource\n");
		return -ENXIO;
	}

	vo->reg_base = devm_ioremap_resource(dev, res);
	if (IS_ERR(vo->reg_base)) {
		DRM_DEV_ERROR(dev, "Failed to map register resource\n");
		return PTR_ERR(vo->reg_base);
	}

	of_property_read_u32(np, "background", &vo->background);

	dev_info(vo->dev, "background color is %x\n", vo->background);

	atomic_set(&vo->vsync_enabled, 0);

	hrtimer_init(&vo->vfp_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	vo->vfp_timer.function = canaan_vo_vfp_timer_cb;

	vo->irq = platform_get_irq(pdev, 0);
	if (vo->irq < 0) {
		DRM_DEV_ERROR(dev, "Failed to get vsync irq\n");
		return vo->irq;
	}

	ret = devm_request_irq(dev, vo->irq, canaan_vo_irq_handler, 0,
			       dev_name(dev), vo);
	if (ret) {
		DRM_DEV_ERROR(dev, "Failed to request vsync irq\n");
		return ret;
	}

	for (i = 0; i < CANAAN_PLANE_NUMBER; i++) {
		config = &canaan_plane_configurations[i];
		config->possible_crtcs = 1 << drm_dev->mode_config.num_crtc;
		vo->canaan_plane[i] = canaan_plane_create(drm_dev, config, vo);
		if (IS_ERR(vo->canaan_plane[i])) {
			DRM_DEV_ERROR(dev, "Failed to create canaan_plane\n");
			return PTR_ERR(vo->canaan_plane[i]);
		}
	}

	primary = &vo->canaan_plane[1]->base;
	cursor = &vo->canaan_plane[2]->base;
	vo->canaan_crtc = canaan_crtc_create(drm_dev, primary, cursor, vo);
	if (IS_ERR(vo->canaan_crtc)) {
		DRM_DEV_ERROR(dev, "Failed to create canaan_crtc\n");
		return PTR_ERR(vo->canaan_crtc);
	}

	return 0;
}

static void canaan_vo_unbind(struct device *dev, struct device *master,
			     void *data)
{
	struct canaan_vo *vo = dev_get_drvdata(dev);

	/*
	 * component_bind_all() retries every component's .bind from scratch
	 * (e.g. after -EPROBE_DEFER from a not-yet-ready bridge on another
	 * component). canaan_vo_bind() devm_request_irq()s and hrtimer_init()s
	 * a fresh vo each time; without freeing the old irq/timer here first,
	 * a retry leaves the previous handler/callback still armed and able to
	 * fire against a vo whose crtc/plane objects drm_mode_config_cleanup()
	 * is in the middle of tearing down (or has already torn down), which
	 * is a UAF.
	 *
	 * Do NOT free vo/canaan_crtc/canaan_plane[] themselves here: their
	 * embedded drm_crtc/drm_plane are still linked into this failed
	 * attempt's drm_dev->mode_config lists at this point (unbind runs
	 * before drm_mode_config_cleanup(), which is what actually unlinks
	 * them via ->funcs->destroy()). Freeing them early leaves those list
	 * entries dangling for drm_mode_config_cleanup() to walk into -
	 * freeing early, then having the retry's devm_kzalloc() immediately
	 * reuse that same memory for its own fresh crtc/plane, is what
	 * caused a real crash here before. Leaking the devm-allocated
	 * structs until this platform device is actually removed is the
	 * safe tradeoff.
	 */
	if (!vo)
		return;

	devm_free_irq(dev, vo->irq, vo);
	hrtimer_cancel(&vo->vfp_timer);
}

static const struct component_ops canaan_vo_component_ops = {
	.bind = canaan_vo_bind,
	.unbind = canaan_vo_unbind,
};

static int canaan_vo_probe(struct platform_device *pdev)
{
	dev_info(&pdev->dev, "probe\n");
	return component_add(&pdev->dev, &canaan_vo_component_ops);
}

static int canaan_vo_remove(struct platform_device *pdev)
{
	component_del(&pdev->dev, &canaan_vo_component_ops);

	return 0;
}

static const struct of_device_id canaan_vo_of_table[] = {
	{
		.compatible = "canaan,k230-vo",
	},
	{},
};
MODULE_DEVICE_TABLE(of, canaan_vo_of_table);

struct platform_driver canaan_vo_driver = {
	.probe = canaan_vo_probe,
	.remove = canaan_vo_remove,
	.driver = {
		.name = "canaan-vo",
		.of_match_table = of_match_ptr(canaan_vo_of_table),
	},
};

MODULE_DESCRIPTION("Canaan K230 VO Controller");
MODULE_LICENSE("GPL");
