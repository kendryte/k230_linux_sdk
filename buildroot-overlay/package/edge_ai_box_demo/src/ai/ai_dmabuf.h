/*
 * The bridge between the two halves of the pipeline that do not speak the
 * same language about memory.
 *
 * The scale engine hands out its outputs as dmabuf file descriptors. nncase
 * will wrap memory the caller already owns, but it wants a physical address
 * to go with the mapping. Neither one can produce what the other wants.
 *
 * The AI2D driver can: AI2D_IMPORT_DMABUF attaches a dmabuf to the AI2D
 * device, maps the attachment, and gives back the DMA address. That is a
 * stock bit of the SDK kernel - nothing here needs a driver change - but no
 * SDK demo calls it, so the ioctl is only declared in their headers and the
 * node is /dev/k230-ai2d rather than the /dev/ai2d those headers name.
 *
 * With it, a frame goes scale engine -> AI2D -> KPU with the CPU never
 * touching the picture. Without it the only way in is to copy the frame into
 * a tensor nncase allocated, and these are DRM buffers: a 640x360 three plane
 * RGB frame is 691 KB of memory with no cache behind it.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AI_DMABUF_H
#define AI_DMABUF_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Open the AI2D device.
 *
 * Keep it open for as long as any imported buffer is in use. The driver
 * holds one list of imports for the whole device rather than one per open
 * file, and releasing any file descriptor tears down every import on it -
 * including other code's.
 *
 * Returns a file descriptor, or -1 with errno set.
 */
int ai2d_dmabuf_open(void);

/**
 * Map @dmabuf_fd for the AI2D device and return where it lives in memory.
 *
 * The mapping stays until ai2d_dmabuf_release(), so this is called once per
 * buffer at setup and never per frame.
 *
 * The driver walks the scatter-gather list and reports the last segment it
 * sees, which is the only segment when the buffer is physically contiguous.
 * Everything this demo allocates comes from DRM and is contiguous. Memory
 * that is not would come back with an address that describes its tail.
 *
 * Returns 0, or a negative errno.
 */
int ai2d_dmabuf_phys(int dev_fd, int dmabuf_fd, uintptr_t *phys);

/** Undo one ai2d_dmabuf_phys(). */
void ai2d_dmabuf_release(int dev_fd, int dmabuf_fd);

#ifdef __cplusplus
}
#endif

#endif /* AI_DMABUF_H */
