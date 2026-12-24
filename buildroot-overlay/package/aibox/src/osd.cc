/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "osd.h"

#include <cstdio>
#include <cstring>

#include <drm_fourcc.h>

#include "display.h"
#include "osd_font.h"

Osd::~Osd()
{
	close();
}

bool Osd::open(struct display *disp, unsigned screen_w, unsigned screen_h,
	       uint32_t want_plane_id)
{
	plane_ = display_get_plane_by_id(disp, DRM_FORMAT_ARGB8888,
					 want_plane_id);
	if (plane_ == nullptr) {
		fprintf(stderr,
			"no RGB layer left for the boxes%s. There are four, "
			"and a stream that could not get a video layer takes "
			"one of them.\n",
			want_plane_id != 0 ? " (the one asked for)" : "");
		return false;
	}

	fb_ = display_allocate_buffer(plane_, screen_w, screen_h);
	if (fb_ == nullptr) {
		fprintf(stderr, "no memory for a %ux%u box layer\n", screen_w,
			screen_h);
		display_free_plane(plane_);
		plane_ = nullptr;
		return false;
	}

	map_ = (uint32_t *)fb_->map;
	w_ = screen_w;
	h_ = screen_h;
	stride_px_ = fb_->stride / 4;

	/*
	 * Fully transparent to start with, so that nothing of this layer is
	 * seen until a box is drawn. This is the one time the whole canvas is
	 * written; everything after it is per-span.
	 */
	memset(map_, 0, (size_t)fb_->stride * h_);

	return true;
}

void Osd::attach_once()
{
	if (map_ == nullptr || attached_)
		return;

	/*
	 * Given to the layer once. From here on the display keeps scanning
	 * this same buffer, so drawing is a plain memory write and needs no
	 * further commit.
	 */
	display_update_buffer(fb_, 0, 0);
	attached_ = true;
}

void Osd::close()
{
	if (fb_ != nullptr) {
		display_free_buffer(fb_);
		fb_ = nullptr;
	}
	if (plane_ != nullptr) {
		display_free_plane(plane_);
		plane_ = nullptr;
	}
	map_ = nullptr;
	attached_ = false;
	painted_.clear();
}

uint32_t Osd::plane_id() const
{
	return plane_ != nullptr ? plane_->plane_id : 0;
}

void Osd::begin()
{
	if (map_ == nullptr)
		return;

	for (size_t i = 0; i < painted_.size(); i++) {
		const Span &s = painted_[i];
		uint32_t *p = map_ + (size_t)s.y * stride_px_ + s.x;

		memset(p, 0, (size_t)s.len * 4);
	}
	painted_.clear();
}

/*
 * @record is false while erasing and true while drawing, so that the spans
 * remembered are exactly the ones that will need clearing next round.
 */
void Osd::fill(int x, int y, int w, int h, uint32_t argb)
{
	fill(x, y, w, h, argb, true);
}

void Osd::mask(int x, int y, const uint8_t *a8, unsigned w, unsigned h,
	       uint32_t argb)
{
	if (map_ == nullptr || w == 0 || h == 0)
		return;

	for (unsigned row = 0; row < h; row++) {
		const int sy = y + (int)row;

		if (sy < 0 || sy >= (int)h_)
			continue;

		uint32_t *p = map_ + (size_t)sy * stride_px_;
		Span s;
		int first = -1, last = -1;

		for (unsigned col = 0; col < w; col++) {
			const int sx = x + (int)col;
			const unsigned a = a8[row * w + col];

			if (sx < 0 || sx >= (int)w_ || a == 0)
				continue;
			/* The layer blends per-pixel alpha, so the mask goes
			 * into the alpha byte and the colour stays full. */
			p[sx] = (a << 24) | (argb & 0xffffffu);
			if (first < 0)
				first = sx;
			last = sx;
		}

		if (first < 0)
			continue;
		s.x = (uint16_t)first;
		s.y = (uint16_t)sy;
		s.len = (uint16_t)(last - first + 1);
		painted_.push_back(s);
	}
}

void Osd::qr_blit(int x, int y, const uint8_t *mods, unsigned n, unsigned scale,
		  uint32_t dark, uint32_t light)
{
	const int quiet = (int)kQrQuiet;
	const int side = (int)(n + 2 * kQrQuiet) * (int)scale;
	int row;

	if (map_ == nullptr || n == 0 || scale == 0)
		return;

	for (row = 0; row < side; row++) {
		const int sy = y + row;
		const int my = row / (int)scale - quiet;
		uint32_t *p;
		int first = -1, last = -1;
		int col;

		if (sy < 0 || sy >= (int)h_)
			continue;

		p = map_ + (size_t)sy * stride_px_;

		for (col = 0; col < side; col++) {
			const int sx = x + col;
			const int mx = col / (int)scale - quiet;
			const bool on = my >= 0 && my < (int)n && mx >= 0 &&
					mx < (int)n &&
					mods[(unsigned)my * n + (unsigned)mx];

			if (sx < 0 || sx >= (int)w_)
				continue;
			p[sx] = on ? dark : light;
			if (first < 0)
				first = sx;
			last = sx;
		}

		if (first >= 0) {
			Span s;

			s.x = (uint16_t)first;
			s.y = (uint16_t)sy;
			s.len = (uint16_t)(last - first + 1);
			painted_.push_back(s);
		}
	}
}

namespace {

/* Where the next UTF-8 character starts. */
size_t utf8_next(const std::string &s, size_t i)
{
	unsigned char c = (unsigned char)s[i];
	size_t n = 1;

	if (c >= 0xf0)
		n = 4;
	else if (c >= 0xe0)
		n = 3;
	else if (c >= 0xc0)
		n = 2;
	return i + n > s.size() ? s.size() : i + n;
}

/* How wide @s comes out, in screen pixels. */
unsigned text_width(OsdFont &font, const std::string &s)
{
	std::vector<uint8_t> a8;
	unsigned w = 0, h = 0;

	font.render(s.c_str(), a8, &w, &h);
	return w;
}

/*
 * Fill pieces one after another, each as full as it can be without passing
 * @max_w.
 *
 * The break is between characters and not between words: these lines are
 * Chinese, which has no spaces to break at, and the one line that is not is a
 * URL, which has nothing to break at either. A piece always takes at least one
 * character, so a glyph wider than @max_w comes out clipped instead of
 * looping forever.
 */
void fill_pieces(OsdFont &font, const std::string &in, unsigned max_w,
		 std::vector<std::string> *out)
{
	std::string line;
	size_t i = 0;

	while (i < in.size()) {
		size_t next = utf8_next(in, i);
		std::string wider = line + in.substr(i, next - i);

		if (text_width(font, wider) > max_w && !line.empty()) {
			/* This character starts the next piece, not this
			 * one: do not advance past it. */
			out->push_back(line);
			line.clear();
			continue;
		}
		line = wider;
		i = next;
	}
	if (!line.empty())
		out->push_back(line);
}

/* Break @in into pieces that each come out no wider than @max_w. */
void wrap_to(OsdFont &font, const std::string &in, unsigned max_w,
	     std::vector<std::string> *out)
{
	const unsigned full = text_width(font, in);
	std::vector<std::string> brim, even;

	if (max_w == 0 || full <= max_w) {
		out->push_back(in);
		return;
	}

	fill_pieces(font, in, max_w, &brim);

	/*
	 * Filling every piece to the brim leaves the remainder on the last
	 * one, so a sentence one character too long for the screen comes out
	 * as a full line and a line with one character on it. Asking for the
	 * same number of pieces at an even width instead puts the break near
	 * the middle. Rounding can want one piece more than that, and a line
	 * off the bottom is worse than an uneven break, so that result is
	 * thrown away.
	 */
	fill_pieces(font, in, (full + brim.size() - 1) / brim.size(), &even);

	const std::vector<std::string> &use =
		even.size() == brim.size() ? even : brim;

	out->insert(out->end(), use.begin(), use.end());
}

} /* namespace */

int Osd::center_text(OsdFont &font, const std::vector<std::string> &lines,
		     uint32_t argb, unsigned extra_h)
{
	struct Rendered {
		std::vector<uint8_t> a8;
		unsigned w = 0, h = 0;
	};
	/* Half a line of air down each side, so that a line which only just
	 * fits still reads as a line and not as something that ran out of
	 * screen. */
	const unsigned margin = w_ / 16;
	std::vector<std::string> fitted;
	std::vector<Rendered> r;
	unsigned tallest = 0;
	unsigned total = 0;
	unsigned gap;
	int y;

	if (map_ == nullptr || lines.empty())
		return -1;

	for (size_t i = 0; i < lines.size(); i++)
		wrap_to(font, lines[i], w_ - 2 * margin, &fitted);

	r.resize(fitted.size());

	/*
	 * Everything is rendered first, because centring the block vertically
	 * needs its height, and a line's height is only known once FreeType
	 * has drawn it - the mask is the ink, not the em box, so a line of
	 * digits is shorter than one with a comma in it.
	 */
	for (size_t i = 0; i < fitted.size(); i++) {
		font.render(fitted[i].c_str(), r[i].a8, &r[i].w, &r[i].h);
		if (r[i].h > tallest)
			tallest = r[i].h;
	}

	if (tallest == 0)
		return -1;

	/* Half a line between lines, measured off the tallest one so that the
	 * spacing does not change with what the lines happen to say. */
	gap = tallest / 2;
	for (size_t i = 0; i < r.size(); i++)
		total += r[i].h + (i + 1 < r.size() ? gap : 0);
	if (extra_h != 0)
		total += gap + extra_h;

	y = ((int)h_ - (int)total) / 2;

	for (size_t i = 0; i < r.size(); i++) {
		mask(((int)w_ - (int)r[i].w) / 2, y, r[i].a8.data(), r[i].w,
		     r[i].h, argb);
		y += (int)(r[i].h + gap);
	}

	/* The loop left a gap past the bottom line, which is where the caller's
	 * own space starts. */
	return y;
}

void Osd::fill(int x, int y, int w, int h, uint32_t argb, bool record)
{
	if (w <= 0 || h <= 0)
		return;

	/* Clip. A box can hang off any edge once it has been mapped out of
	 * the model's frame and into the screen's. */
	if (x < 0) {
		w += x;
		x = 0;
	}
	if (y < 0) {
		h += y;
		y = 0;
	}
	if (x + w > (int)w_)
		w = (int)w_ - x;
	if (y + h > (int)h_)
		h = (int)h_ - y;
	if (w <= 0 || h <= 0)
		return;

	for (int row = 0; row < h; row++) {
		uint32_t *p = map_ + (size_t)(y + row) * stride_px_ + x;

		for (int col = 0; col < w; col++)
			p[col] = argb;

		if (record) {
			Span s;

			s.x = (uint16_t)x;
			s.y = (uint16_t)(y + row);
			s.len = (uint16_t)w;
			painted_.push_back(s);
		}
	}
}

void Osd::rect(int x, int y, int w, int h, uint32_t argb, unsigned thick)
{
	const int t = (int)thick;

	if (map_ == nullptr || w <= 0 || h <= 0)
		return;

	/* Four bars. The top and bottom run the full width and the sides fill
	 * in between them, so no pixel is written twice - which matters only
	 * because every write is also a span to erase later. */
	fill(x, y, w, t, argb, true);
	fill(x, y + h - t, w, t, argb, true);
	fill(x, y + t, t, h - 2 * t, argb, true);
	fill(x + w - t, y + t, t, h - 2 * t, argb, true);
}
