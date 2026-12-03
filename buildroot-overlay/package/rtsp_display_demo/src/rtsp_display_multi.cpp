/*
 * Several RTSP streams on one screen, split into a grid.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "player.h"

namespace
{

void on_signal(int)
{
	player_stop();
}

void usage(const char *argv0)
{
	printf("usage: %s [options] rtsp://url [rtsp://url ...]\n"
	       "\n"
	       "Decodes up to six RTSP streams at once and lays them out on\n"
	       "the screen, one display layer each. The same URL may be given\n"
	       "several times, which is the easy way to try a four way split\n"
	       "against a single server.\n"
	       "\n"
	       "  --drm <n>          which card, /dev/dri/card<n> (default 0)\n"
	       "  --layout <RxC>     force the grid, e.g. 2x2 (default: the\n"
	       "                     grid that leaves the least black, worked\n"
	       "                     out from the stream count and the screen)\n"
	       "  --fill <0..1>      how much of a picture may be cropped to\n"
	       "                     fill its cell (default 0.35). 0 keeps all\n"
	       "                     of it and leaves black bars, 1 always\n"
	       "                     fills the cell\n"
	       "  --plane <ids>      which display layer each stream gets, in\n"
	       "                     order, e.g. 49 or 31,46,49. Default is the\n"
	       "                     next free one, which is the order the ids\n"
	       "                     are printed in at startup\n"
	       "  --no-csc           use only the three video layers; refuse\n"
	       "                     any stream past the third\n"
	       "  --csc-format <f>   rgb (default), bgr or abgr - what\n"
	       "                     the 2D engine converts to for the RGB\n"
	       "                     layers\n"
	       "  -t <seconds>       stop after this long (default: never)\n"
	       "  -v                 a line of progress every second, and one\n"
	       "                     colour check per converted channel\n"
	       "  -h, --help         this\n",
	       argv0);
}

bool parse_layout(const char *s, unsigned *rows, unsigned *cols)
{
	char *end;
	long r = strtol(s, &end, 10);

	if (end == s || (*end != 'x' && *end != 'X'))
		return false;

	const char *second = end + 1;
	long c = strtol(second, &end, 10);

	if (end == second || *end != '\0')
		return false;
	if (r < 1 || c < 1 || r > 6 || c > 6)
		return false;

	*rows = (unsigned)r;
	*cols = (unsigned)c;
	return true;
}

/* "49" or "31,46,49" - one DRM plane id per channel, 0 for "any". */
bool parse_planes(const char *s, std::vector<uint32_t> *out)
{
	out->clear();

	for (;;) {
		char *end;
		long v = strtol(s, &end, 10);

		if (end == s || v < 0 || v > 0xffffffL)
			return false;

		out->push_back((uint32_t)v);

		if (*end == '\0')
			return true;
		if (*end != ',')
			return false;
		s = end + 1;
	}
}

} /* namespace */

int main(int argc, char **argv)
{
	PlayerCfg cfg;

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
			usage(argv[0]);
			return 0;
		}
		if (strcmp(a, "-v") == 0) {
			cfg.verbose = true;
			continue;
		}
		if (strcmp(a, "--no-csc") == 0) {
			cfg.allow_csc = false;
			continue;
		}
		if (strcmp(a, "--drm") == 0 && i + 1 < argc) {
			cfg.drm_index = (unsigned)atoi(argv[++i]);
			continue;
		}
		if (strcmp(a, "-t") == 0 && i + 1 < argc) {
			cfg.seconds = atoi(argv[++i]);
			continue;
		}
		if (strcmp(a, "--layout") == 0 && i + 1 < argc) {
			if (!parse_layout(argv[++i], &cfg.rows, &cfg.cols)) {
				fprintf(stderr,
					"--layout wants something like 2x2, "
					"not \"%s\"\n",
					argv[i]);
				return 1;
			}
			continue;
		}
		if (strcmp(a, "--plane") == 0 && i + 1 < argc) {
			if (!parse_planes(argv[++i], &cfg.plane_ids)) {
				fprintf(stderr,
					"--plane wants DRM plane ids, e.g. 49 or "
					"31,46,49, not \"%s\"\n",
					argv[i]);
				return 1;
			}
			continue;
		}
		if (strcmp(a, "--fill") == 0 && i + 1 < argc) {
			char *end;

			cfg.fill = strtod(argv[++i], &end);
			if (end == argv[i] || *end != '\0' || cfg.fill < 0.0 ||
			    cfg.fill > 1.0) {
				fprintf(stderr,
					"--fill takes a number from 0 to 1, "
					"not \"%s\"\n",
					argv[i]);
				return 1;
			}
			continue;
		}
		if (strcmp(a, "--csc-format") == 0 && i + 1 < argc) {
			cfg.csc = csc_format_by_name(argv[++i]);
			if (cfg.csc == nullptr) {
				fprintf(stderr,
					"--csc-format takes rgb, bgr or abgr, "
					"not \"%s\"\n",
					argv[i]);
				return 1;
			}
			continue;
		}
		if (a[0] == '-') {
			fprintf(stderr, "unknown option %s\n", a);
			usage(argv[0]);
			return 1;
		}
		cfg.urls.push_back(a);
	}

	if (cfg.urls.empty()) {
		usage(argv[0]);
		return 1;
	}

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGPIPE, SIG_IGN);

	return player_run(cfg);
}
