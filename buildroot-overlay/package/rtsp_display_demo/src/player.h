/*
 * Several RTSP streams, decoded and put on screen side by side.
 *
 * The display controller has seven layers, each with its own position: three
 * that take NV12 straight from the decoder and four that take RGB. So a split
 * screen is not a picture that someone composes - it is N layers, placed, and
 * flipped together. The step that is skipped, compositing, is the expensive
 * one, and it is the reason the CPU never touches a pixel here.
 *
 * Channels four to six go through the 2D engine on the way, because what is
 * left by then are RGB layers and the decoder only makes NV12. That is still
 * hardware: decoder memory in, display memory out.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PLAYER_H
#define PLAYER_H

#include <cstdint>
#include <string>
#include <vector>

/*
 * A colour format is only ever right as a pair.
 *
 * V4L2 names a format from the first byte in memory onwards; DRM names it from
 * the top of a 32 bit word down. The same memory is "ARGB" to one and "BGRA" to
 * the other, both accept the name, and neither complains - the picture just
 * comes out with red and blue exchanged. So the V4L2 name, the DRM name and
 * where each colour really sits in memory are kept on one line and chosen
 * together.
 */
struct CscFormat {
	const char *name; /* what --csc-format takes */
	uint32_t v4l2; /* what the 2D engine is asked to write */
	uint32_t drm; /* what the display layer is told it is */
	unsigned bpp; /* bytes per pixel */
	int r, g, b; /* byte of a pixel the display reads each colour from */
	int a; /* same for alpha, -1 when the format has none */
	const char *wrote; /* memory order, for the log line */
};

const CscFormat *csc_format_by_name(const char *name);

struct PlayerCfg {
	std::vector<std::string> urls;
	unsigned drm_index = 0;
	/*
	 * Which DRM plane each channel is to use, in channel order; 0 or a
	 * missing entry means "the next free one that takes the format". Naming
	 * a layer is the only way to put a single stream on a layer other than
	 * the first, which is what it takes to tell a fault in one layer apart
	 * from a fault that needs several streams running.
	 */
	std::vector<uint32_t> plane_ids;
	unsigned rows = 0; /* 0 x 0 means work the grid out from the */
	unsigned cols = 0; /* number of streams and the screen shape */
	/*
	 * How much of a picture may be cropped away so that it fills its share
	 * of the screen. A cell is hardly ever the shape of a video, so it is
	 * either part black or part cropped, and this is where the line is
	 * drawn: 0 keeps every pixel and leaves the black, 1 always fills the
	 * cell. The default lets the usual 16:9 into an upright cell without
	 * giving up more than about a third of it.
	 */
	double fill = 0.35;
	bool allow_csc = true;
	const CscFormat *csc = nullptr; /* null means "rgb" */
	int seconds = 0; /* 0 runs until interrupted */
	bool verbose = false;
	bool fullscreen = false; /* one stream, filling the screen */
};

/** Returns 0 when it played, 1 when it could not start. */
int player_run(const PlayerCfg &cfg);

/** Ask the player to wind up; safe from a signal handler. */
void player_stop(void);

#endif /* PLAYER_H */
