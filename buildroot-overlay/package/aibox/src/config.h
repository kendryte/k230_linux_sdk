/*
 * What the box is set up to do, as a file and as a struct.
 *
 * The box used to be told everything on its command line, which meant every
 * change was a line retyped and nothing survived a restart. Now the browser
 * writes this file and the program reads it: the command line is left with
 * only the questions that have to be answered before the web page can exist
 * at all.
 *
 * The whole configuration is replaced at once - the page sends a complete
 * document and the player rebuilds from it - so there is no partial update to
 * validate against what is already running, and no way for two edits to
 * interleave. Everything here is therefore a plain value with no identity of
 * its own: a channel is known by where it sits in the list.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AIBOX_CONFIG_H
#define AIBOX_CONFIG_H

#include <string>
#include <vector>

#include "file_source.h" /* FileOpts */

/* One display layer each, and the box has seven with one kept for the boxes. */
const unsigned kMaxChannels = 6;

/* Where the file lives unless --config says otherwise. Next to the models and
 * the font, which is the directory this program already owns. */
const char *const kDefaultConfigPath = "/root/app/aibox/config.json";

struct ChanCfg {
	/* What the operator calls this camera. Shown on the page and nowhere
	 * else; empty just leaves the channel number. */
	std::string name;
	/* An rtsp:// URL or the path of an mp4, fragmented mp4 or transport
	 * stream file. */
	std::string url;
	/* False keeps the channel in the file but out of the pipeline: it
	 * takes no grid cell and nothing is opened for it. Turning a camera
	 * off for a while should not mean typing its URL again. */
	bool enabled = true;

	/*
	 * Which detector runs on this channel: face, plate, vehicle, object,
	 * person, or empty for no inference at all. Empty is what --no-ai used
	 * to be, except that it is now a per-channel answer.
	 */
	std::string task;
	std::string model; /* the kmodel @task runs */
	/* The plate recognition kmodel, read on every plate the detector
	 * finds. Only meaningful for the plate task; empty leaves plates as
	 * boxes with no number. */
	std::string reco;

	float thresh = 0.6f;
	float nms = 0.2f;
	/* For vehicle and object: which COCO classes to report. Empty lets
	 * the task decide - the road classes for vehicle, all of them for
	 * object. */
	std::vector<int> classes;
};

/* When the web address is written in the corner of the screen. */
enum OsdUrl {
	OsdUrlOff,
	OsdUrlIdle, /* only while no channel is running */
	OsdUrlAlways,
};

struct BoxCfg {
	/* 0 x 0 works the grid out from the channel count and the screen. */
	unsigned rows = 0;
	unsigned cols = 0;
	/* How much of a picture may be cropped away to fill its cell. */
	double fill = 0.35;
	/* Draw what the models find on the screen. The browser draws its own
	 * either way. */
	bool boxes = true;

	/*
	 * Keep the address of this page in the corner of the screen. On by
	 * default: the monitor is the only thing in the room that knows where
	 * the box is, and somebody standing in front of it with a phone should
	 * not have to go and find a serial console to be told.
	 */
	OsdUrl osd_url = OsdUrlAlways;
	/* The same address as a QR code beside it. */
	bool osd_qr = true;

	/* The size every channel's AI leg is scaled to. The width must be a
	 * multiple of 16 or the frame comes out padded and no model can read
	 * it. */
	unsigned ai_w = 640;
	unsigned ai_h = 360;
	/* The font AIBox.text - a plate number - is drawn with, and what the
	 * idle screen writes its address in. */
	std::string ai_font = "/root/app/aibox/plate_font.ttf";
	/* List every detection under each -v block. Not on the page; it is a
	 * debugging knob that happens to live in the file rather than on a
	 * command line that no longer exists. */
	bool ai_debug = false;

	/* Decoder output slots beyond the minimum the stream needs. */
	unsigned dec_extra = 2;

	/* Only consulted for the sources that are files. */
	FileOpts file;

	/*
	 * What the web console listens on. Read at startup and not again: the
	 * page cannot move the port it is being served over without losing the
	 * browser that asked for it, so a change here waits for a restart.
	 */
	int web_port = 8080;

	std::vector<ChanCfg> channels;

	/** How many channels would actually be built. */
	unsigned live_channels() const;
};

/**
 * Read @path.
 *
 * A file that is not there is not an error: it leaves @out at its defaults,
 * which is zero channels, and that is exactly what a box out of the box is.
 * @err is only filled in when the file exists and could not be used.
 */
bool config_load(const char *path, BoxCfg *out, std::string *err);

/**
 * Parse a document the browser sent.
 *
 * Returns false with @errors filled in - one line per problem, in the
 * operator's language, ready to show on the page. Nothing is applied and
 * nothing is written when it returns false.
 */
bool config_parse(const char *json, int len, BoxCfg *out,
		  std::vector<std::string> *errors);

/** Everything config_parse() checks, for a config that came from a file. */
bool config_validate(const BoxCfg &cfg, std::vector<std::string> *errors);

std::string config_to_json(const BoxCfg &cfg);

/**
 * Write @cfg to @path.
 *
 * Through a temporary file and a rename, so that losing power part way
 * through leaves the old configuration rather than half of the new one.
 */
bool config_save(const char *path, const BoxCfg &cfg, std::string *err);

/** Whether @path's directory can be written to, tested by writing. */
bool config_writable(const char *path);

/**
 * Every kmodel on the board, so that the page can offer a list instead of a
 * text box. One level down from /root/app, which is where every AI demo in
 * the tree puts its models.
 */
std::vector<std::string> config_scan_models();

#endif /* AIBOX_CONFIG_H */
