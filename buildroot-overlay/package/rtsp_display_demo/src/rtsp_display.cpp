/*
 * One RTSP stream, decoded and shown as large as the screen allows.
 *
 * Same engine as rtsp_display_multi, with the grid fixed at one cell. Worth
 * keeping separate because it is the baseline: if this does not play, there is
 * no point looking at why four of them do not.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "player.h"

namespace
{

void on_signal(int)
{
	player_stop();
}

void usage(const char *argv0)
{
	printf("usage: %s [options] rtsp://url\n"
	       "\n"
	       "  --drm <n>      which card, /dev/dri/card<n> (default 0)\n"
	       "  --plane <id>   which display layer to use, e.g. 49. Default\n"
	       "                 is the first free video layer, so a single\n"
	       "                 stream never lands on the later ones unless\n"
	       "                 it is told to\n"
	       "  --fill <0..1>  how much of the picture may be cropped to\n"
	       "                 fill the screen (default 0.35; 0 keeps all\n"
	       "                 of it and leaves black bars)\n"
	       "  -t <seconds>   stop after this long (default: never)\n"
	       "  -v             a line of progress every second\n"
	       "  -h, --help     this\n",
	       argv0);
}

} /* namespace */

int main(int argc, char **argv)
{
	PlayerCfg cfg;

	cfg.fullscreen = true;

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
		if (strcmp(a, "--drm") == 0 && i + 1 < argc) {
			cfg.drm_index = (unsigned)atoi(argv[++i]);
			continue;
		}
		if (strcmp(a, "--plane") == 0 && i + 1 < argc) {
			long id = atol(argv[++i]);

			if (id <= 0 || id > 0xffffffL) {
				fprintf(stderr,
					"--plane wants a DRM plane id, e.g. 49, "
					"not \"%s\"\n",
					argv[i]);
				return 1;
			}
			cfg.plane_ids.assign(1, (uint32_t)id);
			continue;
		}
		if (strcmp(a, "-t") == 0 && i + 1 < argc) {
			cfg.seconds = atoi(argv[++i]);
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
		if (a[0] == '-') {
			fprintf(stderr, "unknown option %s\n", a);
			usage(argv[0]);
			return 1;
		}
		cfg.urls.push_back(a);
	}

	if (cfg.urls.size() != 1) {
		usage(argv[0]);
		return 1;
	}

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGPIPE, SIG_IGN);

	return player_run(cfg);
}
