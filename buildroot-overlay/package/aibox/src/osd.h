/*
 * One full-screen ARGB8888 layer, drawn on by the CPU, for the boxes the
 * models find.
 *
 * Why one layer and not one per stream: the chip has seven display layers,
 * three taking NV12 and four taking packed RGB. Four streams use all three
 * video layers and one RGB layer for the fourth stream, which leaves three
 * RGB layers - one short of a layer per stream. There are also no zpos and
 * no alpha properties on any of them, so the stacking order is whatever the
 * driver fixed it at and cannot be arranged. One canvas the size of the
 * screen sidesteps all of it: every stream's boxes are converted into screen
 * coordinates and drawn onto the same surface.
 *
 * Why there is no commit per frame: a DRM layer keeps scanning out the buffer
 * it was last given. Once the canvas has been committed once, the screen
 * follows whatever the CPU writes into it, so drawing is a plain memory write
 * and costs the display nothing.
 *
 * Why erasing is per-span and not a memset: the canvas is 480x800x4 = 1.5 MB
 * and this memory reads at about 95 MB/s, so clearing all of it would cost
 * ~16 ms of a 33 ms frame. Only the pixels last painted are cleared, which
 * for a handful of outlines is a few thousand bytes.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef OSD_H
#define OSD_H

#include <stdint.h>
#include <string>
#include <vector>

struct display;
struct display_plane;
struct display_buffer;
class OsdFont;

/* 0xAARRGGBB. The layer takes DRM_FORMAT_ARGB8888, which is B,G,R,A in
 * memory, so a little-endian store of this constant lands correctly. */
const uint32_t kOsdGreen = 0xff00ff00;
const uint32_t kOsdClear = 0x00000000;
const uint32_t kOsdWhite = 0xffffffff;
const uint32_t kOsdBlack = 0xff000000;

/* Modules of light a QR code needs on each side to be found. */
const unsigned kQrQuiet = 4;

/*
 * One colour per facial landmark, not per face, so the same five colours mark
 * the same five features however many people are in shot: left eye, right
 * eye, nose, left mouth corner, right mouth corner.
 *
 * These are color_list_for_osd_det[] from the vendor face_detect demo, which
 * holds them as cv::Scalar in B,G,R,A order - the byte order of an ARGB8888
 * framebuffer - written here the way this file states colours.
 */
const uint32_t kOsdFaceKps[5] = {
	0xff0000ff, /* blue    */
	0xffff00ff, /* magenta */
	0xff00ffff, /* cyan    */
	0xffff0000, /* red     */
	0xff00ff00, /* green   */
};

class Osd {
    public:
	~Osd();

	/*
	 * Take an RGB layer and give it a transparent full-screen buffer.
	 * @want_plane_id 0 takes the first free one. Fails if no RGB layer is
	 * left, which is what happens when every stream needed one.
	 */
	bool open(struct display *disp, unsigned screen_w, unsigned screen_h,
		  uint32_t want_plane_id);
	void close();

	bool ready() const
	{
		return map_ != nullptr;
	}
	uint32_t plane_id() const;

	/*
	 * Add this layer to the atomic request being built, once and once
	 * only; the caller commits. Done this way rather than with a commit
	 * of its own at startup because display_commit_buffer() leaves its
	 * request hanging on the display for the next caller to find, and
	 * because riding along with the first picture is what puts the layer
	 * on screen in the same refresh as the video under it.
	 */
	void attach_once();

	/*
	 * Erase what the last round drew. Call once per round, before the
	 * rect() calls for that round.
	 */
	void begin();

	/*
	 * A hollow rectangle @thick pixels wide, clipped to the screen. The
	 * coordinates are the screen's.
	 */
	void rect(int x, int y, int w, int h, uint32_t argb, unsigned thick);

	/*
	 * A solid block, clipped to the screen and erased with the rest.
	 * What landmark dots are drawn with.
	 */
	void fill(int x, int y, int w, int h, uint32_t argb);

	/*
	 * An anti-aliased alpha mask, one byte per pixel, row-major: text.
	 * Zero pixels leave the screen alone; the touched extents are
	 * recorded for erasing like any other drawing.
	 */
	void mask(int x, int y, const uint8_t *a8, unsigned w, unsigned h,
		  uint32_t argb);

	/*
	 * A QR code, @scale screen pixels per module, with the four modules of
	 * light on every side that a reader needs to find it. @x, @y is the
	 * top left of that light border, and the whole thing is
	 * (@n + 8) * @scale pixels square.
	 *
	 * Both colours are written opaque, light included: this is drawn over
	 * video, and a code that let the picture through would have no
	 * contrast to read.
	 */
	void qr_blit(int x, int y, const uint8_t *mods, unsigned n,
		     unsigned scale, uint32_t dark, uint32_t light);

	/*
	 * A block of lines, centred on the screen: what a box with no
	 * channels configured puts up, so that the address of the web page is
	 * on the monitor and not only on a serial console nobody has
	 * connected.
	 *
	 * A line too long for the screen is broken across several rather than
	 * clipped at both edges: how wide a line of Chinese comes out depends
	 * on the panel, and a 480-wide one takes a third of what a monitor
	 * does.
	 *
	 * @extra_h reserves that many pixels below the last line and counts
	 * towards the centring, for a caller that wants to put something of
	 * its own under the text without the text going off centre. The
	 * return value is the y of the top of that space, or -1 if nothing
	 * was drawn.
	 *
	 * Drawn through mask() like any other text, so begin() erases it and
	 * the first channel to arrive wipes it off by itself.
	 */
	int center_text(OsdFont &font, const std::vector<std::string> &lines,
			uint32_t argb, unsigned extra_h = 0);

    private:
	/* One run of pixels on one line - what erasing works in. */
	struct Span {
		uint16_t x, y, len;
	};

	void fill(int x, int y, int w, int h, uint32_t argb, bool record);

	struct display_plane *plane_ = nullptr;
	struct display_buffer *fb_ = nullptr;
	uint32_t *map_ = nullptr;
	unsigned w_ = 0, h_ = 0;
	unsigned stride_px_ = 0;
	bool attached_ = false;
	std::vector<Span> painted_;
};

#endif /* OSD_H */
