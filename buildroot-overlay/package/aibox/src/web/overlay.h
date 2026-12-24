/*
 * What the box found, on its way to a browser.
 *
 * The picture a browser gets is the camera's own bitstream, untouched, so the
 * detections cannot be drawn into it - the VPU is half duplex and four
 * channels of decoding leave nothing for an encoder. They are sent alongside
 * instead, as numbers, and the browser draws them on a canvas over the video.
 *
 * Coordinates are fractions of the picture, 0 to 1, not pixels of anything.
 * The AI leg's frame, the decoded frame and the browser's <video> element are
 * three different sizes that all change independently; a fraction is the only
 * thing that means the same in all three.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AIBOX_WEB_OVERLAY_H
#define AIBOX_WEB_OVERLAY_H

#include <cstdint>
#include <string>
#include <vector>

struct OverlayBox {
	/* Top left corner and size, as fractions of the picture. */
	float x = 0, y = 0, w = 0, h = 0;
	float score = 0;
	int cls = -1; /* -1 when the model has no classes */
	/* Up to five points, @nkps of them filled, fractions as above. */
	float kps[10] = {};
	unsigned nkps = 0;
	/* UTF-8, what the box reads as - the plate number for a plate. Null
	 * or empty when there is nothing to say. Borrowed: it only has to
	 * outlive the overlay_json() call. */
	const char *text = nullptr;
};

/**
 * One line of JSON for one channel's latest detections.
 *
 * @seq is the inference counter the engine keeps, passed through so a
 * receiver can tell a repeat from a new result without comparing lists.
 *
 * @pts says which picture the boxes describe - the access unit's own
 * timestamp, in microseconds, the same number the bitstream was sent with.
 * Without it a receiver can only draw a result the moment it arrives, which
 * is never the moment the picture it belongs to is on screen: inference runs
 * behind the stream and skips frames, while the video arrives late through a
 * jitter buffer the detections do not pass through.
 */
std::string overlay_json(unsigned ch, uint64_t seq, int64_t pts,
			 const std::vector<OverlayBox> &boxes);

/**
 * One line of JSON tying a timestamp to the RTP clock of one viewer.
 *
 * The boxes carry a @pts; what a browser can read off a video frame is an
 * RTP timestamp. The two differ by a per-session offset - every viewer
 * restarts the clock at zero, and restarts it again when the camera
 * reconnects - which is not something the page can be told once. So the
 * viewer that knows both numbers for an access unit it has just sent says so
 * now and then, and the page works the offset out from the pair.
 */
std::string overlay_sync_json(int64_t pts, uint32_t rtp);

#endif /* AIBOX_WEB_OVERLAY_H */
