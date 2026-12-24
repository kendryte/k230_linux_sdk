/*
 * plane_blank - see planeblank.h for why this is not in package/display.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "planeblank.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <xf86drm.h>
#include <xf86drmMode.h>

/*
 * The property ids are looked up here rather than taken from the
 * display_plane that package/display keeps, so that this stays usable for a
 * layer the caller has already given back.
 */
static int find_props(int fd, uint32_t plane_id, uint32_t *fb_prop,
		      uint32_t *crtc_prop)
{
	drmModeObjectPropertiesPtr props;
	unsigned i;

	*fb_prop = 0;
	*crtc_prop = 0;

	props = drmModeObjectGetProperties(fd, plane_id, DRM_MODE_OBJECT_PLANE);
	if (props == NULL)
		return -errno;

	for (i = 0; i < props->count_props; i++) {
		drmModePropertyPtr p;

		p = drmModeGetProperty(fd, props->props[i]);
		if (p == NULL)
			continue;

		if (strcmp(p->name, "FB_ID") == 0)
			*fb_prop = p->prop_id;
		else if (strcmp(p->name, "CRTC_ID") == 0)
			*crtc_prop = p->prop_id;

		drmModeFreeProperty(p);
	}

	drmModeFreeObjectProperties(props);

	return (*fb_prop != 0 && *crtc_prop != 0) ? 0 : -ENOENT;
}

int plane_blank(int drm_fd, uint32_t plane_id)
{
	drmModeAtomicReqPtr req;
	uint32_t fb_prop, crtc_prop;
	int ret;

	if (drm_fd < 0 || plane_id == 0)
		return -EINVAL;

	ret = find_props(drm_fd, plane_id, &fb_prop, &crtc_prop);
	if (ret != 0) {
		printf("plane %u: no FB_ID/CRTC_ID property (%s)\n", plane_id,
		       strerror(-ret));
		return ret;
	}

	req = drmModeAtomicAlloc();
	if (req == NULL)
		return -ENOMEM;

	/*
	 * Both, and in this order. A commit that clears only FB_ID is rejected
	 * - a plane on a CRTC has to have something to scan out - and clearing
	 * only CRTC_ID leaves a framebuffer attached to a layer that is on no
	 * CRTC, which the kernel also refuses.
	 */
	if (drmModeAtomicAddProperty(req, plane_id, fb_prop, 0) < 0 ||
	    drmModeAtomicAddProperty(req, plane_id, crtc_prop, 0) < 0) {
		drmModeAtomicFree(req);
		return -ENOMEM;
	}

	/* No DRM_MODE_PAGE_FLIP_EVENT: this is not a flip, and an event here
	 * would have to be drained by a caller that is not expecting one. */
	ret = drmModeAtomicCommit(drm_fd, req, 0, NULL);
	if (ret != 0) {
		ret = -errno;
		printf("plane %u: could not be switched off: %s\n", plane_id,
		       strerror(-ret));
	}

	drmModeAtomicFree(req);

	return ret;
}
