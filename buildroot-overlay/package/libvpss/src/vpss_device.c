/*
 * libvpss - the one scale engine handle shared by every group in the process.
 *
 * /dev/dw200 admits a single opener, so the handle is refcounted here and
 * groups take turns on it under one mutex. The same mutex also protects the
 * import cache, which exists because the driver keeps one mapping per import
 * call: importing the same buffer twice would leak the first mapping until
 * close().
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "vpss_internal.h"

#define VPSS_DEV_PATH "/dev/dw200"

struct vpss_import {
	int fd;
	unsigned refs;
	uint64_t phys;
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_fd = -1;
static unsigned g_refs;
static const void *g_cfg_owner;

static struct vpss_import *g_imports;
static unsigned g_nimports;
static unsigned g_imports_cap;

void vpss_device_lock(void)
{
	pthread_mutex_lock(&g_lock);
}

void vpss_device_unlock(void)
{
	pthread_mutex_unlock(&g_lock);
}

int vpss_device_fd(void)
{
	return g_fd;
}

const void *vpss_device_cfg_owner(void)
{
	return g_cfg_owner;
}

void vpss_device_set_cfg_owner(const void *owner)
{
	g_cfg_owner = owner;
}

int vpss_device_get(void)
{
	int ret = KD_VPSS_OK;

	pthread_mutex_lock(&g_lock);

	if (g_refs == 0) {
		g_fd = open(VPSS_DEV_PATH, O_RDWR | O_CLOEXEC);
		if (g_fd < 0) {
			switch (errno) {
			case EPERM:
			case EACCES:
				VPSS_ERR("%s needs root (CAP_SYS_RAWIO)",
					 VPSS_DEV_PATH);
				ret = KD_VPSS_ERR_PERM;
				break;
			case EBUSY:
				VPSS_ERR("%s is already open in another process",
					 VPSS_DEV_PATH);
				ret = KD_VPSS_ERR_STATE;
				break;
			default:
				VPSS_ERR("cannot open %s: %s", VPSS_DEV_PATH,
					 strerror(errno));
				ret = KD_VPSS_ERR_NODEV;
				break;
			}
			goto out;
		}
		g_cfg_owner = NULL;
		VPSS_INFO("opened %s", VPSS_DEV_PATH);
	}

	g_refs++;

out:
	pthread_mutex_unlock(&g_lock);
	return ret;
}

void vpss_device_put(void)
{
	pthread_mutex_lock(&g_lock);

	if (g_refs > 0 && --g_refs == 0) {
		/* close() resets the engine and drops every mapping. */
		close(g_fd);
		g_fd = -1;
		g_cfg_owner = NULL;
		free(g_imports);
		g_imports = NULL;
		g_nimports = 0;
		g_imports_cap = 0;
		VPSS_INFO("closed %s", VPSS_DEV_PATH);
	}

	pthread_mutex_unlock(&g_lock);
}

static struct vpss_import *vpss_import_find(int fd)
{
	unsigned i;

	for (i = 0; i < g_nimports; i++)
		if (g_imports[i].fd == fd)
			return &g_imports[i];

	return NULL;
}

int vpss_device_import(int fd, uint64_t *phys)
{
	struct dw200_import_dmabuf imp;
	struct vpss_import *slot;

	slot = vpss_import_find(fd);
	if (slot) {
		slot->refs++;
		*phys = slot->phys;
		return KD_VPSS_OK;
	}

	if (g_nimports == g_imports_cap) {
		unsigned cap = g_imports_cap ? g_imports_cap * 2 : 16;
		struct vpss_import *grown;

		grown = realloc(g_imports, cap * sizeof(*grown));
		if (!grown)
			return KD_VPSS_ERR_NOMEM;
		g_imports = grown;
		g_imports_cap = cap;
	}

	memset(&imp, 0, sizeof(imp));
	imp.fd = fd;
	if (ioctl(g_fd, DW200_IOC_IMPORT_DMABUF, &imp) < 0) {
		/* EINVAL is a scattered buffer, ERANGE one outside DDR. Both
		 * mean the caller handed over memory the engine cannot use. */
		VPSS_ERR("importing fd %d failed: %s", fd, strerror(errno));
		return errno == EINVAL || errno == ERANGE ? KD_VPSS_ERR_INVAL :
							    KD_VPSS_ERR_IO;
	}

	slot = &g_imports[g_nimports++];
	slot->fd = fd;
	slot->refs = 1;
	slot->phys = imp.phys_addr;

	*phys = imp.phys_addr;
	VPSS_DBG("imported fd %d at 0x%llx", fd, (unsigned long long)imp.phys_addr);

	return KD_VPSS_OK;
}

void vpss_device_release(int fd)
{
	struct vpss_import *slot = vpss_import_find(fd);
	__s32 arg = fd;

	if (!slot || --slot->refs > 0)
		return;

	ioctl(g_fd, DW200_IOC_RELEASE_DMABUF, &arg);

	*slot = g_imports[--g_nimports];
}
