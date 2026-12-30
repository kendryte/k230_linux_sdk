/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * Userspace interface of the K230 DW200 video scale engine.
 *
 * One input frame in DDR, up to three independently cropped, scaled and
 * format-converted outputs in DDR. All frame memory is supplied by the
 * caller as dma-buf; the driver allocates none of it.
 *
 * Copyright (c) 2025, Canaan Bright Sight Co., Ltd
 */
#ifndef _UAPI_LINUX_K230_DW200_H
#define _UAPI_LINUX_K230_DW200_H

#include <linux/types.h>
#include <linux/ioctl.h>

/* The hardware has three write paths. */
#define DW200_MAX_CHN 3

/* Pixel formats. Only YUV422SP, YUV422I and YUV420SP are valid as input. */
#define DW200_FMT_YUV422SP 0
#define DW200_FMT_YUV422I  1
#define DW200_FMT_YUV420SP 2
#define DW200_FMT_YUV444   3
#define DW200_FMT_RGB888   4
#define DW200_FMT_RGB888P  5

/* Line length in bytes must be a multiple of this. */
#define DW200_STRIDE_ALIGN 16

/**
 * struct dw200_import_dmabuf - turn a dma-buf fd into a physical address
 * @fd:        dma-buf file descriptor, must be physically contiguous DDR
 * @reserved:  must be zero
 * @phys_addr: filled in by the driver
 *
 * The mapping is kept until DW200_IOC_RELEASE_DMABUF or close().
 */
struct dw200_import_dmabuf {
	__s32 fd;
	__u32 reserved;
	__u64 phys_addr;
};

/**
 * struct dw200_crop - inclusive pixel window taken from the input frame
 *
 * A window narrower or shorter than two pixels disables cropping for that
 * channel, which is the way to say "use the whole frame".
 */
struct dw200_crop {
	__u32 left;
	__u32 top;
	__u32 right;
	__u32 bottom;
};

/**
 * struct dw200_chn - one of the three output paths
 * @enable: non-zero to use this path
 * @crop:   window taken from the input frame
 * @width:  output width in pixels
 * @height: output height in pixels
 * @format: one of DW200_FMT_*
 * @stride: output line length in bytes, 0 for width rounded up to 16
 */
struct dw200_chn {
	__u32 enable;
	struct dw200_crop crop;
	__u32 width;
	__u32 height;
	__u32 format;
	__u32 stride;
	__u32 reserved[2];
};

/**
 * struct dw200_config - everything that stays put between frames
 * @in_stride: input line length in bytes, 0 for width rounded up to 16
 */
struct dw200_config {
	__u32 in_width;
	__u32 in_height;
	__u32 in_format;
	__u32 in_stride;
	struct dw200_chn chn[DW200_MAX_CHN];
	__u32 reserved[4];
};

/**
 * struct dw200_frame - physical addresses for one scaling job
 * @in_y, @in_cb, @in_cr: input planes, unused planes may be zero
 * @out_y, @out_cb, @out_cr: output planes per channel
 *
 * A channel whose @out_y is zero is skipped for this frame even if it was
 * enabled by DW200_IOC_CONFIG.
 */
struct dw200_frame {
	__u64 in_y;
	__u64 in_cb;
	__u64 in_cr;
	__u64 out_y[DW200_MAX_CHN];
	__u64 out_cb[DW200_MAX_CHN];
	__u64 out_cr[DW200_MAX_CHN];
};

/* Bits reported in struct dw200_wait.error_mask. */
#define DW200_ERR_MI0_BUS_TIMEOUT (1u << 0)
#define DW200_ERR_MI0_BUS_ERROR   (1u << 1)
#define DW200_ERR_MI1_BUS_TIMEOUT (1u << 2)
#define DW200_ERR_MI1_BUS_ERROR   (1u << 3)
#define DW200_ERR_MI2_BUS_TIMEOUT (1u << 4)
#define DW200_ERR_MI2_BUS_ERROR   (1u << 5)
/* Not a hardware bit: the frame never finished and the engine was reset. */
#define DW200_ERR_TIMEOUT         (1u << 31)

/**
 * struct dw200_wait - wait for the frame started by DW200_IOC_START_FRAME
 * @timeout_ms: how long to wait, 0 means one second
 * @done_mask:  bit per channel that finished writing
 * @error_mask: DW200_ERR_* bits, zero on success
 */
struct dw200_wait {
	__u32 timeout_ms;
	__u32 done_mask;
	__u32 error_mask;
	__u32 reserved;
};

#define DW200_IOC_MAGIC 'D'

#define DW200_IOC_IMPORT_DMABUF  _IOWR(DW200_IOC_MAGIC, 0, struct dw200_import_dmabuf)
#define DW200_IOC_CONFIG         _IOW(DW200_IOC_MAGIC, 1, struct dw200_config)
#define DW200_IOC_START_FRAME    _IOW(DW200_IOC_MAGIC, 2, struct dw200_frame)
#define DW200_IOC_WAIT_FRAME     _IOWR(DW200_IOC_MAGIC, 3, struct dw200_wait)
#define DW200_IOC_RESET          _IO(DW200_IOC_MAGIC, 4)
#define DW200_IOC_RELEASE_DMABUF _IOW(DW200_IOC_MAGIC, 5, __s32)

#endif /* _UAPI_LINUX_K230_DW200_H */
