/*
 * What the box found, on its way to a browser.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cstdio>

#include "overlay.h"

namespace {

/* Four decimals of a fraction is a fifth of a pixel at 1920 wide, which is
 * finer than the detector is right to. Printed rather than streamed because
 * the default float formatting would spend ten characters saying the same. */
void put_num(std::string &out, float v)
{
	char buf[16];

	snprintf(buf, sizeof(buf), "%.4f", (double)v);
	out += buf;
}

/* Plate text is UTF-8 and comes from a fixed character set, so nothing in it
 * needs escaping today. It is escaped anyway, because the day a model starts
 * producing free text is not the day to find out the page stopped parsing. */
void put_text(std::string &out, const char *s)
{
	out += '"';
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;

		if (c == '"' || c == '\\') {
			out += '\\';
			out += (char)c;
		} else if (c < 0x20) {
			char buf[8];

			snprintf(buf, sizeof(buf), "\\u%04x", c);
			out += buf;
		} else {
			out += (char)c;
		}
	}
	out += '"';
}

} /* namespace */

std::string overlay_json(unsigned ch, uint64_t seq, int64_t pts,
			 const std::vector<OverlayBox> &boxes)
{
	std::string out;

	/* Roughly what a box costs, so the string is built in one allocation
	 * for any sane number of them. */
	out.reserve(80 + boxes.size() * 96);

	out += "{\"t\":\"ai\",\"ch\":";
	out += std::to_string(ch);
	out += ",\"seq\":";
	out += std::to_string(seq);
	out += ",\"pts\":";
	out += std::to_string(pts);
	out += ",\"boxes\":[";

	for (size_t i = 0; i < boxes.size(); i++) {
		const OverlayBox &b = boxes[i];

		if (i)
			out += ',';
		out += "{\"x\":";
		put_num(out, b.x);
		out += ",\"y\":";
		put_num(out, b.y);
		out += ",\"w\":";
		put_num(out, b.w);
		out += ",\"h\":";
		put_num(out, b.h);
		out += ",\"s\":";
		put_num(out, b.score);
		if (b.cls >= 0) {
			out += ",\"c\":";
			out += std::to_string(b.cls);
		}
		if (b.nkps) {
			out += ",\"k\":[";
			for (unsigned p = 0; p < 2 * b.nkps; p++) {
				if (p)
					out += ',';
				put_num(out, b.kps[p]);
			}
			out += ']';
		}
		if (b.text && b.text[0]) {
			out += ",\"txt\":";
			put_text(out, b.text);
		}
		out += '}';
	}

	out += "]}";
	return out;
}

std::string overlay_sync_json(int64_t pts, uint32_t rtp)
{
	std::string out;

	out.reserve(64);
	out += "{\"t\":\"sync\",\"pts\":";
	out += std::to_string(pts);
	out += ",\"rtp\":";
	out += std::to_string((unsigned long)rtp);
	out += "}";
	return out;
}
