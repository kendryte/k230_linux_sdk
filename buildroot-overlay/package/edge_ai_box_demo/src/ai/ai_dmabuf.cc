/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "ai_dmabuf.h"

/*
 * Taken from the driver. The SDK's userspace headers declare the same thing
 * but name the node /dev/ai2d, which does not exist; the real one is
 * /dev/k230-ai2d.
 */
struct ai2d_import_dmabuf {
	int fd;
	uintptr_t addr;
};

#define AI2D_IMPORT_DMABUF _IOWR('A', 0, struct ai2d_import_dmabuf)
#define AI2D_REMOVE_DMABUF _IOW('A', 1, int)

#define AI2D_DEV "/dev/k230-ai2d"

int ai2d_dmabuf_open(void)
{
	/*
	 * Opening the device resets the driver's list of imports, so this has
	 * to happen before anything is imported - including by the nncase
	 * runtime, which opens the same node when it builds an AI2D schedule.
	 * Importing after that point leaves the mapping live but off the list,
	 * which costs a few bytes of kernel memory and nothing else; importing
	 * before it and then having the runtime close the node would take the
	 * mapping away underneath us.
	 */
	int fd = open(AI2D_DEV, O_RDWR | O_CLOEXEC);

	if (fd < 0)
		fprintf(stderr, "ai2d: open %s: %s\n", AI2D_DEV,
			strerror(errno));
	return fd;
}

int ai2d_dmabuf_phys(int dev_fd, int dmabuf_fd, uintptr_t *phys)
{
	struct ai2d_import_dmabuf arg;

	if (dev_fd < 0 || dmabuf_fd < 0 || !phys)
		return -EINVAL;

	memset(&arg, 0, sizeof(arg));
	arg.fd = dmabuf_fd;

	if (ioctl(dev_fd, AI2D_IMPORT_DMABUF, &arg) != 0) {
		int err = errno ? -errno : -EIO;

		fprintf(stderr, "ai2d: import dmabuf %d: %s\n", dmabuf_fd,
			strerror(errno));
		return err;
	}

	if (arg.addr == 0) {
		fprintf(stderr, "ai2d: import dmabuf %d gave address 0\n",
			dmabuf_fd);
		return -EFAULT;
	}

	*phys = arg.addr;
	return 0;
}

void ai2d_dmabuf_release(int dev_fd, int dmabuf_fd)
{
	if (dev_fd < 0 || dmabuf_fd < 0)
		return;
	ioctl(dev_fd, AI2D_REMOVE_DMABUF, dmabuf_fd);
}
