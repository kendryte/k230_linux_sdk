/*
 * QR encoder. See qr.h for what it covers and why.
 *
 * The shape of the thing follows ISO/IEC 18004 section by section: encode the
 * text into codewords, add Reed-Solomon parity, interleave, lay the result
 * into the matrix around the patterns a reader looks for, then try all eight
 * masks and keep the one the standard's penalty rules like best.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "qr.h"

#include <string.h>

#define MAX_VERSION 10
#define MAX_CODEWORDS 346 /* version 10 */

/* ------------------------------------------------------------------ */
/* GF(256), primitive polynomial x^8 + x^4 + x^3 + x^2 + 1             */
/* ------------------------------------------------------------------ */

static uint8_t gf_exp[512];
static uint8_t gf_log[256];
static int gf_ready;

static void gf_init(void)
{
	int i, x = 1;

	if (gf_ready)
		return;

	for (i = 0; i < 255; i++) {
		gf_exp[i] = (uint8_t)x;
		gf_log[x] = (uint8_t)i;
		x <<= 1;
		if (x & 0x100)
			x ^= 0x11d;
	}
	for (i = 255; i < 512; i++)
		gf_exp[i] = gf_exp[i - 255];

	gf_ready = 1;
}

static uint8_t gf_mul(uint8_t a, uint8_t b)
{
	if (a == 0 || b == 0)
		return 0;
	return gf_exp[(unsigned)gf_log[a] + gf_log[b]];
}

/* ------------------------------------------------------------------ */
/* Per version, for error correction level L                           */
/* ------------------------------------------------------------------ */

struct ver {
	uint16_t total; /* codewords in the whole symbol */
	uint8_t ec; /* parity codewords per block */
	uint8_t blocks1; /* blocks in the first group */
	uint8_t data1; /* data codewords in each of them */
	uint8_t blocks2; /* second group, one codeword longer */
	uint8_t data2;
	uint8_t align[3]; /* alignment centres; 0 ends the list */
};

static const struct ver VERSIONS[MAX_VERSION] = {
	{ 26, 7, 1, 19, 0, 0, { 0, 0, 0 } },
	{ 44, 10, 1, 34, 0, 0, { 6, 18, 0 } },
	{ 70, 15, 1, 55, 0, 0, { 6, 22, 0 } },
	{ 100, 20, 1, 80, 0, 0, { 6, 26, 0 } },
	{ 134, 26, 1, 108, 0, 0, { 6, 30, 0 } },
	{ 172, 18, 2, 68, 0, 0, { 6, 34, 0 } },
	{ 196, 20, 2, 78, 0, 0, { 6, 22, 38 } },
	{ 242, 24, 2, 97, 0, 0, { 6, 24, 42 } },
	{ 292, 30, 2, 116, 0, 0, { 6, 26, 46 } },
	{ 346, 18, 2, 68, 2, 69, { 6, 28, 50 } },
};

/* The 15 bit format strings for level L, one per mask. Constants rather than
 * the BCH that produces them: there are eight of them and they never
 * change. */
static const uint16_t FORMAT_L[8] = { 0x77c4, 0x72f3, 0x7daa, 0x789d,
				      0x662f, 0x6318, 0x6c41, 0x6976 };

/* The 18 bit version strings, from version 7 - below that the symbol carries
 * no version block at all. */
static const uint32_t VERSION_BITS[MAX_VERSION - 6] = { 0x07c94, 0x085bc,
							0x09a99, 0x0a4d3 };

/* ------------------------------------------------------------------ */
/* The matrix under construction                                       */
/* ------------------------------------------------------------------ */

struct qr {
	int size;
	uint8_t mod[QR_MAX_SIZE * QR_MAX_SIZE]; /* 1 = dark */
	uint8_t fn[QR_MAX_SIZE * QR_MAX_SIZE]; /* 1 = pattern, not data */
};

static void put(struct qr *q, int x, int y, int dark, int is_fn)
{
	if (x < 0 || x >= q->size || y < 0 || y >= q->size)
		return;
	q->mod[y * q->size + x] = (uint8_t)(dark != 0);
	if (is_fn)
		q->fn[y * q->size + x] = 1;
}

static int get(const struct qr *q, int x, int y)
{
	if (x < 0 || x >= q->size || y < 0 || y >= q->size)
		return 0;
	return q->mod[y * q->size + x];
}

/* The 7x7 locator plus the light separator around it. @fx, @fy is its top
 * left corner; the ring at -1 and 7 falls off the edge for two of the three
 * and is clipped by put(). */
static void finder(struct qr *q, int fx, int fy)
{
	int x, y;

	for (y = -1; y <= 7; y++) {
		for (x = -1; x <= 7; x++) {
			const int ring = (x >= 0 && x <= 6 &&
					  (y == 0 || y == 6)) ||
					 (y >= 0 && y <= 6 &&
					  (x == 0 || x == 6));
			const int core = x >= 2 && x <= 4 && y >= 2 && y <= 4;

			put(q, fx + x, fy + y, ring || core, 1);
		}
	}
}

/* The 5x5 alignment mark: dark ring, light ring, dark centre. */
static void alignment(struct qr *q, int cx, int cy)
{
	int dx, dy;

	for (dy = -2; dy <= 2; dy++) {
		for (dx = -2; dx <= 2; dx++) {
			const int ax = dx < 0 ? -dx : dx;
			const int ay = dy < 0 ? -dy : dy;

			put(q, cx + dx, cy + dy, (ax > ay ? ax : ay) != 1, 1);
		}
	}
}

static void draw_patterns(struct qr *q, const struct ver *v)
{
	int i, j;

	finder(q, 0, 0);
	finder(q, q->size - 7, 0);
	finder(q, 0, q->size - 7);

	/* Timing: the dotted line that tells a reader how wide a module is. */
	for (i = 8; i < q->size - 8; i++) {
		put(q, 6, i, (i % 2) == 0, 1);
		put(q, i, 6, (i % 2) == 0, 1);
	}

	for (i = 0; i < 3 && v->align[i]; i++) {
		for (j = 0; j < 3 && v->align[j]; j++) {
			const int cx = v->align[j], cy = v->align[i];
			const int last = q->size - 7;

			/* The three corners already have a locator there. */
			if ((cx == 6 && cy == 6) || (cx == 6 && cy >= last) ||
			    (cy == 6 && cx >= last))
				continue;
			alignment(q, cx, cy);
		}
	}

	/* Reserve the format blocks. Real bits go in once the mask is
	 * chosen; marking them now keeps data out. */
	for (i = 0; i <= 8; i++) {
		if (i != 6)
			put(q, 8, i, 0, 1);
		if (i != 6)
			put(q, i, 8, 0, 1);
	}
	for (i = 0; i < 8; i++) {
		put(q, q->size - 1 - i, 8, 0, 1);
		put(q, 8, q->size - 1 - i, 0, 1);
	}
	put(q, 8, q->size - 8, 1, 1); /* always dark */
}

static void draw_version(struct qr *q, int version)
{
	uint32_t bits;
	int i;

	if (version < 7)
		return;

	bits = VERSION_BITS[version - 7];
	for (i = 0; i < 18; i++) {
		const int b = (bits >> i) & 1;
		const int a = q->size - 11 + i % 3;

		put(q, a, i / 3, b, 1);
		put(q, i / 3, a, b, 1);
	}
}

static void draw_format(struct qr *q, int mask)
{
	const uint16_t bits = FORMAT_L[mask];
	int i;

	for (i = 0; i <= 5; i++)
		put(q, 8, i, (bits >> i) & 1, 1);
	put(q, 8, 7, (bits >> 6) & 1, 1);
	put(q, 8, 8, (bits >> 7) & 1, 1);
	put(q, 7, 8, (bits >> 8) & 1, 1);
	for (i = 9; i < 15; i++)
		put(q, 14 - i, 8, (bits >> i) & 1, 1);

	for (i = 0; i < 8; i++)
		put(q, q->size - 1 - i, 8, (bits >> i) & 1, 1);
	for (i = 8; i < 15; i++)
		put(q, 8, q->size - 15 + i, (bits >> i) & 1, 1);
}

/*
 * Two modules wide, bottom to top then top to bottom, right to left, skipping
 * the vertical timing line at column 6 - the order the standard lays
 * codewords in.
 */
static void place_data(struct qr *q, const uint8_t *cw, int len)
{
	int right, vert, j;
	int i = 0;

	for (right = q->size - 1; right >= 1; right -= 2) {
		if (right == 6)
			right = 5;
		for (vert = 0; vert < q->size; vert++) {
			for (j = 0; j < 2; j++) {
				const int x = right - j;
				const int up = ((right + 1) & 2) == 0;
				const int y = up ? q->size - 1 - vert : vert;

				if (q->fn[y * q->size + x])
					continue;
				if (i < len * 8) {
					const int b = (cw[i >> 3] >>
						       (7 - (i & 7))) & 1;

					q->mod[y * q->size + x] = (uint8_t)b;
				}
				i++;
			}
		}
	}
}

static int mask_bit(int mask, int x, int y)
{
	switch (mask) {
	case 0:
		return (x + y) % 2 == 0;
	case 1:
		return y % 2 == 0;
	case 2:
		return x % 3 == 0;
	case 3:
		return (x + y) % 3 == 0;
	case 4:
		return (y / 2 + x / 3) % 2 == 0;
	case 5:
		return (x * y) % 2 + (x * y) % 3 == 0;
	case 6:
		return ((x * y) % 2 + (x * y) % 3) % 2 == 0;
	default:
		return ((x + y) % 2 + (x * y) % 3) % 2 == 0;
	}
}

static void apply_mask(struct qr *q, int mask)
{
	int x, y;

	for (y = 0; y < q->size; y++) {
		for (x = 0; x < q->size; x++) {
			if (q->fn[y * q->size + x])
				continue;
			q->mod[y * q->size + x] ^=
				(uint8_t)mask_bit(mask, x, y);
		}
	}
}

/* One line of rule 1 and rule 3, run over rows and then over columns. */
static int line_penalty(const int *line, int n)
{
	/* 1:1:3:1:1 with four light modules on one side - what a reader
	 * takes for a locator. Checked in both directions. */
	static const int FINDER[11] = { 1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0 };
	int pad[QR_MAX_SIZE + 8];
	int score = 0;
	int run = 1;
	int i, k;

	for (i = 1; i < n; i++) {
		if (line[i] == line[i - 1]) {
			run++;
			continue;
		}
		if (run >= 5)
			score += 3 + (run - 5);
		run = 1;
	}
	if (run >= 5)
		score += 3 + (run - 5);

	/* The quiet zone counts as the light part of the pattern, so a
	 * locator look-alike flush against the edge is one too: scan the line
	 * with four light modules glued to each end. */
	memset(pad, 0, sizeof(pad));
	memcpy(pad + 4, line, (size_t)n * sizeof(*line));

	for (i = 0; i + 11 <= n + 8; i++) {
		int fwd = 1, rev = 1;

		for (k = 0; k < 11; k++) {
			if (pad[i + k] != FINDER[k])
				fwd = 0;
			if (pad[i + k] != FINDER[10 - k])
				rev = 0;
		}
		if (fwd || rev)
			score += 40;
	}

	return score;
}

static int penalty(const struct qr *q)
{
	int line[QR_MAX_SIZE];
	int score = 0;
	int dark = 0;
	int x, y, k;

	for (y = 0; y < q->size; y++) {
		for (x = 0; x < q->size; x++)
			line[x] = get(q, x, y);
		score += line_penalty(line, q->size);
	}
	for (x = 0; x < q->size; x++) {
		for (y = 0; y < q->size; y++)
			line[y] = get(q, x, y);
		score += line_penalty(line, q->size);
	}

	/* Rule 2: every 2x2 of one colour. */
	for (y = 0; y + 1 < q->size; y++) {
		for (x = 0; x + 1 < q->size; x++) {
			const int a = get(q, x, y);

			if (a == get(q, x + 1, y) && a == get(q, x, y + 1) &&
			    a == get(q, x + 1, y + 1))
				score += 3;
		}
	}

	/* Rule 4: how far the dark proportion strays from half, in steps of
	 * five percent. k is the smallest integer for which the proportion
	 * still sits inside 50% +/- 5k. */
	for (y = 0; y < q->size; y++)
		for (x = 0; x < q->size; x++)
			dark += get(q, x, y);
	{
		const int total = q->size * q->size;
		int off = dark * 20 - total * 10;

		if (off < 0)
			off = -off;
		k = (off + total - 1) / total - 1;
		if (k > 0)
			score += k * 10;
	}

	return score;
}

/* ------------------------------------------------------------------ */
/* Reed-Solomon                                                        */
/* ------------------------------------------------------------------ */

static void rs_generator(uint8_t *gen, int degree)
{
	uint8_t root = 1;
	int i, j;

	memset(gen, 0, (size_t)degree);
	gen[degree - 1] = 1;

	for (i = 0; i < degree; i++) {
		for (j = 0; j < degree; j++) {
			gen[j] = gf_mul(gen[j], root);
			if (j + 1 < degree)
				gen[j] ^= gen[j + 1];
		}
		root = gf_mul(root, 2);
	}
}

static void rs_parity(const uint8_t *data, int len, const uint8_t *gen,
		      int degree, uint8_t *out)
{
	int i, j;

	memset(out, 0, (size_t)degree);
	for (i = 0; i < len; i++) {
		const uint8_t factor = data[i] ^ out[0];

		memmove(out, out + 1, (size_t)degree - 1);
		out[degree - 1] = 0;
		for (j = 0; j < degree; j++)
			out[j] ^= gf_mul(gen[j], factor);
	}
}

/* ------------------------------------------------------------------ */

unsigned qr_encode(const char *text, uint8_t *modules)
{
	uint8_t data[MAX_CODEWORDS];
	uint8_t inter[MAX_CODEWORDS];
	uint8_t gen[30];
	uint8_t parity[4][30]; /* level L never splits into more blocks */
	struct qr q;
	struct qr best;
	const struct ver *v = NULL;
	size_t len;
	int version = 0;
	int count_bits, data_cw = 0, blocks, i, b, bit, pos, best_score = 0;
	int mask;

	if (text == NULL || modules == NULL)
		return 0;

	len = strlen(text);
	if (len == 0)
		return 0;

	gf_init();

	/* Smallest version the text fits: four bits of mode, eight or sixteen
	 * of length, then the bytes themselves. */
	for (i = 0; i < MAX_VERSION; i++) {
		const int cw = VERSIONS[i].blocks1 * VERSIONS[i].data1 +
			       VERSIONS[i].blocks2 * VERSIONS[i].data2;
		const int hdr = (i + 1 < 10) ? 12 : 20;

		if ((int)len * 8 + hdr <= cw * 8) {
			version = i + 1;
			v = &VERSIONS[i];
			data_cw = cw;
			break;
		}
	}
	if (v == NULL)
		return 0;

	count_bits = version < 10 ? 8 : 16;

	/* Mode, length, bytes, then the terminator and padding that fill the
	 * block out - 0xec and 0x11 by name in the standard. */
	memset(data, 0, sizeof(data));
	bit = 0;
	for (i = 3; i >= 0; i--) {
		if ((4 >> i) & 1)
			data[bit >> 3] |= (uint8_t)(0x80 >> (bit & 7));
		bit++;
	}
	for (i = count_bits - 1; i >= 0; i--) {
		if (((int)len >> i) & 1)
			data[bit >> 3] |= (uint8_t)(0x80 >> (bit & 7));
		bit++;
	}
	for (i = 0; i < (int)len; i++) {
		int k;

		for (k = 7; k >= 0; k--) {
			if ((text[i] >> k) & 1)
				data[bit >> 3] |= (uint8_t)(0x80 >> (bit & 7));
			bit++;
		}
	}
	/* The terminator and the ride to the next byte boundary are zeroes,
	 * which the memset already put there. */
	pos = (bit + 7) / 8;
	for (i = pos; i < data_cw; i++)
		data[i] = (i - pos) % 2 == 0 ? 0xec : 0x11;

	/* Parity per block, then the interleave the standard asks for: one
	 * codeword from each block in turn, data first and parity after. */
	blocks = v->blocks1 + v->blocks2;
	rs_generator(gen, v->ec);
	memset(inter, 0, sizeof(inter));

	for (b = 0, pos = 0; b < blocks; b++) {
		const int n = b < v->blocks1 ? v->data1 : v->data2;

		rs_parity(data + pos, n, gen, v->ec, parity[b]);
		pos += n;
	}

	for (i = 0, pos = 0; i < (int)v->data2 || i < (int)v->data1; i++) {
		int off = 0;

		for (b = 0; b < blocks; b++) {
			const int n = b < v->blocks1 ? v->data1 : v->data2;

			if (i < n)
				inter[pos++] = data[off + i];
			off += n;
		}
	}
	for (i = 0; i < (int)v->ec; i++)
		for (b = 0; b < blocks; b++)
			inter[pos++] = parity[b][i];

	/* Lay it out, then keep whichever mask the penalty rules prefer. The
	 * matrix is rebuilt from scratch per mask rather than unmasked in
	 * place: eight passes over a 57 x 57 grid is nothing, and a wrong
	 * undo would be a bug that only some readers notice. */
	for (mask = 0; mask < 8; mask++) {
		int score;

		memset(&q, 0, sizeof(q));
		q.size = 17 + 4 * version;
		draw_patterns(&q, v);
		draw_version(&q, version);
		place_data(&q, inter, v->total);
		apply_mask(&q, mask);
		draw_format(&q, mask);

		score = penalty(&q);
		if (mask == 0 || score < best_score) {
			best_score = score;
			best = q;
		}
	}

	memcpy(modules, best.mod, (size_t)(best.size * best.size));
	return (unsigned)best.size;
}
