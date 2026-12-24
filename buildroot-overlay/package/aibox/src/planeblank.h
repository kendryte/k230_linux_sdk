/*
 * Turning a display layer off.
 *
 * package/display can hand a plane out and take it back, but taking it back
 * only unlinks it from a list: the layer keeps scanning out whatever
 * framebuffer it was last given. That did not matter while the number of
 * channels was fixed for the life of the process. It matters now - deleting a
 * channel from the web page leaves its layer frozen on the last picture it
 * ever decoded, sitting on top of the re-arranged grid.
 *
 * So the layer has to be detached from the CRTC, which is one atomic commit
 * with FB_ID and CRTC_ID set to zero. That is deliberately kept here rather
 * than added to package/display: other demos in the tree link against the
 * same library and none of them needs it.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AIBOX_PLANEBLANK_H
#define AIBOX_PLANEBLANK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Detach plane @plane_id from its CRTC so that it shows nothing.
 *
 * The commit is synchronous and asks for no page-flip event, so it neither
 * waits for vsync nor adds an event the caller would have to drain. Call it
 * before releasing the framebuffers that were on the layer: removing a
 * framebuffer that is still being scanned out is what leaves the layer
 * showing a stale picture in the first place.
 *
 * The caller must not have an atomic request of its own open on this plane -
 * this builds a separate one, and a later commit of the first would put the
 * layer back.
 *
 * Returns 0, or a negative errno.
 */
int plane_blank(int drm_fd, uint32_t plane_id);

#ifdef __cplusplus
}
#endif

#endif /* AIBOX_PLANEBLANK_H */
