/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "osd.h"

#include <cstdio>
#include <cstring>

#include <drm_fourcc.h>

#include "display.h"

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
