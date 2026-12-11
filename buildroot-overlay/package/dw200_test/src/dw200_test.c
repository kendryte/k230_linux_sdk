// SPDX-License-Identifier: GPL-2.0
/*
 * Register level test for the K230 DW200 video scale engine.
 *
 * Builds one 1920x1080 NV12 test frame in a DRM buffer, hands it to /dev/dw200
 * and asks for three outputs at once: a half size copy, a cropped detail, and
 * an upscaled detail. That set is then repeated for every output format the
 * engine supports, because the write ports treat them differently: a packed
 * line is counted in samples while a planar one is counted in bytes, and a
 * format that is never asked for is a format nobody finds out is broken.
 *
 * Each output is written to /tmp so it can be looked at, and a few pixels are
 * compared against what the input says they should be. The YUV outputs are
 * checked against absolute values; the two RGB layouts are checked against
 * each other, which needs no assumption about the colour conversion.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <xf86drm.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>

#include <linux/k230_dw200.h>

#define IN_W	1920
#define IN_H	1080

#define ALIGN16(x) (((x) + 15) & ~15u)

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/* How many sample points each channel is probed at. */
#define MAX_PROBES 5

struct buffer {
	int drm_fd;
	uint32_t handle;
	int dmabuf_fd;
	size_t size;
	void *map;
	uint64_t phys;
};

static int drm_open(void)
{
	/* Dumb buffer allocation is a primary node ioctl, so no render node. */
	static const char * const nodes[] = { "/dev/dri/card0", "/dev/dri/card1" };
	unsigned i;
	int fd;

	for (i = 0; i < ARRAY_LEN(nodes); i++) {
		fd = open(nodes[i], O_RDWR | O_CLOEXEC);
		if (fd >= 0) {
			printf("drm: using %s\n", nodes[i]);
			return fd;
		}
	}

	fprintf(stderr, "drm: no usable node\n");
	return -1;
}

/*
 * One linear byte buffer, allocated as an 8bpp dumb buffer so the pitch is the
 * number of bytes we asked for.
 */
static int buffer_alloc(struct buffer *b, int drm_fd, unsigned stride, unsigned rows)
{
	struct drm_mode_create_dumb creq;
	struct drm_mode_map_dumb mreq;
	int ret;

	memset(b, 0, sizeof(*b));
	b->drm_fd = drm_fd;
	b->dmabuf_fd = -1;

	memset(&creq, 0, sizeof(creq));
	creq.width = stride;
	creq.height = rows;
	creq.bpp = 8;
	if (drmIoctl(drm_fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq) < 0) {
		fprintf(stderr, "create dumb %ux%u: %s\n", stride, rows, strerror(errno));
		return -1;
	}
	b->handle = creq.handle;
	b->size = creq.size;

	if (creq.pitch != stride) {
		fprintf(stderr, "drm gave pitch %u, asked for %u\n", creq.pitch, stride);
		return -1;
	}

	ret = drmPrimeHandleToFD(drm_fd, b->handle, DRM_CLOEXEC | DRM_RDWR,
				 &b->dmabuf_fd);
	if (ret) {
		fprintf(stderr, "prime export: %s\n", strerror(errno));
		return -1;
	}

	memset(&mreq, 0, sizeof(mreq));
	mreq.handle = b->handle;
	if (drmIoctl(drm_fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) < 0) {
		fprintf(stderr, "map dumb: %s\n", strerror(errno));
		return -1;
	}

	b->map = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED,
		      drm_fd, mreq.offset);
	if (b->map == MAP_FAILED) {
		fprintf(stderr, "mmap: %s\n", strerror(errno));
		b->map = NULL;
		return -1;
	}

	return 0;
}

static void buffer_free(struct buffer *b)
{
	struct drm_mode_destroy_dumb dreq;

	if (b->map)
		munmap(b->map, b->size);
	if (b->dmabuf_fd >= 0)
		close(b->dmabuf_fd);
	if (b->handle) {
		memset(&dreq, 0, sizeof(dreq));
		dreq.handle = b->handle;
		drmIoctl(b->drm_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dreq);
	}
	memset(b, 0, sizeof(*b));
	b->dmabuf_fd = -1;
}

static int buffer_import(struct buffer *b, int dw200, int quiet)
{
	struct dw200_import_dmabuf imp;

	memset(&imp, 0, sizeof(imp));
	imp.fd = b->dmabuf_fd;
	if (ioctl(dw200, DW200_IOC_IMPORT_DMABUF, &imp) < 0) {
		fprintf(stderr, "import fd %d: %s\n", b->dmabuf_fd, strerror(errno));
		return -1;
	}
	b->phys = imp.phys_addr;
	if (!quiet)
		printf("  fd %2d -> 0x%08llx, %zu bytes\n", b->dmabuf_fd,
		       (unsigned long long)b->phys, b->size);

	return 0;
}

/* ------------------------------------------------------------------ */
/* pixel formats                                                       */
/* ------------------------------------------------------------------ */

/*
 * @step is the distance in bytes between two neighbouring samples of plane 0,
 * which is what tells a packed layout from a planar one when probing a pixel.
 * @name doubles as the --format argument and as the file name suffix.
 */
struct fmt_info {
	unsigned id;
	const char *name;
	unsigned step;
	unsigned nplanes;
	int is_rgb;
};

static const struct fmt_info formats[] = {
	{ DW200_FMT_YUV420SP, "nv12",    1, 2, 0 },
	{ DW200_FMT_YUV422SP, "nv16",    1, 2, 0 },
	{ DW200_FMT_YUV422I,  "yuyv",    2, 1, 0 },
	{ DW200_FMT_YUV444,   "yuv444p", 1, 3, 0 },
	{ DW200_FMT_RGB888,   "rgb888",  3, 1, 1 },
	{ DW200_FMT_RGB888P,  "rgb888p", 1, 3, 1 },
};

/*
 * Line length in bytes, the same rule the driver applies when it is handed a
 * stride of zero: the sample count is aligned first and then scaled, so the
 * stride stays a whole number of samples.
 */
static unsigned fmt_stride(const struct fmt_info *f, unsigned width)
{
	return ALIGN16(width) * f->step;
}

/* Byte count of each plane, mirroring the driver's own layout. */
static size_t fmt_plane_sizes(const struct fmt_info *f, unsigned stride,
			      unsigned height, size_t sizes[3])
{
	size_t pixels = (size_t)stride * height;

	sizes[0] = pixels;
	sizes[1] = 0;
	sizes[2] = 0;

	switch (f->id) {
	case DW200_FMT_YUV420SP:
		sizes[1] = pixels / 2;
		break;
	case DW200_FMT_YUV422SP:
		sizes[1] = pixels;
		break;
	case DW200_FMT_YUV444:
	case DW200_FMT_RGB888P:
		sizes[1] = pixels;
		sizes[2] = pixels;
		break;
	default:
		/* packed: one plane, the stride already carries the bytes */
		break;
	}

	return sizes[0] + sizes[1] + sizes[2];
}

static const struct fmt_info *fmt_by_name(const char *name)
{
	unsigned i;

	for (i = 0; i < ARRAY_LEN(formats); i++)
		if (!strcmp(formats[i].name, name))
			return &formats[i];

	return NULL;
}

/* ------------------------------------------------------------------ */
/* the test frame                                                      */
/* ------------------------------------------------------------------ */

/*
 * Luma is a diagonal ramp so any scaling error shows up as a kink, with four
 * flat blocks at known coordinates to check sampling positions against. Chroma
 * is a plain horizontal / vertical ramp.
 */
static void fill_input(uint8_t *p, unsigned stride)
{
	uint8_t *y = p;
	uint8_t *uv = p + (size_t)stride * IN_H;
	unsigned row, col;

	for (row = 0; row < IN_H; row++) {
		for (col = 0; col < IN_W; col++)
			y[row * stride + col] = (uint8_t)((col + row) / 8);
	}

	/* four 120x120 flat blocks, one per quadrant */
	static const struct { unsigned x, y, v; } block[] = {
		{  240,  240,  32 },
		{ 1560,  240,  96 },
		{  240,  840, 160 },
		{ 1560,  840, 224 },
	};
	unsigned i;

	for (i = 0; i < ARRAY_LEN(block); i++) {
		for (row = block[i].y - 60; row < block[i].y + 60; row++)
			for (col = block[i].x - 60; col < block[i].x + 60; col++)
				y[row * stride + col] = (uint8_t)block[i].v;
	}

	for (row = 0; row < IN_H / 2; row++) {
		for (col = 0; col < IN_W / 2; col++) {
			uv[row * stride + col * 2 + 0] = (uint8_t)(col * 255 / (IN_W / 2));
			uv[row * stride + col * 2 + 1] = (uint8_t)(row * 255 / (IN_H / 2));
		}
	}
}

/*
 * The DRM dumb buffer is mapped cached, so the test picture can still be
 * sitting in the CPU caches when the engine reads the frame out of DDR.
 * Streaming a larger buffer through the caches evicts it first.
 */
static void evict_caches(void)
{
	const size_t n = 8u << 20;
	volatile unsigned long *p = malloc(n);
	size_t i;

	if (!p)
		return;
	/*
	 * volatile is load-bearing: the block is never read back and is freed
	 * right after, so a plain memset() here is removed as a dead store and
	 * nothing gets evicted.
	 */
	for (i = 0; i < n / sizeof(*p); i++)
		p[i] = i;
	free((void *)p);
}

static void dump(const char *path, const void *p, size_t n)
{
	FILE *f = fopen(path, "wb");

	if (!f) {
		fprintf(stderr, "open %s: %s\n", path, strerror(errno));
		return;
	}
	fwrite(p, 1, n, f);
	fclose(f);
}

/* ------------------------------------------------------------------ */
/* checking                                                            */
/* ------------------------------------------------------------------ */

/*
 * Mean of a small window of plane 0. @step skips the other components of a
 * packed pixel, so this reads luma from a YUV layout and red from an RGB one.
 */
static unsigned window_mean(const uint8_t *p, unsigned stride, unsigned step,
			    unsigned cx, unsigned cy, unsigned half)
{
	unsigned sum = 0, n = 0, row, col;

	for (row = cy - half; row <= cy + half; row++)
		for (col = cx - half; col <= cx + half; col++, n++)
			sum += p[row * stride + col * step];

	return n ? sum / n : 0;
}

struct check {
	const char *name;
	unsigned cx, cy;
	unsigned expect;
};

/* Where each channel is probed, and what a YUV output should read there. */
static const struct check chn_checks[DW200_MAX_CHN][MAX_PROBES] = {
	{
		{ "block tl",  120, 120,  32 },
		{ "block tr",  780, 120,  96 },
		{ "block bl",  120, 420, 160 },
		{ "block br",  780, 420, 224 },
		/* ramp: input (960,540) is (960+540)/8 */
		{ "ramp mid",  480, 270, 187 },
	},
	{
		/* output centre maps back to input (960,540) */
		{ "ramp mid",  320, 160, 187 },
		/* output (80,40) maps back to input (720,338) */
		{ "ramp early", 80,  40, 132 },
		{ NULL, 0, 0, 0 },
	},
	{
		/* output centre maps back to input (500,360) */
		{ "ramp mid",  640, 360, 107 },
		/* the top left block sits at input (240,240), which is
		 * ((240-180)*2, (240-180)*2) in the output
		 */
		{ "block tl",  120, 120,  32 },
		{ NULL, 0, 0, 0 },
	},
};

/* What one run measured, so two layouts can be held against each other. */
struct probes {
	unsigned val[DW200_MAX_CHN][MAX_PROBES];
	unsigned count[DW200_MAX_CHN];
	int valid;
};

/* ------------------------------------------------------------------ */
/* one pass of the engine                                              */
/* ------------------------------------------------------------------ */

static const struct { unsigned w, h; struct dw200_crop crop; const char *what; }
chn_setup[DW200_MAX_CHN] = {
	{  960,  540, {    0,   0,    0,   0 }, "half size, whole frame" },
	{  640,  320, {  640, 270, 1279, 809 }, "centre 640x540 cropped down" },
	{ 1280,  720, {  180, 180,  819, 539 }, "640x360 detail scaled up" },
};

/* Point every channel at one format, for the cases that do not mix. */
static void fmt_all(const struct fmt_info **table, const struct fmt_info *f)
{
	unsigned i;

	for (i = 0; i < DW200_MAX_CHN; i++)
		table[i] = f;
}

/* "chn0=nv12 chn1=rgb888p chn2=nv12", skipping the channels that are off. */
static void print_case_name(const struct fmt_info **table,
			    unsigned chn_mask)
{
	unsigned i;

	printf("\n==");
	for (i = 0; i < DW200_MAX_CHN; i++)
		if (chn_mask & (1u << i))
			printf(" chn%u=%s", i, table[i]->name);
	printf(" ==\n");
}

/* "nv12,rgb888p" or "nv12" - a short list repeats its last entry. */
static int fmt_parse_list(const char *s, const struct fmt_info **table)
{
	const struct fmt_info *last = NULL;
	unsigned i = 0;

	for (;;) {
		const char *comma = strchr(s, ',');
		size_t len = comma ? (size_t)(comma - s) : strlen(s);
		char name[16];

		if (len == 0 || len >= sizeof(name)) {
			fprintf(stderr, "bad format name\n");
			return -1;
		}
		if (i == DW200_MAX_CHN) {
			fprintf(stderr, "at most %d formats, one per channel\n",
				DW200_MAX_CHN);
			return -1;
		}
		memcpy(name, s, len);
		name[len] = 0;

		last = fmt_by_name(name);
		if (!last) {
			fprintf(stderr, "no such format: %s\n", name);
			return -1;
		}
		table[i++] = last;
		if (!comma)
			break;
		s = comma + 1;
	}

	while (i < DW200_MAX_CHN)
		table[i++] = last;
	return 0;
}

/*
 * Run the enabled channels and report. @fmt holds one format per channel -
 * they need not agree, and a mixture is the interesting case, because that
 * is how a real caller drives the engine. @out_probes keeps what was
 * measured. @quiet is 0 for every line, 1 for failures only, and 2 for
 * nothing at all - a frame spent putting the engine back in order is not a
 * result and should not read like one.
 *
 * Returns the number of failures.
 */
static int run_case(int drm_fd, int dw200, const struct buffer *in,
		    unsigned in_stride, const struct fmt_info **fmt,
		    struct probes *out_probes, int quiet, unsigned chn_mask,
		    unsigned nframes, unsigned *out_good)
{
	struct buffer out[DW200_MAX_CHN];
	struct dw200_config cfg;
	struct dw200_frame frame;
	struct dw200_wait wait;
	unsigned stride[DW200_MAX_CHN];
	size_t sizes[DW200_MAX_CHN][3];
	size_t total[DW200_MAX_CHN];
	unsigned want_done = chn_mask;
	int failures = 0;
	unsigned i, k, n_run;

	for (i = 0; i < DW200_MAX_CHN; i++)
		memset(&out[i], 0, sizeof(out[i]));
	if (out_good)
		*out_good = 0;
	if (out_probes)
		memset(out_probes, 0, sizeof(*out_probes));

	/*
	 * Sizes for every channel, memory only for the ones being run: the
	 * sizes are arithmetic, the buffers are megabytes of DDR.
	 */
	for (i = 0; i < DW200_MAX_CHN; i++) {
		stride[i] = fmt_stride(fmt[i], chn_setup[i].w);
		total[i] = fmt_plane_sizes(fmt[i], stride[i], chn_setup[i].h,
					   sizes[i]);
		if (!(chn_mask & (1u << i)))
			continue;
		if (buffer_alloc(&out[i], drm_fd, stride[i],
				 (unsigned)(total[i] / stride[i]))) {
			failures++;
			goto out;
		}
		if (buffer_import(&out[i], dw200, 1)) {
			failures++;
			goto out;
		}
	}

	memset(&cfg, 0, sizeof(cfg));
	cfg.in_width = IN_W;
	cfg.in_height = IN_H;
	cfg.in_format = DW200_FMT_YUV420SP;
	cfg.in_stride = in_stride;
	for (i = 0; i < DW200_MAX_CHN; i++) {
		if (!(chn_mask & (1u << i)))
			continue;
		cfg.chn[i].enable = 1;
		cfg.chn[i].crop = chn_setup[i].crop;
		cfg.chn[i].width = chn_setup[i].w;
		cfg.chn[i].height = chn_setup[i].h;
		cfg.chn[i].format = fmt[i]->id;
		cfg.chn[i].stride = stride[i];
	}

	if (ioctl(dw200, DW200_IOC_CONFIG, &cfg) < 0) {
		printf("  config rejected: %s  FAIL\n", strerror(errno));
		failures++;
		goto out;
	}

	memset(&frame, 0, sizeof(frame));
	frame.in_y = in->phys;
	frame.in_cb = in->phys + (uint64_t)in_stride * IN_H;
	for (i = 0; i < DW200_MAX_CHN; i++) {
		frame.out_y[i] = out[i].phys;
		frame.out_cb[i] = out[i].phys + sizes[i][0];
		frame.out_cr[i] = out[i].phys + sizes[i][0] + sizes[i][1];
	}

	/*
	 * One frame is not an answer. A format that cannot be written at all
	 * and one that only loses its first frame after a reconfigure look
	 * exactly alike when the engine is asked once, so ask repeatedly and
	 * report the shape of the failure instead of its existence.
	 */
	{
		unsigned good = 0, first_bad = 0;
		unsigned bad_done = 0, bad_err = 0;

		for (n_run = 0; n_run < nframes; n_run++) {
			/* A known filler, so "never written here" is visible. */
			for (i = 0; i < DW200_MAX_CHN; i++)
				if (out[i].map)
					memset(out[i].map, 0xa5, out[i].size);
			evict_caches();

			if (ioctl(dw200, DW200_IOC_START_FRAME, &frame) < 0) {
				printf("  start rejected: %s  FAIL\n",
				       strerror(errno));
				failures++;
				goto out;
			}

			memset(&wait, 0, sizeof(wait));
			wait.timeout_ms = 1000;
			if (ioctl(dw200, DW200_IOC_WAIT_FRAME, &wait) < 0) {
				printf("  wait failed: %s  FAIL\n",
				       strerror(errno));
				failures++;
				goto out;
			}

			if (!wait.error_mask && wait.done_mask == want_done) {
				good++;
				continue;
			}
			if (n_run == 0)
				first_bad = 1;
			bad_done = wait.done_mask;
			bad_err = wait.error_mask;
		}

		if (out_good)
			*out_good = good;
		if (quiet > 1)
			goto out;

		printf("  %u/%u frames ok", good, nframes);
		if (good == nframes) {
			printf("\n");
		} else if (good && first_bad && good == nframes - 1) {
			/* The known defect: the frame after a reconfigure is
			 * lost and everything after it is fine. */
			printf("  (only the first frame was lost: done 0x%x, error 0x%x)\n",
			       bad_done, bad_err);
			failures++;
		} else {
			printf("  FAIL  (last bad frame: done 0x%x, error 0x%x%s)\n",
			       bad_done, bad_err,
			       bad_err & DW200_ERR_TIMEOUT ? ", timed out" : "");
			failures++;
		}

		/*
		 * Even with nothing reported, look at the buffers. A timed-out
		 * frame that still carries a picture means the engine did the
		 * work and only the completion went missing, which is a very
		 * different fault from one that wrote nothing at all.
		 */
		if (!good) {
			for (i = 0; i < DW200_MAX_CHN; i++) {
				const uint8_t *p8 = out[i].map;
				size_t n, written = 0;

				if (!(chn_mask & (1u << i)))
					continue;

				for (n = 0; n < total[i]; n++)
					if (p8[n] != 0xa5)
						written++;

				printf("  chn%u: %zu%% of the buffer was written anyway\n",
				       i, written * 100 / total[i]);
			}
			goto out;
		}
	}

	/*
	 * The engine said it finished, so anything still reading 0xa5 is a
	 * write port that was pointed somewhere else - which is exactly what
	 * a mis-sized plane looks like.
	 */
	for (i = 0; i < DW200_MAX_CHN; i++) {
		const uint8_t *p = out[i].map;
		size_t n, untouched = 0;

		if (!(chn_mask & (1u << i)))
			continue;

		for (n = 0; n < total[i]; n++)
			if (p[n] == 0xa5)
				untouched++;

		if (untouched * 4 > total[i] * 3) {
			printf("  chn%u: %zu%% of the buffer was never written  FAIL\n",
			       i, untouched * 100 / total[i]);
			failures++;
		}
	}

	for (i = 0; i < DW200_MAX_CHN; i++) {
		char path[128];

		if (!(chn_mask & (1u << i)))
			continue;

		for (k = 0; k < MAX_PROBES && chn_checks[i][k].name; k++) {
			const struct check *c = &chn_checks[i][k];
			unsigned got = window_mean(out[i].map, stride[i],
						   fmt[i]->step, c->cx, c->cy,
						   8);

			if (out_probes) {
				out_probes->val[i][k] = got;
				out_probes->count[i] = k + 1;
			}

			if (fmt[i]->is_rgb) {
				/*
				 * Red is not luma and the conversion is the
				 * engine's own, so there is no absolute value
				 * to hold this against - the two RGB layouts
				 * are compared with each other instead.
				 */
				if (!quiet)
					printf("  chn%u %-10s at (%u,%u): %u\n",
					       i, c->name, c->cx, c->cy, got);
				continue;
			}

			int diff = (int)got - (int)c->expect;

			if (diff < 0)
				diff = -diff;
			/*
			 * Bilinear resampling plus the full-range conversion
			 * shift the mean a little; anything past this is a
			 * real error.
			 */
			if (diff > 12) {
				printf("  chn%u %-10s at (%u,%u): got %u, expected %u  FAIL\n",
				       i, c->name, c->cx, c->cy, got, c->expect);
				failures++;
			} else if (!quiet) {
				printf("  chn%u %-10s at (%u,%u): got %u, expected %u  ok\n",
				       i, c->name, c->cx, c->cy, got, c->expect);
			}
		}

		snprintf(path, sizeof(path), "/tmp/dw200_chn%u_%ux%u_%s.bin", i,
			 chn_setup[i].w, chn_setup[i].h, fmt[i]->name);
		dump(path, out[i].map, total[i]);
	}

	if (out_probes)
		out_probes->valid = 1;

out:
	for (i = 0; i < DW200_MAX_CHN; i++)
		if (out[i].handle)
			buffer_free(&out[i]);

	return failures;
}

/*
 * The two RGB layouts carry the same picture, one interleaved and one in three
 * planes. Red read at the same place must agree, whatever the conversion does
 * - and if only one of them is wrong, this is what says which.
 */
static int compare_rgb(const struct probes *packed, const struct probes *planar)
{
	unsigned i, k;
	int failures = 0;

	if (!packed->valid || !planar->valid) {
		printf("  skipped: one of the two layouts did not produce a frame\n");
		return 0;
	}

	for (i = 0; i < DW200_MAX_CHN; i++) {
		for (k = 0; k < packed->count[i] && k < planar->count[i]; k++) {
			int a = (int)packed->val[i][k];
			int b = (int)planar->val[i][k];
			int diff = a > b ? a - b : b - a;

			if (diff > 12) {
				printf("  chn%u probe %u: rgb888 %d vs rgb888p %d  FAIL\n",
				       i, k, a, b);
				failures++;
			}
		}
	}

	if (!failures)
		printf("  the two layouts agree\n");

	return failures;
}

static void usage(const char *argv0)
{
	unsigned i;

	printf("Usage: %s [--format <name>] [--chn <list>] [--list] [--no-warmup]\n"
	       "\n"
	       "Runs the three scale channels against one output format, or\n"
	       "against every format in turn when none is named.\n"
	       "\n"
	       "  --format <name>  test just this one, on every channel\n"
	       "  --mix <list>     one format per channel, e.g. nv12,rgb888p -\n"
	       "                   a short list repeats its last entry\n"
	       "  --chn <list>     enable only these channels, e.g. 0 or 0,1 - a\n"
	       "                   format the engine cannot write at all reads\n"
	       "                   differently from one it cannot write\n"
	       "                   alongside another\n"
	       "  -n <count>       frames per format (default 5) - one frame\n"
	       "                   cannot tell a dead format from a lost first\n"
	       "                   frame\n"
	       "  --list           show the format names\n"
	       "  --no-warmup      skip the throwaway first frame\n",
	       argv0);

	printf("\nformats:");
	for (i = 0; i < ARRAY_LEN(formats); i++)
		printf(" %s", formats[i].name);
	printf("\n");
}

int main(int argc, char **argv)
{
	struct buffer in;
	unsigned in_stride = ALIGN16(IN_W);
	const struct fmt_info *only = NULL;
	const struct fmt_info *table[DW200_MAX_CHN];
	int mixed = 0;
	int drm_fd = -1, dw200 = -1;
	int warmup = 1;
	unsigned chn_mask = 0x7;
	unsigned nframes = 5;
	int failures = 0;
	unsigned i;
	int ret = 1;
	struct probes rgb_packed, rgb_planar;

	memset(&rgb_packed, 0, sizeof(rgb_packed));
	memset(&rgb_planar, 0, sizeof(rgb_planar));

	for (i = 1; i < (unsigned)argc; i++) {
		if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
			usage(argv[0]);
			return 0;
		}
		if (!strcmp(argv[i], "--list")) {
			unsigned k;

			for (k = 0; k < ARRAY_LEN(formats); k++)
				printf("%s\n", formats[k].name);
			return 0;
		}
		if (!strcmp(argv[i], "-n") && i + 1 < (unsigned)argc) {
			int v = atoi(argv[++i]);

			if (v < 1) {
				fprintf(stderr, "-n wants at least 1\n");
				return 1;
			}
			nframes = (unsigned)v;
			continue;
		}
		if (!strcmp(argv[i], "--no-warmup")) {
			warmup = 0;
			continue;
		}
		if (!strcmp(argv[i], "--chn") && i + 1 < (unsigned)argc) {
			const char *s = argv[++i];

			chn_mask = 0;
			for (;;) {
				char *end;
				long n = strtol(s, &end, 10);

				if (end == s || (*end && *end != ',') ||
				    n < 0 || n >= DW200_MAX_CHN) {
					fprintf(stderr,
						"channel must be 0..%d\n",
						DW200_MAX_CHN - 1);
					return 1;
				}
				chn_mask |= 1u << n;
				if (!*end)
					break;
				s = end + 1;
			}
			continue;
		}
		if (!strcmp(argv[i], "--mix") && i + 1 < (unsigned)argc) {
			if (fmt_parse_list(argv[++i], table))
				return 1;
			mixed = 1;
			continue;
		}
		if (!strcmp(argv[i], "--format") && i + 1 < (unsigned)argc) {
			only = fmt_by_name(argv[++i]);
			if (!only) {
				fprintf(stderr, "no such format: %s\n", argv[i]);
				return 1;
			}
			continue;
		}
		fprintf(stderr, "unexpected argument: %s\n", argv[i]);
		usage(argv[0]);
		return 1;
	}

	/* --mix runs one case of its own, so there is no sweep to narrow. */
	if (mixed && only) {
		fprintf(stderr, "--format and --mix cannot be used together\n");
		return 1;
	}

	memset(&in, 0, sizeof(in));

	drm_fd = drm_open();
	if (drm_fd < 0)
		goto done;

	dw200 = open("/dev/dw200", O_RDWR | O_CLOEXEC);
	if (dw200 < 0) {
		fprintf(stderr, "open /dev/dw200: %s\n", strerror(errno));
		goto done;
	}

	printf("allocating the input buffer\n");
	if (buffer_alloc(&in, drm_fd, in_stride, IN_H * 3 / 2))
		goto done;
	if (buffer_import(&in, dw200, 0))
		goto done;

	printf("building the %ux%u NV12 test frame\n", IN_W, IN_H);
	fill_input(in.map, in_stride);
	evict_caches();

	for (i = 0; i < DW200_MAX_CHN; i++)
		printf("  chn%u: %ux%u  %s\n", i, chn_setup[i].w,
		       chn_setup[i].h, chn_setup[i].what);

	/*
	 * The first frame after a hardware reset is lost, so it is spent here
	 * rather than inside a case - but it is still reported, because a
	 * warm-up that fails is the known defect and a warm-up that passes
	 * means it has been dealt with.
	 */
	if (warmup) {
		/* Its own table: the one above may have been given by --mix. */
		const struct fmt_info *warm[DW200_MAX_CHN];

		fmt_all(warm, fmt_by_name("nv12"));
		printf("\n== warm-up frame (nv12) ==\n");
		run_case(drm_fd, dw200, &in, in_stride, warm, NULL, 1,
			 chn_mask, 1, NULL);
	}

	if (mixed) {
		print_case_name(table, chn_mask);
		failures += run_case(drm_fd, dw200, &in, in_stride, table,
				     NULL, 0, chn_mask, nframes, NULL);
		goto verdict;
	}

	for (i = 0; i < ARRAY_LEN(formats); i++) {
		const struct fmt_info *f = &formats[i];
		struct probes p;
		unsigned good;

		if (only && f != only)
			continue;

		fmt_all(table, f);
		printf("\n== %s ==\n", f->name);
		failures += run_case(drm_fd, dw200, &in, in_stride, table, &p,
				     0, chn_mask, nframes, &good);

		/*
		 * Nothing landed. A format the engine cannot write at all and
		 * one it cannot write on two channels at once fail the same
		 * way here, so ask again for a single channel: whichever it
		 * is, the answer is worth more than the failure.
		 */
		if (!good && (chn_mask & (chn_mask - 1))) {
			unsigned one = chn_mask & -chn_mask;
			const struct fmt_info *clean[DW200_MAX_CHN];

			/*
			 * A timed-out frame leaves the engine unable to
			 * finish the next one, so the retry would fail for
			 * the wrong reason. One NV12 frame puts it back.
			 */
			fmt_all(clean, fmt_by_name("nv12"));
			run_case(drm_fd, dw200, &in, in_stride, clean, NULL, 2,
				 one, 1, NULL);

			printf("  retrying on one channel alone:\n");
			fmt_all(table, f);
			run_case(drm_fd, dw200, &in, in_stride, table, NULL, 1,
				 one, nframes, &good);
			printf(good ? "  the format works alone - two channels cannot carry it at once\n"
				    : "  the format does not work on its own either\n");
		}

		if (f->id == DW200_FMT_RGB888)
			rgb_packed = p;
		else if (f->id == DW200_FMT_RGB888P)
			rgb_planar = p;
	}

	if (!only) {
		printf("\n== rgb888 against rgb888p ==\n");
		failures += compare_rgb(&rgb_packed, &rgb_planar);
	}

	/*
	 * A caller rarely wants the same format out of every channel - the
	 * display takes NV12 while the detector takes RGB. Whether one
	 * channel's format costs another one its frame cannot be seen at all
	 * when the three always agree, so pair each format with NV12 here.
	 */
	if (!only && chn_mask == 0x7) {
		printf("\n== mixed formats ==\n");
		for (i = 1; i < ARRAY_LEN(formats); i++) {
			fmt_all(table, fmt_by_name("nv12"));
			table[1] = &formats[i];
			print_case_name(table, chn_mask);
				failures += run_case(drm_fd, dw200, &in, in_stride,
					     table, NULL, 1, chn_mask,
					     nframes, NULL);
		}
	}

verdict:

	printf(failures ? "\n%d check(s) failed\n" : "\nall checks passed\n",
	       failures);
	ret = failures ? 1 : 0;

done:
	if (in.handle)
		buffer_free(&in);
	if (dw200 >= 0)
		close(dw200);
	if (drm_fd >= 0)
		close(drm_fd);

	return ret;
}
