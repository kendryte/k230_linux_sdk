/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "osd_font.h"

#include <algorithm>

#include <ft2build.h>
#include FT_FREETYPE_H

OsdFont::~OsdFont()
{
	FT_Face face = (FT_Face)face_;
	FT_Library ft = (FT_Library)ft_;

	if (face)
		FT_Done_Face(face);
	if (ft)
		FT_Done_FreeType(ft);
}

bool OsdFont::load(const char *path, unsigned px)
{
	FT_Library ft = nullptr;
	FT_Face face = nullptr;

	if (FT_Init_FreeType(&ft))
		return false;
	if (FT_New_Face(ft, path, 0, &face)) {
		FT_Done_FreeType(ft);
		return false;
	}
	FT_Set_Pixel_Sizes(face, 0, (FT_UInt)px);

	/* Replace whatever was loaded before. */
	OsdFont dead;

	dead.ft_ = ft_;
	dead.face_ = face_;
	ft_ = ft;
	face_ = face;
	return true;
}

void OsdFont::render(const char *utf8, std::vector<uint8_t> &mask,
		     unsigned *w, unsigned *h)
{
	*w = 0;
	*h = 0;
	mask.clear();

	FT_Face face = (FT_Face)face_;
	if (!face || !utf8)
		return;

	/* Walk UTF-8: every code point that is not a continuation byte
	 * starts a character; the plate alphabet never leaves the BMP. */
	const unsigned char *s = (const unsigned char *)utf8;
	int x = 0, y0 = 0, y1 = 0;

	struct Glyph {
		int x;
		int top;
		int rows;
		int w;
		std::vector<uint8_t> bits;
	};
	std::vector<Glyph> glyphs;

	while (*s) {
		unsigned cp = 0;
		int len = 0;

		if ((*s & 0x80) == 0) {
			cp = *s;
			len = 1;
		} else if ((*s & 0xe0) == 0xc0) {
			cp = *s & 0x1f;
			len = 2;
		} else if ((*s & 0xf0) == 0xe0) {
			cp = *s & 0x0f;
			len = 3;
		} else {
			s++;
			continue;
		}
		for (int i = 1; i < len && (s[i] & 0xc0) == 0x80; i++)
			cp = (cp << 6) | (s[i] & 0x3f);
		s += len;

		if (FT_Load_Char(face, cp, FT_LOAD_RENDER))
			continue;

		const FT_GlyphSlot g = face->glyph;

		Glyph gl;

		gl.x = x + g->bitmap_left;
		gl.top = -g->bitmap_top;
		gl.rows = (int)g->bitmap.rows;
		gl.w = (int)g->bitmap.width;
		gl.bits.assign(g->bitmap.buffer,
			       g->bitmap.buffer +
				       (size_t)g->bitmap.rows * g->bitmap.width);
		x += g->advance.x >> 6;

		y0 = std::min(y0, gl.top);
		y1 = std::max(y1, gl.top + gl.rows);
		glyphs.push_back(std::move(gl));
	}

	if (glyphs.empty())
		return;

	*w = (unsigned)x;
	*h = (unsigned)(y1 - y0);
	mask.assign((size_t)*w * *h, 0);

	for (const Glyph &gl : glyphs) {
		for (int r = 0; r < gl.rows; r++) {
			const int dy = gl.top + r - y0;
			const int dx0 = std::max(gl.x, 0);
			const int dx1 = std::min(gl.x + gl.w, (int)*w);

			for (int dx = dx0; dx < dx1; dx++)
				mask[(size_t)dy * *w + dx] =
					gl.bits[(size_t)r * gl.w +
						(dx - gl.x)];
		}
	}
}
