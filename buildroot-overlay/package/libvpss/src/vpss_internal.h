/*
 * libvpss internals. Not installed.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef VPSS_INTERNAL_H
#define VPSS_INTERNAL_H

#include <pthread.h>
#include <stdint.h>

#include <linux/k230_dw200.h>

#include "vpss.h"

/* ------------------------------------------------------------------ */
/* logging                                                             */
/* ------------------------------------------------------------------ */

extern kd_vpss_log_level vpss_log_level;

void vpss_log(kd_vpss_log_level level, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));

#define VPSS_ERR(...) vpss_log(KD_VPSS_LOG_ERROR, __VA_ARGS__)
#define VPSS_WARN(...) vpss_log(KD_VPSS_LOG_WARN, __VA_ARGS__)
#define VPSS_INFO(...) vpss_log(KD_VPSS_LOG_INFO, __VA_ARGS__)
#define VPSS_DBG(...) vpss_log(KD_VPSS_LOG_DEBUG, __VA_ARGS__)

/* ------------------------------------------------------------------ */
/* format helpers                                                      */
/* ------------------------------------------------------------------ */

/** Map a library format onto the DW200_FMT_* the driver expects. */
uint32_t vpss_fmt_to_dw200(kd_vpss_fmt fmt);

/** Bytes per pixel of one row, used to size a packed stride. */
unsigned vpss_fmt_row_bytes_per_pixel(kd_vpss_fmt fmt);

/* ------------------------------------------------------------------ */
/* the engine, shared by every group in the process                    */
/*
 * /dev/dw200 admits one opener, so the handle is a refcounted singleton and
 * groups take turns on it under vpss_device_lock(). The engine holds the
 * configuration of whichever group went last, so a group that finds someone
 * else's configuration in place writes its own back before submitting.
 */
/* ------------------------------------------------------------------ */

int vpss_device_get(void);
void vpss_device_put(void);
int vpss_device_fd(void);

void vpss_device_lock(void);
void vpss_device_unlock(void);

/** Who configured the engine last. Compared against a group pointer. */
const void *vpss_device_cfg_owner(void);
void vpss_device_set_cfg_owner(const void *owner);

/**
 * Import a dmabuf and return its physical address.
 *
 * Imports are cached per fd for the whole process: the driver keeps one
 * mapping per call, so importing the same buffer from two groups twice would
 * leak one of them. Must be called with the device lock held.
 */
int vpss_device_import(int fd, uint64_t *phys);
void vpss_device_release(int fd);

/* ------------------------------------------------------------------ */
/* groups                                                              */
/* ------------------------------------------------------------------ */

struct vpss_buf {
	bool committed;
	unsigned nplanes;
	int fd[KD_VPSS_MAX_PLANES];
	size_t offset[KD_VPSS_MAX_PLANES];
	size_t size[KD_VPSS_MAX_PLANES];
	uint64_t phys[KD_VPSS_MAX_PLANES]; /* filled in at start */
	bool imported;
};

struct vpss_chn {
	bool present;
	kd_vpss_chn_type type;
	kd_vpss_chn_cfg cfg;

	/* SCALE only */
	int hw_path; /* 0..2, -1 for pass-through */
	unsigned stride;
	struct vpss_buf *bufs;
	unsigned count;

	/* free[] holds the slots the engine may write into, ready[] the ones
	 * waiting for the consumer. A slot is in exactly one of the two, or
	 * in neither while the consumer holds it. */
	unsigned *free_list;
	unsigned nfree;
	unsigned *ready_list;
	unsigned nready;
	int64_t *pts; /* per slot, set when the engine fills it */

	unsigned dropped;
};

struct kd_vpss_grp {
	kd_vpss_grp_cfg cfg;
	unsigned stride;
	bool started;

	struct vpss_buf *in_bufs;
	unsigned in_count;

	/* Pass-through references still out with consumers, per input slot,
	 * plus the queue of slots that have come all the way back. */
	unsigned *in_refs;
	unsigned *reclaim_list;
	unsigned nreclaim;

	struct vpss_chn chn[KD_VPSS_MAX_CHN];
	unsigned nscale;

	/* The register-level configuration this group wants, built once at
	 * start() and replayed whenever another group has been in between. */
	struct dw200_config hw_cfg;
	/* hw path -> channel number */
	int path_chn[DW200_MAX_CHN];

	pthread_mutex_t lock;
};

#endif /* VPSS_INTERNAL_H */
