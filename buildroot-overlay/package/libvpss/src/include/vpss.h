/*
 * libvpss - video processing sub-system for K230 Linux
 *
 * A thin wrapper over the K230 scale engine (DW200/VSE, exposed as
 * /dev/dw200). Plain C, no dependencies, does not link ffmpeg.
 *
 * What the hardware does, and therefore what this library is for: one frame
 * goes in, up to three come out, each with its own crop, size and pixel
 * format. That is the shape of "decode once, feed display and AI and the
 * recorder" - the reason this library exists.
 *
 *     decoder frame --> [ VSE ] --> 960x540  display
 *                          |------> 640x320  AI
 *                          '------> pass     recorder (no hardware at all)
 *
 * Four things shape this API:
 *
 *   1. Nothing is allocated here. Input frames come from the decoder, output
 *      frames from DRM, and both are handed over as dmabuf fds. The scale
 *      engine only ever imports, exactly like the VPU.
 *
 *   2. kd_vpss_put_frame() is synchronous. The engine has one register set
 *      and no queue, so a frame is scaled start to finish before the next one
 *      can begin; a worker thread would only move that same wait somewhere
 *      else. When the call returns, every channel that had room has a fresh
 *      frame and the input frame is free again - which is the whole point:
 *      a slow consumer holds its own small output buffer, never the decoder's.
 *
 *   3. A channel with no free output buffer is skipped for that frame rather
 *      than stalling the group. A consumer that cannot keep up drops frames
 *      on its own channel and leaves the others alone.
 *
 *   4. Pass-through channels exist because the best scaling is sometimes no
 *      scaling. A recorder wants the full resolution frame, so it gets a
 *      reference to the input frame instead of a downscaled copy. Those
 *      references are what kd_vpss_reclaim_frame() tracks.
 *
 * One process, one engine: /dev/dw200 admits a single opener, so every group
 * in a process shares one handle and takes turns on it. Groups in *different*
 * processes cannot coexist.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef VPSS_H
#define VPSS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KD_VPSS_VERSION_MAJOR 1
#define KD_VPSS_VERSION_MINOR 0

/* Hardware write paths. A group may hold more channels than this as long as
 * no more than three of them are KD_VPSS_CHN_SCALE; pass-through channels
 * cost no hardware. */
#define KD_VPSS_MAX_SCALE_CHN 3
#define KD_VPSS_MAX_CHN 4

/* YUV444 and RGB888P are three planes, NV12 and NV16 two, YUYV and RGB888
 * one. */
#define KD_VPSS_MAX_PLANES 3

/* ========================================================================
 * Error codes
 *
 * Every function returns int: KD_VPSS_OK on success, negative on error.
 * KD_VPSS_ERR_AGAIN is part of normal operation, not a failure.
 *
 * The names are spelled out rather than borrowed from vcodec.h because an
 * application that decodes and scales includes both headers.
 * ======================================================================== */

#define KD_VPSS_OK 0
#define KD_VPSS_ERR_AGAIN (-1) /* nothing ready / no free slot, retry later */
#define KD_VPSS_ERR_INVAL (-2) /* bad argument */
#define KD_VPSS_ERR_NOMEM (-3) /* out of memory */
#define KD_VPSS_ERR_IO (-4) /* ioctl failed, or the engine reported an error */
#define KD_VPSS_ERR_NODEV (-5) /* /dev/dw200 missing, or already open elsewhere */
#define KD_VPSS_ERR_STATE (-6) /* called at the wrong time */
#define KD_VPSS_ERR_PERM (-7) /* not root: the engine takes physical addresses */

/** Turn an error code into a readable string. Static storage, do not free. */
const char *kd_vpss_strerror(int err);

typedef enum {
	KD_VPSS_LOG_NONE = 0,
	KD_VPSS_LOG_ERROR,
	KD_VPSS_LOG_WARN,
	KD_VPSS_LOG_INFO,
	KD_VPSS_LOG_DEBUG,
} kd_vpss_log_level;

/** Set the log level, default KD_VPSS_LOG_ERROR. Logs go to stderr. */
void kd_vpss_set_log_level(kd_vpss_log_level level);

/* ========================================================================
 * Pixel formats
 * ======================================================================== */

typedef enum {
	KD_VPSS_FMT_NV12 = 0, /* 4:2:0, Y plane then interleaved CbCr */
	KD_VPSS_FMT_NV16, /* 4:2:2, Y plane then interleaved CbCr */
	KD_VPSS_FMT_YUYV, /* 4:2:2 packed, one plane */
	KD_VPSS_FMT_YUV444P, /* three full size planes */
	KD_VPSS_FMT_RGB888, /* packed, one plane, 3 bytes per pixel */
	KD_VPSS_FMT_RGB888P, /* three full size planes */
} kd_vpss_fmt;

/**
 * Whether a format can be read back out of DDR.
 *
 * Only NV12, NV16 and YUYV can: the engine's DDR read port understands
 * nothing else. Output has no such restriction, so NV12 in and RGB888 out is
 * fine while the reverse is not.
 */
bool kd_vpss_fmt_can_be_input(kd_vpss_fmt fmt);

/** Number of planes a format occupies. */
unsigned kd_vpss_fmt_planes(kd_vpss_fmt fmt);

/**
 * Bytes per line for a packed frame of this width.
 *
 * The result is always a multiple of 16, which the engine requires, and it
 * accounts for the bytes per pixel - a YUYV line is twice the width and an
 * RGB888 line three times. Hand this to DRM when allocating, and to
 * kd_vpss_grp_cfg.stride / kd_vpss_chn_cfg.stride when the frame is packed.
 */
unsigned kd_vpss_default_stride(kd_vpss_fmt fmt, unsigned width);

/**
 * Work out how a frame is laid out.
 *
 * @param sizes    filled with the bytes in each plane
 * @param nplanes  filled with how many of them there are, may be NULL
 *
 * Returns the total byte count, which is the size to ask DRM for when the
 * whole frame lives in one allocation.
 */
size_t kd_vpss_plane_sizes(kd_vpss_fmt fmt, unsigned stride, unsigned height,
			   size_t sizes[KD_VPSS_MAX_PLANES], unsigned *nplanes);

/* ========================================================================
 * Geometry
 * ======================================================================== */

/**
 * A crop window in input pixels, both ends included: a 100 pixel wide window
 * starting at 0 is left 0, right 99.
 *
 * All four fields zero means no crop, which is why the whole-frame case needs
 * no special value.
 */
typedef struct {
	unsigned left;
	unsigned top;
	unsigned right;
	unsigned bottom;
} kd_vpss_rect;

/**
 * One plane of a frame.
 *
 * A decoder hands out NV12 as two separate dmabufs, while a DRM dumb buffer
 * holds both planes in one allocation at an offset - hence a per plane fd
 * *and* a per plane offset. Use kd_vpss_commit_*_single() for the second case
 * and skip filling this in.
 */
typedef struct {
	int fd; /* dmabuf fd. Borrowed; it must outlive the group */
	size_t offset; /* byte offset of this plane inside the dmabuf */
	size_t size; /* bytes in this plane, 0 = derive from the format */
} kd_vpss_plane;

/* ========================================================================
 * Group - one input stream
 * ======================================================================== */

typedef struct kd_vpss_grp kd_vpss_grp;

typedef struct {
	unsigned width;
	unsigned height;
	kd_vpss_fmt format; /* NV12, NV16 or YUYV; see kd_vpss_fmt_can_be_input */

	/* Bytes per line of an input frame. 0 means packed rows, as
	 * kd_vpss_default_stride() computes them. Pass what the decoder
	 * reported in kd_dec_frameinfo.plane_stride[0] when it differs. */
	unsigned stride;

	/* How many input slots the group has. Use the same count as the
	 * decoder's output group so the indices line up one to one. */
	unsigned buffer_count;
} kd_vpss_grp_cfg;

/** Fill in a default config. Always call it before setting fields, or fields
 *  added in a later version will hold garbage. */
void kd_vpss_grp_cfg_default(kd_vpss_grp_cfg *cfg);

int kd_vpss_create_grp(kd_vpss_grp **grp, const kd_vpss_grp_cfg *cfg);

/**
 * Register one input frame, plane by plane.
 *
 * This is the decoder case: kd_bufgroup_commit_planes() gave the decoder the
 * same fds, and the same indices, so the index a kd_frame comes back with is
 * the index to put here and the index to hand to kd_vpss_put_frame().
 *
 * @param index    application index, < buffer_count, each used once
 * @param planes   one entry per plane, in Y, Cb, Cr order
 * @param nplanes  must match kd_vpss_fmt_planes(cfg.format)
 */
int kd_vpss_commit_in(kd_vpss_grp *grp, unsigned index,
		      const kd_vpss_plane *planes, unsigned nplanes);

/**
 * Register one input frame that lives in a single dmabuf.
 *
 * The plane offsets follow from the format, the stride and the height, which
 * is how a DRM dumb buffer is laid out. The buffer must be at least as large
 * as kd_vpss_plane_sizes() says.
 */
int kd_vpss_commit_in_single(kd_vpss_grp *grp, unsigned index, int dmabuf_fd);

/* ========================================================================
 * Channels - the outputs
 * ======================================================================== */

typedef enum {
	/* Crop, resize and convert in hardware, into this channel's own
	 * buffers. At most three of these per group. */
	KD_VPSS_CHN_SCALE = 0,

	/* No hardware at all: the consumer is handed a reference to the input
	 * frame itself. For anything that wants the picture at full size - a
	 * recorder, a snapshot - where a downscaled copy would be strictly
	 * worse. Costs one reference on the input frame, which is what delays
	 * kd_vpss_reclaim_frame(). */
	KD_VPSS_CHN_PASS,
} kd_vpss_chn_type;

typedef struct {
	kd_vpss_chn_type type;

	/* Which part of the input frame to take. All zero = the whole frame.
	 * Ignored by pass-through channels. */
	kd_vpss_rect crop;

	/* Output size. SCALE only; both up and down scaling work, and the
	 * aspect ratio is whatever these two say - nothing is preserved for
	 * you. */
	unsigned width;
	unsigned height;

	kd_vpss_fmt format; /* SCALE only, any format */
	unsigned stride; /* SCALE only, 0 = packed rows */

	/* How many output frames rotate on this channel. SCALE only.
	 *
	 * One is being written by the engine and the rest are in the
	 * consumer's hands, so this is "how many frames may the consumer hold
	 * at once, plus one". Two is enough for a display that shows one and
	 * queues one; an AI path that takes 200ms per inference wants three
	 * or four so the group is not waiting on it. Running out is not an
	 * error - the channel simply skips that frame. */
	unsigned buffer_count;
} kd_vpss_chn_cfg;

/** Fill in a default config. */
void kd_vpss_chn_cfg_default(kd_vpss_chn_cfg *cfg);

/**
 * Add a channel. Call it after kd_vpss_create_grp() and before
 * kd_vpss_start(); channels cannot be added to a running group.
 *
 * @param chn  channel number, < KD_VPSS_MAX_CHN, chosen by you and used in
 *             every later call. They need not be contiguous.
 */
int kd_vpss_add_chn(kd_vpss_grp *grp, unsigned chn,
		    const kd_vpss_chn_cfg *cfg);

/**
 * Register one output frame of a SCALE channel, plane by plane.
 * Pass-through channels have no buffers of their own and reject this.
 */
int kd_vpss_commit_out(kd_vpss_grp *grp, unsigned chn, unsigned index,
		       const kd_vpss_plane *planes, unsigned nplanes);

/** Register one output frame that lives in a single dmabuf. */
int kd_vpss_commit_out_single(kd_vpss_grp *grp, unsigned chn, unsigned index,
			      int dmabuf_fd);

/* ========================================================================
 * Running
 * ======================================================================== */

/**
 * Import every committed buffer and check the configuration over.
 *
 * Every input slot and every output slot of every SCALE channel must be
 * committed by now; a gap is an error, not an empty slot.
 */
int kd_vpss_start(kd_vpss_grp *grp);

/**
 * A frame, as handed to a consumer.
 *
 * For a SCALE channel it describes that channel's own output buffer. For a
 * pass-through channel it describes the input frame, unchanged.
 */
typedef struct {
	unsigned index; /* index within the channel, or the input index for PASS */

	unsigned nplanes;
	int fd[KD_VPSS_MAX_PLANES]; /* the dmabuf each plane lives in */
	size_t offset[KD_VPSS_MAX_PLANES]; /* where in it */
	size_t size[KD_VPSS_MAX_PLANES]; /* how many bytes */
	uint64_t phys[KD_VPSS_MAX_PLANES]; /* physical address, for another IP */

	unsigned width;
	unsigned height;
	unsigned stride;
	kd_vpss_fmt format;

	int64_t pts; /* carried over from kd_vpss_put_frame() unchanged */

	unsigned _chn; /* library internal, do not touch */
} kd_vpss_frame;

/**
 * Scale one frame into every channel, and wait for the engine to finish.
 *
 * On return each channel that had a free output buffer holds a new frame,
 * ready for kd_vpss_get_chn_frame(). Channels that did not are skipped, and
 * their bit is clear in @chn_mask.
 *
 * The call blocks for as long as the engine takes, around a millisecond for
 * 1080p into three outputs. That is the hardware's own time; it has one
 * register set and no queue, so nothing can overlap with it anyway.
 *
 * @param in_index  index of an input frame committed earlier
 * @param pts       timestamp of your choosing, copied to every output frame
 * @param chn_mask  bit n set = channel n produced a frame. May be NULL
 *
 * KD_VPSS_ERR_AGAIN means no channel could take the frame - every one of them
 * is out of buffers. The input frame was not touched and can go straight
 * back upstream.
 */
int kd_vpss_put_frame(kd_vpss_grp *grp, unsigned in_index, int64_t pts,
		      unsigned *chn_mask);

/**
 * Ask which input frame may go back to the decoder.
 *
 * With no pass-through channel in the group this returns the frame that was
 * just submitted, because scaling finished before kd_vpss_put_frame()
 * returned. With one, the frame stays out until the consumer has released it.
 * Draining it in a loop after every put_frame is correct either way:
 *
 *     kd_vpss_put_frame(grp, idx, pts, NULL);
 *     while (kd_vpss_reclaim_frame(grp, &done) == KD_VPSS_OK)
 *             kd_dec_release_frame(dec, &frames[done]);
 *
 * KD_VPSS_ERR_AGAIN means nothing is free yet.
 */
int kd_vpss_reclaim_frame(kd_vpss_grp *grp, unsigned *in_index);

/**
 * Take the frame a channel produced.
 *
 * There is no timeout because there is nothing to wait for: the engine was
 * already done when kd_vpss_put_frame() returned, so a frame is either
 * waiting or was never produced. KD_VPSS_ERR_AGAIN means the latter.
 *
 * The frame must be given back with kd_vpss_release_chn_frame() once the
 * consumer is done, or the channel runs out and starts skipping.
 */
int kd_vpss_get_chn_frame(kd_vpss_grp *grp, unsigned chn, kd_vpss_frame *f);

/** Hand a frame back to its channel. */
int kd_vpss_release_chn_frame(kd_vpss_grp *grp, unsigned chn,
			      const kd_vpss_frame *f);

/**
 * How many frames this channel skipped for want of a free buffer, since the
 * group started. A number that keeps climbing means the consumer is too slow
 * or its buffer_count is too low.
 */
unsigned kd_vpss_chn_dropped(const kd_vpss_grp *grp, unsigned chn);

/**
 * Stop the group. Frames still out with consumers are reclaimed, so release
 * them first if the memory is about to be freed.
 */
int kd_vpss_stop(kd_vpss_grp *grp);

/** Release the engine handle and everything the group imported. The dmabuf
 *  fds handed over by kd_vpss_commit_*() are left alone. */
void kd_vpss_destroy_grp(kd_vpss_grp *grp);

#ifdef __cplusplus
}
#endif

#endif /* VPSS_H */
