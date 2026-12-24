/*
 * A UTF-8 string into an anti-aliased alpha mask, via FreeType. Wraps the
 * library behind a void * so no FreeType header leaks past this file's
 * users; the OSD turns the mask into green pixels with Osd::mask().
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef OSD_FONT_H
#define OSD_FONT_H

#include <cstdint>
#include <string>
#include <vector>

class OsdFont {
    public:
	OsdFont() = default;
	~OsdFont();

	OsdFont(const OsdFont &) = delete;
	OsdFont &operator=(const OsdFont &) = delete;

	/* Loads @path at @px pixel size. False when the file is missing or
	 * not a font; a false return leaves the object safe to use, it just
	 * renders nothing. */
	bool load(const char *path, unsigned px);

	/* Whether load() found a font. Worth asking before building the text
	 * to draw, since without one none of it would appear. */
	bool ready() const
	{
		return face_ != nullptr;
	}

	/* Renders @utf8 into @mask (one byte per pixel, row-major, w * h).
	 * A failed load makes this a no-op that reports 0 x 0. */
	void render(const char *utf8, std::vector<uint8_t> &mask,
		    unsigned *w, unsigned *h);

    private:
	void *ft_ = nullptr;
	void *face_ = nullptr;
};

#endif /* OSD_FONT_H */
