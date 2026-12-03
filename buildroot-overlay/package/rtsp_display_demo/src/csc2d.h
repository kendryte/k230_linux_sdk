/*
 * NV12 to RGB, on the K230's 2D engine.
 *
 * The display controller has three video layers that take NV12 - exactly what
 * the decoder produces - and four OSD layers that only take RGB. So from the
 * fourth channel on there is a format to bridge, and the 2D engine (kernel
 * module nonai2d, node "nonai-2d") does it in hardware: decoder memory in,
 * display memory out, the CPU never touching a pixel.
 *
 * Two things about this engine shape the interface:
 *
 *   - it has no stride. The kernel works every line start out from the width
 *     alone, so a decoder frame whose lines are padded has to be described as
 *     being as wide as its stride. The extra columns are converted too; they
 *     sit to the right of the picture and are simply not shown. Pass the
 *     decoder's stride as @width and keep the real width for DRM.
 *
 *   - its memory is uncached. Reading a converted frame back on the CPU runs
 *     at about 95 MB/s - a tenth of the write speed - so the colour check in
 *     the player reads one pixel once per channel and never again.
 *
 * Source and destination are the same size: the only scaler in the chip is in
 * the decoder, and it has already run by the time a frame gets here.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef CSC2D_H
#define CSC2D_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct csc2d;

/**
 * Open the 2D node and set it up to convert NV12 at @width x @height into
 * @dst_fourcc (a V4L2 fourcc) at the same size.
 *
 * @dev    the node, e.g. "/dev/video4". Never NULL: probing has to happen
 *         once, up front, and not inside every component that wants a node.
 * @width  bytes per line of the source, not its visible width - see above
 * @nsrc   how many decoder frames will be bound. One V4L2 buffer index is
 *         kept per frame so that an imported dmabuf is attached once rather
 *         than on every conversion
 * @ndst   how many destination frames will be bound
 *
 * Returns NULL and explains itself on stderr.
 */
struct csc2d *csc2d_open(const char *dev, unsigned width, unsigned height,
			 uint32_t dst_fourcc, unsigned nsrc, unsigned ndst);

/** Bytes per line the engine will write. The destination buffer must match
 *  this exactly, or the picture shears. */
unsigned csc2d_dst_bytesperline(const struct csc2d *c);

/** Bytes in one destination frame. */
size_t csc2d_dst_size(const struct csc2d *c);

/** The node it is running on, for the startup banner. */
const char *csc2d_dev(const struct csc2d *c);

/**
 * Name a source frame. @fds and @sizes are one entry per plane - two for
 * NV12, which is how the decoder hands them out. Borrowed, not closed.
 */
int csc2d_bind_src(struct csc2d *c, unsigned index, const int *fds,
		   const size_t *sizes, unsigned nplanes);

/** Name a destination frame. Borrowed, not closed. */
int csc2d_bind_dst(struct csc2d *c, unsigned index, int fd, size_t size);

/** Start both queues. Call it once, after everything is bound. */
int csc2d_start(struct csc2d *c);

/**
 * Convert source frame @src into destination frame @dst and wait for it.
 *
 * Returns 0, or a negative errno after saying so on stderr. On failure the
 * destination is unchanged, so the last good picture stays on screen.
 */
int csc2d_run(struct csc2d *c, unsigned src, unsigned dst, int timeout_ms);

/** Conversions done so far, for the closing summary. */
unsigned long csc2d_passes(const struct csc2d *c);

void csc2d_close(struct csc2d *c);

#ifdef __cplusplus
}
#endif

#endif /* CSC2D_H */
