/*
 * Finding a V4L2 node by driver name, without opening anything. See v4l2node.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "v4l2node.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define V4L2NODE_MAX 64

/*
 * /sys/class/video4linux/videoN/device/driver is a symlink into
 * /sys/bus/.../drivers/<name>, so the last component of the target is the
 * driver name. Reading a symlink does not open the device.
 */
static int driver_of(unsigned n, char *out, size_t len)
{
	char link[128];
	char target[256];
	ssize_t got;
	const char *base;

	snprintf(link, sizeof(link),
		 "/sys/class/video4linux/video%u/device/driver", n);

	got = readlink(link, target, sizeof(target) - 1);
	if (got < 0)
		return -errno;
	target[got] = '\0';

	base = strrchr(target, '/');
	base = base != NULL ? base + 1 : target;

	snprintf(out, len, "%s", base);
	return 0;
}

int v4l2node_find(const char *driver, unsigned skip, char *path, size_t len)
{
	unsigned n;

	if (driver == NULL || path == NULL || len == 0)
		return -EINVAL;

	for (n = 0; n < V4L2NODE_MAX; n++) {
		char name[64];

		if (driver_of(n, name, sizeof(name)) != 0)
			continue;
		if (strcmp(name, driver) != 0)
			continue;
		if (skip > 0) {
			skip--;
			continue;
		}

		snprintf(path, len, "/dev/video%u", n);
		return 0;
	}

	return -ENODEV;
}
