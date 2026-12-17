/*
 * The edge AI box pipeline: several RTSP streams, each decoded once and fanned
 * out to as many consumers as want a copy, all in hardware.
 *
 * rtsp_display_demo put the decoder's scaler between the network and the
 * screen, and from the fourth stream on the 2D engine as well, because that
 * was what there was. The scale engine changes the shape of the problem: each
 * stream is decoded at its own resolution into DRM memory, and one VPSS group
 * per stream produces whatever the consumers ask for - the display copy,
 * cropped and scaled and colour-converted exactly into its share of the
 * screen, and a small planar RGB copy for AI.
 *
 * Every layer still shows its own picture, placed - a split screen is N
 * display layers, not a picture that anyone composes.
 *
 * Three of the seven layers take NV12 and the other four only take RGB, so
 * from the fourth stream on there is still a format to bridge. The scale
 * engine can write RGB in the same pass that scales, but only one of its
 * three channels per frame may - and on every stream here the AI leg has
 * already taken that one. So the display leg always asks for NV12, and a
 * stream that landed on an RGB layer gets a second hardware pass from the 2D
 * engine, the way rtsp_display_demo did it. Still no copy and still no CPU.
 *
 * The AI leg runs a model when one is named with --ai-model and otherwise
 * holds its frames for a while and gives them back. The stub is still here
 * because it is what a slow consumer looks like to the rest of the pipeline,
 * and because it is the only way to measure what the fan-out costs on its
 * own.
 *
 * Inference runs on one thread for the whole process, because the KPU is one
 * core that takes one model at a time - four channels do not get four times
 * the work done, they take turns. Each channel names its own model, so the
 * four need not be running the same one.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <vector>

#include <unistd.h>

#include <linux/videodev2.h>

#include "ai/ai_engine.h"
#include "osd.h"
#include "osd_font.h"
#include "ai/ai_task_face.h"
#include "ai/ai_task_object.h"
#include "ai/ai_task_plate.h"
#include "drmbuf.h"
#include "file_source.h"

extern "C" {
#include "csc2d.h"
#include "display.h"
#include "sysstat.h"
#include "v4l2node.h"
#include "vcodec.h"
#include "vpss.h"
}

namespace
{

volatile sig_atomic_t g_stop;

double now_seconds()
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

unsigned even(unsigned v)
{
	return v & ~1u;
}

/*
 * A video layer fetches a line in eight byte beats - its stride register is
 * the pitch divided by eight - so a picture whose width is not a multiple of
 * eight comes up a fraction of a beat short on every line and the error
 * accumulates down the frame. A 1920 wide screen cut into three gives 638,
 * which is where that shows. The width is widened to the next multiple of
 * eight where the cell has room for it, and dropped to the previous one where
 * it has not.
 */
unsigned align8_within(unsigned v, unsigned limit)
{
	const unsigned up = (v + 7) & ~7u;

	if (up <= limit)
		return up;
	return (v & ~7u) ? (v & ~7u) : even(v);
}

/* How long a channel is given to say what codec it carries before it is
 * written off. Long enough for a server that is slow to answer, short enough
 * that a wrong URL does not hold the screen black. */
const double kConnectTimeout = 15.0;

const unsigned kMaxChannels = 6;

/*
 * Display buffers per channel.
 *
 * Two is the minimum that works: one being scanned out, one being written.
 * It leaves no slack at all, though - a turn of the main loop that happens
 * to yield two frames has nowhere to put the second, and measurement says
 * that case is every frame this demo ever loses (four channels of 720p30
 * over 30s: 75 turns yielded two frames, 75 frames went missing, and no
 * turn ever yielded three).
 *
 * The buffers past the first two are where those second frames wait for the
 * flip after the one they missed - a 30fps stream on a 60Hz screen leaves
 * every other flip free, so there is one to go to. It costs those frames,
 * and only those frames, an extra vsync of latency each.
 *
 * Three covers one such turn and measured 3540 of 3541; two turns in a row
 * fill every buffer and the frame after is refused at the scale engine
 * instead. Four covers that as well and measured every frame, twice over,
 * for one more buffer the size of a cell.
 */
const unsigned kVoBuffers = 4;

/* Channel numbers within a stream's scale group. */
const unsigned CHN_DISPLAY = 0;
const unsigned CHN_AI = 1;

/*
 * What the 2D engine writes for a stream that landed on an RGB layer, as a
 * V4L2 fourcc for the engine and a DRM one for the layer.
 *
 * The names say the order of the bytes in memory, which is what the engine is
 * asked for; the DRM name of the same order reads the other way round, so
 * V4L2 RGB24 pairs with DRM_FORMAT_BGR888. 24 bit rather than 32: a quarter
 * less data to move across memory that has no cache, and no alpha channel to
 * get wrong.
 */
const uint32_t kCscV4l2 = V4L2_PIX_FMT_RGB24;
const uint32_t kCscDrm = DRM_FORMAT_BGR888;

/*
 * Three of a stream's AI buffers are always spoken for, so 5 leaves two frames
 * queued for inference - enough that nothing is thrown away at four 720p
 * streams.
 */
const unsigned kAiBuffers = 5;

/* How long the AI stub holds a frame, standing in for an inference. */
const unsigned kAiStubHoldMs = 50;

/* Line width of a detection box, in pixels. */
const unsigned kBoxThick = 2;

/* How often -v prints, unless it was given an interval of its own. */
const double kStatsSecDefault = 5.0;

struct Rect {
	unsigned x = 0, y = 0, w = 0, h = 0;
};

struct BoxCfg {
	std::vector<std::string> urls;
	unsigned rows = 0; /* 0 x 0 means work the grid out from the */
	unsigned cols = 0; /* number of streams and the screen shape */
	double fill = 0.35;
	bool ai = true;
	unsigned ai_w = 640, ai_h = 360;
	/* Empty leaves the AI leg a stub that holds each frame a while. A
	 * path here turns it into real inference on that channel. */
	std::vector<std::string> ai_models;
	/* Which AITask runs each model, aligned with ai_models the same way:
	 * channel i gets entry i, a short list repeats its last entry.
	 * "face" is the default when the list is empty. */
	std::vector<std::string> ai_tasks;
	/* The plate recognition stage, run on every plate task's detections.
	 * Empty leaves plates detection-only. */
	std::string ai_reco;
	/* What the object detector looks for, by COCO class index. Empty
	 * means the task picks: the road classes for "vehicle", all of them
	 * for "object". Validated while the arguments are read, so that the
	 * worker thread never has to report a bad class name. */
	std::vector<int> ai_classes;
	/* Font for what AIBox.text draws on the OSD; missing file just
	 * leaves the text undrawn. */
	std::string ai_font = "/root/app/edge_ai_box/plate_font.ttf";
	float ai_obj_thresh = 0.6f;
	float ai_nms_thresh = 0.2f;
	bool ai_debug = false; /* list every detection under the -v lines */
	bool boxes = true; /* draw what the models find */
	unsigned dec_extra = 2; /* decoder output slots beyond the minimum */
	FileOpts file; /* only consulted for the sources that are files */
	int seconds = 0; /* 0 runs until interrupted */
	bool verbose = false;
	double stats_sec = kStatsSecDefault; /* how often -v prints */
};

/*
 * Everything about where one channel's picture comes from and goes.
 *
 * @crop is the part of the decoded frame that is wanted, and @out is the size
 * it is scaled to; @pic is where that lands on screen. The scale engine does
 * the resampling, so the crop is free to be any even rectangle and the output
 * any even size - unlike the decoder's scaler it goes up as well as down.
 */
struct Layout {
	Rect crop; /* within the decoded frame */
	Rect out; /* scaled to this size */
	Rect pic; /* shown here on screen */
};

struct InSlot {
	struct drmbuf plane[2] = {};
	unsigned nplanes = 0;
};

struct OutSlot {
	struct drmbuf buf = {}; /* what the consumer of this leg reads */
	/*
	 * The display leg on an RGB layer only: the scale engine writes NV12
	 * into these two, and the 2D engine turns that into the RGB in @buf.
	 * @nplanes is 0 everywhere else, where the engine writes @buf itself.
	 */
	struct drmbuf plane[2] = {};
	unsigned nplanes = 0;
	struct display_buffer *fb = nullptr; /* display channel only */
	bool held = false; /* the display: waiting to go on screen */
	double held_until = 0; /* the AI stub: kept until this moment */
};

class Channel {
    public:
	enum State {
		Connecting, /* no codec announced yet */
		Probing, /* decoding once purely to learn the size */
		Running,
		Stopped,
	};

	unsigned idx = 0;
	std::string url;
	MediaSource src;

	Rect cell; /* the share of the screen this channel gets */
	Layout geo;
	unsigned stream_w = 0, stream_h = 0;

	struct display_plane *plane = nullptr;
	bool rgb_sink = false; /* the OSD layers, which take packed RGB */
	uint32_t plane_fourcc = 0;
	struct csc2d *csc = nullptr; /* the 2D engine, on an RGB layer only */

	kd_dec *dec = nullptr;
	kd_bufgroup *grp = nullptr;
	kd_dec_frameinfo info = {};

	kd_vpss_grp *vg = nullptr;
	std::vector<InSlot> in;
	std::vector<kd_frame> held; /* decoder frames still out */
	std::vector<bool> held_valid;
	std::vector<OutSlot> vo; /* the display channel */
	std::vector<kd_vpss_frame> vo_frames; /* what release_chn_frame wants */
	std::vector<OutSlot> ai; /* the AI stub */
	std::vector<kd_vpss_frame> ai_frames;

	State state = Connecting;
	double started = 0;

	/* The result generation last drawn on the box layer, so that the
	 * canvas is only rebuilt when a model has actually said something
	 * new. */
	uint64_t box_seq = 0;

	/* What the last look at the source said, so that a drop and a recovery
	 * are each reported once. */
	bool link_down = false;
	double link_down_at = 0;

	/* An access unit that has left the queue but that the decoder had no
	 * room for yet. Kept here so that it is offered again rather than
	 * lost - losing one out of the middle breaks every picture after it
	 * until the next keyframe. */
	AccessUnit stash;
	bool stashed = false;

	/*
	 * Frames scaled and waiting for a flip, oldest first.
	 *
	 * The screen takes one frame per channel per vsync, and a 30fps stream
	 * on a 60Hz screen only needs every other one - so when a turn of the
	 * main loop happens to yield two frames, the spare has a flip of its
	 * own to go to. Holding only the newest would throw it away instead;
	 * measured, that was every frame this demo ever lost.
	 *
	 * Queueing costs one display buffer per frame held, so it runs as deep
	 * as kVoBuffers leaves room for, and a frame no deeper than that waits
	 * one extra vsync.
	 */
	std::vector<int> pending; /* indices into vo[] */
	int onscreen = -1; /* being scanned out now */

	unsigned long decoded = 0;
	unsigned long scaled = 0;
	unsigned long shown = 0;
	unsigned long skipped = 0;
	unsigned long shown_mark = 0; /* for the per second rate */
	double put_total_ms = 0;
	double put_max_ms = 0;
	/* The 2D engine pass, on an RGB layer only. It is synchronous and sits
	 * in the main loop, so what it costs is what every other channel waits
	 * for too. */
	unsigned long csc_count = 0;
	double csc_total_ms = 0;
	double csc_max_ms = 0;

	std::string stop_reason;
};

/* --------------------------------------------------------------------- */

/*
 * Fit a decoded frame of @src_w x @src_h into @cell.
 *
 * The scale is uniform, so nothing is ever stretched. @fill says how much of
 * one side may be cropped away before it is better to live with black bars:
 * 0 keeps every pixel and letterboxes, 1 always fills the cell (and crops
 * whatever hangs over). Scaling up is allowed - the scale engine is not the
 * decoder's, it has no down-only limit.
 */
void layout_cell(unsigned src_w, unsigned src_h, const Rect &cell, double fill,
		 Layout *out)
{
	if (fill < 0.0)
		fill = 0.0;
	/* 0.95 rather than 1.0 only to keep the divide below off zero. The
	 * result is the same: both ask for more scale than @covers, and that
	 * is where it lands either way. */
	if (fill > 0.95)
		fill = 0.95;

	if (src_w == 0 || src_h == 0 || cell.w == 0 || cell.h == 0) {
		out->crop = Rect();
		out->out = cell;
		out->pic = cell;
		return;
	}

	const double sx = (double)cell.w / (double)src_w;
	const double sy = (double)cell.h / (double)src_h;
	const double fits = sx < sy ? sx : sy;
	const double covers = sx < sy ? sy : sx;

	double s = fits / (1.0 - fill);

	if (s > covers)
		s = covers;

	/*
	 * What the cell shows of the source at this scale: the whole of a
	 * dimension, or a centred window where the cell crops it. Comparing
	 * s against 1 here would be wrong - a letterboxed 16:9 stream on a
	 * portrait cell crops at scales well under one.
	 */
	const unsigned want_w = even((unsigned)((double)cell.w / s));
	const unsigned want_h = even((unsigned)((double)cell.h / s));
	const unsigned crop_w = want_w < src_w ? want_w : src_w;
	const unsigned crop_h = want_h < src_h ? want_h : src_h;

	out->crop.x = even((src_w - crop_w) / 2);
	out->crop.y = even((src_h - crop_h) / 2);
	out->crop.w = crop_w;
	out->crop.h = crop_h;

	out->out.w = even((unsigned)((double)crop_w * s + 0.5));
	out->out.h = even((unsigned)((double)crop_h * s + 0.5));
	if (out->out.w < 2)
		out->out.w = 2;
	if (out->out.h < 2)
		out->out.h = 2;

	out->out.w = align8_within(out->out.w, cell.w);

	/*
	 * Centred on an even boundary. Both the cell and the output are even,
	 * but half their difference need not be, and an odd origin puts an
	 * NV12 layer's chroma half a sample out from its luma.
	 */
	out->pic.x = cell.x + even((cell.w - out->out.w) / 2);
	out->pic.y = cell.y + even((cell.h - out->out.h) / 2);
	out->pic.w = out->out.w;
	out->pic.h = out->out.h;
}

/*
 * The grid that puts the most picture on the screen.
 *
 * Which shape of cell is best depends on the shape of the streams and not one
 * of them has connected yet, so this asks the question for an ordinary 16:9
 * source; every landscape source gives the same answer. The screen is what
 * really decides, and on a panel that is taller than it is wide the obvious
 * 2x2 is the worst of the choices for four streams - its cells are upright
 * and the videos are not.
 */
void choose_grid(unsigned n, unsigned screen_w, unsigned screen_h, double fill,
		 unsigned *rows, unsigned *cols)
{
	uint64_t best_area = 0;
	double best_kept = 0.0;
	unsigned best_cells = 0;

	*rows = n;
	*cols = 1;

	for (unsigned r = 1; r <= n; r++) {
		const unsigned c = (n + r - 1) / r;
		Rect cell;
		Layout lay;

		cell.w = screen_w / c;
		cell.h = screen_h / r;
		if (cell.w == 0 || cell.h == 0)
			continue;

		layout_cell(1920, 1080, cell, fill, &lay);

		const uint64_t area = (uint64_t)n * lay.pic.w * lay.pic.h;
		/*
		 * How much of a frame survives the crop. Once the cells are
		 * being filled completely every grid covers the same screen,
		 * and this is what separates them - a row of four upright
		 * slivers covers as much as four wide strips do, while showing
		 * a tenth of each camera.
		 */
		const double kept = (double)lay.crop.w * lay.crop.h /
				    ((double)1920 * 1080);
		bool better = area > best_area;

		if (!better && area == best_area)
			better = kept > best_kept ||
				 (kept == best_kept && r * c < best_cells);

		if (better) {
			best_area = area;
			best_kept = kept;
			best_cells = r * c;
			*rows = r;
			*cols = c;
		}
	}
}

/* --------------------------------------------------------------------- */

class Player
{
    public:
	explicit Player(const BoxCfg &cfg) : cfg_(cfg)
	{
	}
	~Player()
	{
		teardown();
	}

	int run();

    private:
	bool setup();
	void teardown();

	bool assign_sinks();
	bool open_decoder(Channel &ch, bool probing);
	void close_decoder(Channel &ch);
	bool build_buffers(Channel &ch);
	bool build_buffers_once(Channel &ch);
	bool reattach_buffers(Channel &ch);
	void free_pipeline(Channel &ch);
	void stop_channel(Channel &ch, const std::string &why);
	void note_link(Channel &ch);

	void feed(Channel &ch);
	void service(Channel &ch);
	void take_display_frame(Channel &ch);
	void expire_consumers(Channel &ch);
	void drain_reclaim(Channel &ch);
	void present();
	void report(double elapsed, double since);
	void summary(double elapsed);

	bool attach_ai(Channel &ch, unsigned stride, size_t frame_size);
	void draw_boxes();

	BoxCfg cfg_;
	struct display *disp_ = nullptr;
	/* The box layer. Only opened when a model is running. */
	Osd osd_;
	/* What AIBox.text gets drawn with. Unloaded by default; text is
	 * simply skipped then. */
	OsdFont font_;
	std::vector<uint8_t> text_mask_; /* scratch for one string */
	unsigned tw_ = 0, th_ = 0;
	bool osd_on_ = false;
	/* The one inference thread, shared by every channel. Null when no
	 * model was named, in which case the AI leg is the stub. */
	std::unique_ptr<AIEngine> ai_;
	std::vector<std::unique_ptr<Channel> > chans_;
	unsigned rows_ = 1, cols_ = 1;
	/* Looked up once, here, and handed to every csc2d_open(): probing
	 * opens video nodes, and the camera driver tears its pipeline down
	 * when one of its own is closed. */
	char csc_dev_[64] = { 0 };
	bool have_csc_dev_ = false;
	/* CPU and memory, sampled once per -v block. Needs a previous
	 * sample to report a percentage, so it is primed in run(). */
	struct sysstat sys_ = {};
};

/* --------------------------------------------------------------------- */

bool Player::setup()
{
	unsigned n = (unsigned)cfg_.urls.size();

	/* The one card there is: the display controller is the only driver
	 * on this board that registers a DRM device. */
	disp_ = display_init(0);
	if (disp_ == nullptr) {
		fprintf(stderr, "cannot open /dev/dri/card0\n");
		return false;
	}
	printf("screen is %ux%u\n", disp_->width, disp_->height);

	if (cfg_.rows != 0 && cfg_.cols != 0) {
		rows_ = cfg_.rows;
		cols_ = cfg_.cols;
		if (rows_ * cols_ < n) {
			fprintf(stderr,
				"a %ux%u grid has %u cells and there are %u streams\n",
				rows_, cols_, rows_ * cols_, n);
			return false;
		}
	} else {
		choose_grid(n, disp_->width, disp_->height, cfg_.fill, &rows_,
			    &cols_);
	}

	if (disp_->width / cols_ < 16 || disp_->height / rows_ < 16) {
		fprintf(stderr, "a %ux%u grid leaves nothing to draw in\n",
			rows_, cols_);
		return false;
	}

	for (unsigned i = 0; i < n; i++) {
		std::unique_ptr<Channel> ch(new Channel());
		const unsigned col = i % cols_;
		const unsigned row = i / cols_;

		ch->idx = i;
		ch->url = cfg_.urls[i];

		/*
		 * Cells are cut from the screen's own edges rather than from a
		 * rounded cell size, so they tile it exactly: a row is as tall
		 * as the next row's top, and the last one ends at the bottom.
		 */
		ch->cell.x = even(col * disp_->width / cols_);
		ch->cell.y = even(row * disp_->height / rows_);
		ch->cell.w = even((col + 1) * disp_->width / cols_) - ch->cell.x;
		ch->cell.h =
			even((row + 1) * disp_->height / rows_) - ch->cell.y;
		chans_.push_back(std::move(ch));
	}

	printf("%u stream(s) in a %ux%u grid, cells of about %ux%u\n", n, rows_,
	       cols_, chans_[0]->cell.w, chans_[0]->cell.h);
	if (cfg_.ai && !cfg_.ai_models.empty()) {
		printf("AI leg on every stream: %ux%u RGB888P, inferred on the KPU\n",
		       cfg_.ai_w, cfg_.ai_h);
		for (size_t i = 0; i < cfg_.ai_models.size(); i++) {
			const std::string task =
				cfg_.ai_tasks.empty() ?
					"face" :
					cfg_.ai_tasks[std::min<size_t>(
						i, cfg_.ai_tasks.size() - 1)];
			printf("  model %zu: %s (%s)\n", i,
			       cfg_.ai_models[i].c_str(), task.c_str());
		}
		ai_.reset(new AIEngine());
		if (!cfg_.ai_reco.empty())
			printf("  plate numbers read with %s\n",
			       cfg_.ai_reco.c_str());
		if (!cfg_.ai_font.empty()) {
			if (font_.load(cfg_.ai_font.c_str(), 28))
				printf("  text drawn with %s\n",
				       cfg_.ai_font.c_str());
			else
				printf("  text font %s missing or unreadable, "
				       "boxes only\n",
				       cfg_.ai_font.c_str());
		}
		ai_->start();
	} else if (cfg_.ai) {
		printf("AI leg on every stream: %ux%u RGB888P, held %u ms\n",
		       cfg_.ai_w, cfg_.ai_h, kAiStubHoldMs);
	}
	printf("\n");

	if (!assign_sinks())
		return false;

	/*
	 * After the streams, so that the pictures get first pick of the
	 * layers and the boxes take what is left. Not fatal: a run that can
	 * show the video but has no layer to spare still reports what the
	 * models found on the console.
	 */
	if (ai_ && cfg_.boxes) {
		osd_on_ = osd_.open(disp_, disp_->width, disp_->height, 0);
		if (osd_on_)
			printf("boxes drawn on layer %u\n", osd_.plane_id());
		else
			fprintf(stderr,
				"carrying on without boxes on screen\n");
	}

	/*
	 * Only the streams that landed on an RGB layer need the 2D engine, so
	 * a board without the node is only a problem for those - and saying
	 * so once here beats four identical failures later on.
	 */
	for (size_t i = 0; i < chans_.size(); i++) {
		if (!chans_[i]->rgb_sink)
			continue;
		if (!have_csc_dev_ &&
		    v4l2node_find("nonai-2d", 0, csc_dev_, sizeof(csc_dev_)) != 0) {
			fprintf(stderr,
				"no 2D engine node: load the nonai2d driver, or "
				"show no more than three streams\n");
			return false;
		}
		have_csc_dev_ = true;
	}

	unsigned live = 0;

	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];

		if (ch.state == Channel::Stopped)
			continue;
		if (!ch.src.open(ch.url, cfg_.file)) {
			stop_channel(ch, MediaSource::is_file(ch.url) ?
						 "the file could not be opened" :
						 "the URL could not be opened");
			continue;
		}

		/*
		 * A file has already said everything about itself by now -
		 * container, codec, size, length - where a network stream has
		 * not even answered yet. Saying so here is what makes a run
		 * against a file reproducible: the line is in the log.
		 */
		if (ch.src.from_file()) {
			const FileSource *f = ch.src.file();
			char len[32] = "unknown length";

			if (f->duration() > 0)
				snprintf(len, sizeof(len), "%.1fs",
					 f->duration());

			printf("channel %u: %s, %s, %s", ch.idx,
			       ch.url.c_str(), f->format_name(), len);
			if (cfg_.file.rate <= 0.0)
				printf(", played as fast as the hardware takes it");
			else if (cfg_.file.rate != 1.0)
				printf(", played at %.2gx", cfg_.file.rate);
			if (cfg_.file.loop)
				printf(", looping");
			printf("\n");
		}

		ch.started = now_seconds();
		live++;
	}

	if (live == 0) {
		fprintf(stderr, "not one stream could be started\n");
		return false;
	}
	if (live != n)
		printf("going ahead with the %u streams that did get a layer\n",
		       live);

	return true;
}

/*
 * The three video layers take the scale engine's NV12 straight; the four OSD
 * layers take packed RGB, which costs a pass of the 2D engine on the way.
 * Video layers first, so the cheap path is used up before the dear one.
 */
bool Player::assign_sinks()
{
	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];
		struct display_plane *p;

		p = display_get_plane_by_id(disp_, DRM_FORMAT_NV12, 0);
		if (p != nullptr) {
			ch.plane = p;
			ch.plane_fourcc = DRM_FORMAT_NV12;
			ch.rgb_sink = false;
			continue;
		}

		p = display_get_plane_by_id(disp_, kCscDrm, 0);
		if (p == nullptr) {
			stop_channel(ch, "there is no layer left of any kind");
			continue;
		}
		ch.plane = p;
		ch.plane_fourcc = kCscDrm;
		ch.rgb_sink = true;
	}

	return true;
}

/* --------------------------------------------------------------------- */

bool Player::open_decoder(Channel &ch, bool probing)
{
	kd_dec_cfg cfg;
	int ret;

	kd_dec_cfg_default(&cfg);
	cfg.codec = ch.src.codec() == IOnVideoData::VideoTypeH265 ?
			    KD_CODEC_H265 :
			    KD_CODEC_H264;
	cfg.pixfmt = KD_PIXFMT_NV12;
	/*
	 * A hint only, and the size is still checked against the stream
	 * itself: KD_ERR_SRC_CHANGE still arrives if it was wrong.
	 */
	cfg.width = probing ? 0 : ch.stream_w;
	cfg.height = probing ? 0 : ch.stream_h;
	/*
	 * Decoded at the stream's own size.
	 *
	 * The decoder can shrink on its way out, and doing so would cut the
	 * bytes every stage past here has to move. But its scaler replaces
	 * the one output rather than adding a second, and the size is fixed
	 * before kd_dec_start(), so whatever is chosen here caps every leg
	 * for the life of the decoder. A recording with the AI result drawn
	 * into it wants the full picture, and that is decided long after this
	 * call - so the full picture is what gets decoded, and the scale
	 * engine gives each leg the size it actually asked for.
	 */
	cfg.scale_width = 0;
	cfg.scale_height = 0;

	/* 0 means the library does not allocate the output itself, which is
	 * what makes the DRM buffers usable directly and what makes
	 * KD_ERR_SRC_CHANGE arrive. */
	cfg.auto_output_buffers = 0;

	ret = kd_dec_create(&ch.dec, &cfg);
	if (ret != KD_OK) {
		fprintf(stderr, "channel %u: no decoder: %s\n", ch.idx,
			kd_strerror(ret));
		ch.dec = nullptr;
		return false;
	}

	/*
	 * With the size known the decoder describes its frames before it is
	 * started, so the DRM buffers go on its queue first and the whole
	 * stream runs on one STREAMON. Should the stream turn out to be a
	 * different size after all, KD_ERR_SRC_CHANGE still arrives and
	 * reattach_buffers() swaps the frames out.
	 */
	if (!probing) {
		ret = kd_dec_get_frameinfo(ch.dec, &ch.info);
		if (ret != KD_OK) {
			fprintf(stderr,
				"channel %u: the decoder would not describe its "
				"frames: %s\n",
				ch.idx, kd_strerror(ret));
			goto fail;
		}

		layout_cell(ch.info.width, ch.info.height, ch.cell, cfg_.fill,
			    &ch.geo);

		if (!build_buffers(ch)) {
			fprintf(stderr,
				"channel %u: its frames could not be set up\n",
				ch.idx);
			goto fail;
		}
	}

	ret = kd_dec_start(ch.dec);
	if (ret != KD_OK) {
		fprintf(stderr, "channel %u: the decoder would not start: %s\n",
			ch.idx, kd_strerror(ret));
		goto fail;
	}

	return true;

fail:
	close_decoder(ch);
	return false;
}

void Player::close_decoder(Channel &ch)
{
	if (ch.dec == nullptr)
		return;

	for (size_t i = 0; i < ch.held_valid.size(); i++) {
		if (ch.held_valid[i]) {
			kd_dec_release_frame(ch.dec, &ch.held[i]);
			ch.held_valid[i] = false;
		}
	}

	kd_dec_stop(ch.dec);
	kd_dec_destroy(ch.dec);
	ch.dec = nullptr;

	if (ch.grp != nullptr) {
		kd_bufgroup_destroy(ch.grp);
		ch.grp = nullptr;
	}
}

/*
 * Build the decoder's output frames, the scale engine group over the same
 * memory, and every channel's output buffers - or leave nothing behind.
 *
 * Half an allocation is of no use to anybody, and every caller of this treats
 * a failure as fatal to the channel - so without the unwind the DRM buffers
 * that did get made would sit there until the process exits.
 */
bool Player::build_buffers(Channel &ch)
{
	if (build_buffers_once(ch))
		return true;

	free_pipeline(ch);
	return false;
}

bool Player::build_buffers_once(Channel &ch)
{
	const unsigned count = ch.info.min_buffers + cfg_.dec_extra;
	const unsigned stride = ch.info.plane_stride[0] != 0 ?
					ch.info.plane_stride[0] :
					ch.info.stride;
	kd_vpss_grp_cfg gcfg;
	int ret;

	/*
	 * NV12 as two planes is what this driver reports and what everything
	 * downstream is built around: one dmabuf each, which is the layout
	 * both the scale engine's DDR read port and DRM are happy with. A
	 * single-plane report would mean guessing where the chroma starts,
	 * and a wrong guess shows a green picture without anybody saying why
	 * - so it stops here instead.
	 */
	if (ch.info.nplanes != 2) {
		fprintf(stderr,
			"channel %u: the decoder reports NV12 in %u plane(s) "
			"and this expects 2\n",
			ch.idx, ch.info.nplanes);
		return false;
	}

	ch.in.resize(count);
	ch.held.resize(count);
	ch.held_valid.assign(count, false);
	ch.pending.clear();
	ch.onscreen = -1;

	ret = kd_bufgroup_create_external(&ch.grp, count);
	if (ret != KD_OK) {
		fprintf(stderr, "channel %u: no buffer group: %s\n", ch.idx,
			kd_strerror(ret));
		return false;
	}

	/*
	 * The decoder's output buffers and the scale engine's input buffers
	 * are the same memory, committed to both under the same indices:
	 * the index a kd_frame comes back with is the index put_frame takes.
	 */
	for (unsigned i = 0; i < count; i++) {
		InSlot &s = ch.in[i];
		int fds[2];
		size_t sizes[2];

		s.nplanes = 2;

		/*
		 * Asked for as a stride wide and 8 bits per pixel, so DRM's
		 * pitch comes back equal to the decoder's. Height is the
		 * plane's own byte count divided by that, which covers the
		 * chroma plane and any slack the driver wants.
		 */
		for (unsigned p = 0; p < 2; p++) {
			const size_t want = ch.info.plane_size[p];
			const unsigned lines =
				(unsigned)((want + stride - 1) / stride);

			if (drmbuf_alloc(disp_->fd, stride, lines,
					 &s.plane[p]) != 0) {
				fprintf(stderr,
					"channel %u: DRM would not give %zu bytes "
					"for plane %u\n",
					ch.idx, want, p);
				return false;
			}
			fds[p] = s.plane[p].fd;
			sizes[p] = s.plane[p].size;
		}

		ret = kd_bufgroup_commit_planes(ch.grp, i, fds, sizes, 2);
		if (ret != KD_OK) {
			fprintf(stderr,
				"channel %u: the decoder would not take frame %u: "
				"%s\n",
				ch.idx, i, kd_strerror(ret));
			return false;
		}
	}

	kd_vpss_grp_cfg_default(&gcfg);
	gcfg.width = ch.info.width;
	gcfg.height = ch.info.height;
	gcfg.format = KD_VPSS_FMT_NV12;
	gcfg.stride = stride;
	gcfg.buffer_count = count;

	ret = kd_vpss_create_grp(&ch.vg, &gcfg);
	if (ret != KD_VPSS_OK) {
		fprintf(stderr, "channel %u: no scale group: %s\n", ch.idx,
			kd_vpss_strerror(ret));
		return false;
	}

	for (unsigned i = 0; i < count; i++) {
		InSlot &s = ch.in[i];
		kd_vpss_plane vp[2];

		for (unsigned p = 0; p < 2; p++) {
			vp[p].fd = s.plane[p].fd;
			vp[p].offset = 0;
			vp[p].size = s.plane[p].size;
		}

		ret = kd_vpss_commit_in(ch.vg, i, vp, 2);
		if (ret != KD_VPSS_OK) {
			fprintf(stderr,
				"channel %u: the scale engine would not take "
				"frame %u: %s\n",
				ch.idx, i, kd_vpss_strerror(ret));
			return false;
		}
	}

	/* --- the display leg ------------------------------------------- */

	{
		kd_vpss_chn_cfg ccfg;
		/*
		 * NV12 whichever layer this stream got. The engine can write
		 * the RGB an OSD layer wants, but only one of its channels per
		 * frame may, and the AI leg's planar RGB is already that one -
		 * ask for a second and no channel of the frame completes, not
		 * even the ones still on NV12. So the 2D engine makes the RGB
		 * instead, a pass later, out of what is written here.
		 */
		const kd_vpss_fmt fmt = KD_VPSS_FMT_NV12;
		const unsigned vo_stride =
			kd_vpss_default_stride(fmt, ch.geo.out.w);
		size_t vsizes[KD_VPSS_MAX_PLANES];
		const size_t vo_size = kd_vpss_plane_sizes(
			fmt, vo_stride, ch.geo.out.h, vsizes, NULL);

		kd_vpss_chn_cfg_default(&ccfg);
		ccfg.type = KD_VPSS_CHN_SCALE;
		ccfg.crop.left = ch.geo.crop.x;
		ccfg.crop.top = ch.geo.crop.y;
		ccfg.crop.right = ch.geo.crop.x + ch.geo.crop.w - 1;
		ccfg.crop.bottom = ch.geo.crop.y + ch.geo.crop.h - 1;
		ccfg.width = ch.geo.out.w;
		ccfg.height = ch.geo.out.h;
		ccfg.format = fmt;
		ccfg.buffer_count = kVoBuffers;

		ret = kd_vpss_add_chn(ch.vg, CHN_DISPLAY, &ccfg);
		if (ret != KD_VPSS_OK) {
			fprintf(stderr,
				"channel %u: no display leg: %s\n", ch.idx,
				kd_vpss_strerror(ret));
			return false;
		}

		/*
		 * The 2D engine has no stride of its own: it works every line
		 * start out from the width, so it is told the scale engine's
		 * stride as the width and writes that many samples per line.
		 * The columns past the picture are converted too and simply
		 * never shown.
		 */
		if (ch.rgb_sink) {
			ch.csc = csc2d_open(csc_dev_, vo_stride, ch.geo.out.h,
					    kCscV4l2, kVoBuffers, kVoBuffers);
			if (ch.csc == nullptr)
				return false;
		}

		const unsigned dst_bpl =
			ch.csc != nullptr ? csc2d_dst_bytesperline(ch.csc) : 0;

		ch.vo.resize(kVoBuffers);
		ch.vo_frames.resize(kVoBuffers);
		for (unsigned i = 0; i < kVoBuffers; i++) {
			OutSlot &o = ch.vo[i];
			unsigned screen_stride;

			if (ch.rgb_sink) {
				int fds[2];
				size_t sizes[2];
				kd_vpss_plane vp[2];

				/*
				 * NV12 in two allocations rather than one: the
				 * 2D engine takes a dmabuf per plane and reads
				 * every one of them from its start, so a single
				 * buffer with the chroma at an offset is not a
				 * shape it can be given.
				 */
				for (unsigned p = 0; p < 2; p++) {
					if (drmbuf_alloc(
						    disp_->fd, vo_stride,
						    (unsigned)((vsizes[p] +
								vo_stride - 1) /
							       vo_stride),
						    &o.plane[p]) != 0)
						return false;
					fds[p] = o.plane[p].fd;
					sizes[p] = o.plane[p].size;
					vp[p].fd = o.plane[p].fd;
					vp[p].offset = 0;
					vp[p].size = o.plane[p].size;
				}
				o.nplanes = 2;

				ret = kd_vpss_commit_out(ch.vg, CHN_DISPLAY, i,
							 vp, 2);
				if (ret != KD_VPSS_OK) {
					fprintf(stderr,
						"channel %u: the display leg "
						"would not take buffer %u: %s\n",
						ch.idx, i,
						kd_vpss_strerror(ret));
					return false;
				}

				if (csc2d_bind_src(ch.csc, i, fds, sizes, 2) != 0)
					return false;

				/* What the layer scans out is the 2D engine's
				 * output, not the scale engine's. */
				if (drmbuf_alloc(disp_->fd, dst_bpl,
						 ch.geo.out.h, &o.buf) != 0)
					return false;
				if (csc2d_bind_dst(ch.csc, i, o.buf.fd,
						   o.buf.size) != 0)
					return false;
				screen_stride = dst_bpl;
			} else {
				if (drmbuf_alloc(disp_->fd, vo_stride,
						 (unsigned)((vo_size + vo_stride -
							     1) /
							    vo_stride),
						 &o.buf) != 0)
					return false;

				ret = kd_vpss_commit_out_single(ch.vg,
								CHN_DISPLAY, i,
								o.buf.fd);
				if (ret != KD_VPSS_OK) {
					fprintf(stderr,
						"channel %u: the display leg "
						"would not take buffer %u: %s\n",
						ch.idx, i,
						kd_vpss_strerror(ret));
					return false;
				}
				screen_stride = vo_stride;
			}

			o.fb = display_import_buffer(ch.plane, o.buf.fd,
						     ch.geo.out.w, ch.geo.out.h,
						     screen_stride);
			if (o.fb == nullptr) {
				fprintf(stderr,
					"channel %u: DRM would not show buffer "
					"%u\n",
					ch.idx, i);
				return false;
			}
		}

		if (ch.csc != nullptr && csc2d_start(ch.csc) != 0)
			return false;
	}

	/* --- the AI leg ------------------------------------------------- */

	if (cfg_.ai) {
		kd_vpss_chn_cfg ccfg;
		const unsigned ai_stride = kd_vpss_default_stride(
			KD_VPSS_FMT_RGB888P, cfg_.ai_w);
		size_t asizes[KD_VPSS_MAX_PLANES];
		const size_t ai_size = kd_vpss_plane_sizes(
			KD_VPSS_FMT_RGB888P, ai_stride, cfg_.ai_h, asizes,
			NULL);

		kd_vpss_chn_cfg_default(&ccfg);
		ccfg.type = KD_VPSS_CHN_SCALE;
		ccfg.width = cfg_.ai_w;
		ccfg.height = cfg_.ai_h;
		ccfg.format = KD_VPSS_FMT_RGB888P;
		ccfg.buffer_count = kAiBuffers;

		ret = kd_vpss_add_chn(ch.vg, CHN_AI, &ccfg);
		if (ret != KD_VPSS_OK) {
			fprintf(stderr, "channel %u: no AI leg: %s\n", ch.idx,
				kd_vpss_strerror(ret));
			return false;
		}

		ch.ai.resize(kAiBuffers);
		ch.ai_frames.resize(kAiBuffers);
		for (unsigned i = 0; i < kAiBuffers; i++) {
			OutSlot &o = ch.ai[i];

			if (drmbuf_alloc(disp_->fd, ai_stride,
					 (unsigned)((ai_size + ai_stride - 1) /
						    ai_stride),
					 &o.buf) != 0)
				return false;

			ret = kd_vpss_commit_out_single(ch.vg, CHN_AI, i,
							o.buf.fd);
			if (ret != KD_VPSS_OK) {
				fprintf(stderr,
					"channel %u: the AI leg would not take "
					"buffer %u: %s\n",
					ch.idx, i, kd_vpss_strerror(ret));
				return false;
			}
		}

		if (ai_ && !attach_ai(ch, ai_stride, ai_size))
			return false;
	}

	ret = kd_vpss_start(ch.vg);
	if (ret != KD_VPSS_OK) {
		fprintf(stderr, "channel %u: the scale group would not start: "
				"%s\n",
			ch.idx, kd_vpss_strerror(ret));
		return false;
	}

	ret = kd_dec_attach_output(ch.dec, ch.grp);
	if (ret != KD_OK) {
		fprintf(stderr, "channel %u: attaching the frames failed: %s\n",
			ch.idx, kd_strerror(ret));
		return false;
	}

	char via[96] = "";

	if (ch.csc != nullptr)
		snprintf(via, sizeof(via), " via the 2D engine on %s as R,G,B",
			 csc2d_dev(ch.csc));

	printf("channel %u: %s layer %u%s, %ux%u decoded, crop %ux%u at (%u,%u), "
	       "%ux%u on screen at (%u,%u), %u frames\n",
	       ch.idx, ch.rgb_sink ? "RGB" : "video", ch.plane->plane_id, via,
	       ch.info.width, ch.info.height, ch.geo.crop.w, ch.geo.crop.h,
	       ch.geo.crop.x, ch.geo.crop.y, ch.geo.out.w, ch.geo.out.h,
	       ch.geo.pic.x, ch.geo.pic.y, count);
	return true;
}

/*
 * Hand the channel's AI buffers to the inference thread.
 *
 * Which model a channel runs is decided here, by position: the first
 * --ai-model goes to the first stream and so on, and the last one named covers
 * whatever streams are left. The engine is told the size rather than asked -
 * the scale engine has already been configured for it a few lines above, and
 * the model is checked against it when it is built.
 */
bool Player::attach_ai(Channel &ch, unsigned stride, size_t frame_size)
{
	/*
	 * A tensor is a plain {1,3,h,w} block, so the three planes have to sit
	 * back to back with no padding. They do whenever the width is a
	 * multiple of the engine's 16 sample stride; anything else would have
	 * the model reading a line and a bit of the next one.
	 */
	if (stride != cfg_.ai_w) {
		fprintf(stderr,
			"channel %u: an AI width of %u gives a stride of %u, and "
			"a model cannot read a padded frame - use a multiple of 16\n",
			ch.idx, cfg_.ai_w, stride);
		return false;
	}

	const size_t idx = ch.idx < cfg_.ai_models.size() ?
				   ch.idx :
				   cfg_.ai_models.size() - 1;
	const std::string model = cfg_.ai_models[idx];
	const std::string task = cfg_.ai_tasks.empty() ?
					 "face" :
					 cfg_.ai_tasks[std::min<size_t>(
						 ch.idx, cfg_.ai_tasks.size() - 1)];
	const std::string reco = cfg_.ai_reco;
	const unsigned w = cfg_.ai_w, h = cfg_.ai_h;
	const float obj = cfg_.ai_obj_thresh, nms = cfg_.ai_nms_thresh;
	if (task != "face" && task != "plate" && task != "vehicle" &&
	    task != "object") {
		fprintf(stderr,
			"channel %u: unknown --ai-task '%s' (face, plate, "
			"vehicle or object)\n",
			ch.idx, task.c_str());
		return false;
	}

	/*
	 * An explicit --ai-class wins; otherwise "vehicle" is the road
	 * classes and "object" is the whole class list, which an empty
	 * vector asks the detector for.
	 */
	std::vector<int> classes = cfg_.ai_classes;

	if (classes.empty() && task == "vehicle") {
		unsigned n = 0;
		const int *ids = ObjectDetection::vehicle_classes(&n);

		classes.assign(ids, ids + n);
	}

	/* Built inside the factory, on the worker thread: nncase objects
	 * belong to the thread that drives the KPU. */
	if (!ai_->add_channel(ch.idx, w, h, 3,
			      [model, task, reco, classes, w, h, obj, nms]() {
				      /* The vendored model code prints a line per
				       * stage per frame from debug 1 up, which at
				       * thirty frames a second buries everything
				       * else, so it is left off. */
				      if (task == "plate")
					      return std::unique_ptr<AITask>(
						      new PlateTask(model.c_str(),
								    reco.c_str(), obj, nms, w, h, 0));
				      if (task == "vehicle" || task == "object")
					      return std::unique_ptr<AITask>(
						      new ObjectTask(model.c_str(),
								     classes, task.c_str(),
								     obj, nms, w, h, 0));
				      return std::unique_ptr<AITask>(
					      new FaceTask(model.c_str(), obj, nms, w, h, 0));
			      }))
		return false;

	for (unsigned i = 0; i < ch.ai.size(); i++) {
		OutSlot &o = ch.ai[i];

		if (o.buf.map == nullptr &&
		    drmbuf_map(disp_->fd, &o.buf) != 0) {
			fprintf(stderr,
				"channel %u: AI buffer %u would not map\n",
				ch.idx, i);
			return false;
		}
		if (!ai_->add_buffer(ch.idx, i, o.buf.fd, o.buf.map,
				     frame_size))
			return false;
	}
	return true;
}

/*
 * The stream was not the size the hint said. Build everything for what it
 * really is and put that on the decoder instead.
 *
 * The old frames are only released after the new set has replaced them: the
 * decoder is still holding them until then, and closing their dmabuf fds any
 * earlier would pull memory out from under it.
 */
bool Player::reattach_buffers(Channel &ch)
{
	std::vector<InSlot> old_in;
	std::vector<OutSlot> old_vo, old_ai;
	std::vector<kd_vpss_frame> old_vof, old_aif;
	kd_vpss_grp *old_vg = ch.vg;
	kd_bufgroup *old_grp = ch.grp;
	struct csc2d *old_csc = ch.csc;
	bool ok;

	if (kd_dec_get_frameinfo(ch.dec, &ch.info) != KD_OK) {
		fprintf(stderr,
			"channel %u: the decoder would not describe its frames\n",
			ch.idx);
		return false;
	}

	printf("channel %u: the stream is really %ux%u, replacing its frames\n",
	       ch.idx, ch.info.width, ch.info.height);

	layout_cell(ch.info.width, ch.info.height, ch.cell, cfg_.fill, &ch.geo);

	/* Before the buffers it was told about are replaced, and before
	 * build_buffers() registers the new ones under the same number. */
	if (ai_)
		ai_->drop_channel(ch.idx);

	old_in.swap(ch.in);
	old_vo.swap(ch.vo);
	old_ai.swap(ch.ai);
	old_vof.swap(ch.vo_frames);
	old_aif.swap(ch.ai_frames);
	ch.vg = nullptr;
	ch.grp = nullptr;
	ch.csc = nullptr;
	ch.held.clear();
	ch.held_valid.clear();
	ch.pending.clear();
	ch.onscreen = -1;

	ok = build_buffers(ch);

	if (old_vg != nullptr) {
		kd_vpss_stop(old_vg);
		kd_vpss_destroy_grp(old_vg);
	}
	/* After the group, which is what was still writing into these, and
	 * before the memory the engine was told about. */
	if (old_csc != nullptr)
		csc2d_close(old_csc);
	for (size_t i = 0; i < old_vo.size(); i++) {
		if (old_vo[i].fb != nullptr)
			display_free_buffer(old_vo[i].fb);
		drmbuf_free(disp_->fd, &old_vo[i].buf);
		for (unsigned p = 0; p < old_vo[i].nplanes; p++)
			drmbuf_free(disp_->fd, &old_vo[i].plane[p]);
	}
	for (size_t i = 0; i < old_ai.size(); i++)
		drmbuf_free(disp_->fd, &old_ai[i].buf);
	for (size_t i = 0; i < old_in.size(); i++) {
		for (unsigned p = 0; p < old_in[i].nplanes; p++)
			drmbuf_free(disp_->fd, &old_in[i].plane[p]);
	}
	if (old_grp != nullptr)
		kd_bufgroup_destroy(old_grp);

	return ok;
}

void Player::free_pipeline(Channel &ch)
{
	/* First: the frames it is still holding are released just below, and
	 * the memory behind them is freed at the end of this function. */
	if (ai_)
		ai_->drop_channel(ch.idx);

	if (ch.vg != nullptr) {
		for (size_t i = 0; i < ch.vo.size(); i++) {
			if (ch.vo[i].held)
				kd_vpss_release_chn_frame(ch.vg, CHN_DISPLAY,
							  &ch.vo_frames[i]);
			ch.vo[i].held = false;
		}
		for (size_t i = 0; i < ch.ai.size(); i++) {
			if (ch.ai[i].held)
				kd_vpss_release_chn_frame(ch.vg, CHN_AI,
							  &ch.ai_frames[i]);
			ch.ai[i].held = false;
		}
		kd_vpss_stop(ch.vg);
		kd_vpss_destroy_grp(ch.vg);
		ch.vg = nullptr;
	}

	if (ch.csc != nullptr) {
		csc2d_close(ch.csc);
		ch.csc = nullptr;
	}

	for (size_t i = 0; i < ch.vo.size(); i++) {
		if (ch.vo[i].fb != nullptr) {
			display_free_buffer(ch.vo[i].fb);
			ch.vo[i].fb = nullptr;
		}
		drmbuf_free(disp_->fd, &ch.vo[i].buf);
		for (unsigned p = 0; p < ch.vo[i].nplanes; p++)
			drmbuf_free(disp_->fd, &ch.vo[i].plane[p]);
	}
	ch.vo.clear();
	ch.vo_frames.clear();

	for (size_t i = 0; i < ch.ai.size(); i++)
		drmbuf_free(disp_->fd, &ch.ai[i].buf);
	ch.ai.clear();
	ch.ai_frames.clear();

	for (size_t i = 0; i < ch.in.size(); i++) {
		for (unsigned p = 0; p < ch.in[i].nplanes; p++)
			drmbuf_free(disp_->fd, &ch.in[i].plane[p]);
	}
	ch.in.clear();

	if (ch.grp != nullptr) {
		kd_bufgroup_destroy(ch.grp);
		ch.grp = nullptr;
	}

	ch.held.clear();
	ch.held_valid.clear();
	ch.pending.clear();
	ch.onscreen = -1;
}

/* --------------------------------------------------------------------- */

void Player::stop_channel(Channel &ch, const std::string &why)
{
	if (ch.state == Channel::Stopped)
		return;

	ch.state = Channel::Stopped;
	ch.stop_reason = why;
	printf("channel %u (%s) stopped: %s\n", ch.idx, ch.url.c_str(),
	       why.c_str());
	fflush(stdout);
}

/*
 * A dropped link is not the end of a channel. The client reopens it on its
 * own, so nothing here is torn down: the decoder keeps its frames, the layer
 * keeps the last picture that reached it, and the screen simply holds still
 * until pictures start arriving again.
 */
void Player::note_link(Channel &ch)
{
	bool down = ch.src.reconnecting();

	if (down == ch.link_down)
		return;
	ch.link_down = down;

	if (down) {
		ch.link_down_at = now_seconds();
		printf("channel %u: the stream dropped, the client is "
		       "reopening it - the picture will hold until it is back\n",
		       ch.idx);
		/* Whatever was held back for the decoder belongs to the
		 * sequence that just ended. */
		ch.stashed = false;
		return;
	}

	printf("channel %u: the stream is back after %.1fs (%lu drop%s so far)\n",
	       ch.idx, now_seconds() - ch.link_down_at, ch.src.reconnects(),
	       ch.src.reconnects() == 1 ? "" : "s");
}

void Player::feed(Channel &ch)
{
	for (;;) {
		if (!ch.stashed) {
			if (!ch.src.pop(ch.stash))
				return;
			ch.stashed = true;
		}

		int ret = kd_dec_send_stream(ch.dec, ch.stash.data.data(),
					     ch.stash.data.size(),
					     (int64_t)ch.stash.ts,
					     KD_FLAG_END_OF_FRAME);

		if (ret == KD_ERR_AGAIN) {
			/* No bitstream slot free. Keep the access unit and
			 * come back to it after some frames have been
			 * collected. */
			return;
		}

		ch.stashed = false;

		if (ret != KD_OK) {
			stop_channel(ch, std::string("the decoder refused the "
						     "stream: ") +
						     kd_strerror(ret));
			return;
		}
	}
}

/*
 * Give back the AI leg's frames: the ones the inference thread has finished
 * with, or - when no model is running - the ones the stub has held long
 * enough.
 *
 * A frame not given back is a buffer the scale engine does not have, and it
 * refuses a frame whole rather than per leg, so an AI leg that leaks buffers
 * stops the display leg too.
 */
void Player::expire_consumers(Channel &ch)
{
	if (ch.vg == nullptr)
		return;

	const double now = now_seconds();

	if (ai_) {
		unsigned slot;

		/*
		 * The inference thread never touches libvpss, so giving a
		 * frame back is the main thread's half of the exchange. Every
		 * slot offered comes back here exactly once, whether a model
		 * ran on it or a newer frame pushed it out of the mailbox.
		 */
		while (ai_->reclaim(ch.idx, &slot)) {
			if (slot >= ch.ai.size() || !ch.ai[slot].held)
				continue;
			kd_vpss_release_chn_frame(ch.vg, CHN_AI,
						  &ch.ai_frames[slot]);
			ch.ai[slot].held = false;
		}
	} else {
		for (size_t i = 0; i < ch.ai.size(); i++) {
			if (!ch.ai[i].held || now < ch.ai[i].held_until)
				continue;
			kd_vpss_release_chn_frame(ch.vg, CHN_AI,
						  &ch.ai_frames[i]);
			ch.ai[i].held = false;
		}
	}
}

/*
 * Hand back every input frame the engine has finished with.
 *
 * This cannot live inside the decode loop alone. Most frames become
 * reclaimable within kd_vpss_put_frame() itself, so a drain after each one
 * finds them - but any that do not become reclaimable only once a consumer
 * gives a frame back, and by then the decoder may well have nothing to offer
 * precisely because that frame is the buffer it is short of. Draining only
 * after a successful decode would leave the two waiting on each other.
 */
void Player::drain_reclaim(Channel &ch)
{
	unsigned done;

	if (ch.vg == nullptr || ch.dec == nullptr)
		return;

	while (kd_vpss_reclaim_frame(ch.vg, &done) == KD_VPSS_OK) {
		if (done >= ch.held_valid.size() || !ch.held_valid[done])
			continue;
		kd_dec_release_frame(ch.dec, &ch.held[done]);
		ch.held_valid[done] = false;
	}
}

/*
 * The display leg has a frame ready: put it in the layer's format if that is
 * not what the scale engine wrote, and make it the picture waiting to go on
 * screen.
 *
 * Only one picture can be waiting - the screen flips at its own rate and the
 * stream does not wait for it - so one that was already waiting is given back
 * and counted as skipped.
 */
void Player::take_display_frame(Channel &ch)
{
	kd_vpss_frame g;

	if (kd_vpss_get_chn_frame(ch.vg, CHN_DISPLAY, &g) != KD_VPSS_OK)
		return;

	/*
	 * On an RGB layer the picture is still NV12 here. The 2D engine
	 * converts it into the buffer of the same index, which keeps the one
	 * being written apart from the one on screen exactly as it is when the
	 * scale engine writes the layer's format itself.
	 */
	if (ch.csc != nullptr) {
		const double t0 = now_seconds();
		const int ret = csc2d_run(ch.csc, g.index, g.index, 200);
		const double dt = (now_seconds() - t0) * 1e3;

		ch.csc_count++;
		ch.csc_total_ms += dt;
		if (dt > ch.csc_max_ms)
			ch.csc_max_ms = dt;

		if (ret != 0) {
			kd_vpss_release_chn_frame(ch.vg, CHN_DISPLAY, &g);
			ch.skipped++;
			return;
		}
	}

	/*
	 * One buffer is being scanned out, so the queue can hold the rest.
	 * Only when even that is full has the stream really outrun the screen,
	 * and then the oldest picture is the one to lose.
	 */
	const size_t room = ch.vo.size() > 1 ? ch.vo.size() - 1 : 1;

	while (ch.pending.size() >= room) {
		const int old = ch.pending.front();

		if (ch.vo[old].held) {
			kd_vpss_release_chn_frame(ch.vg, CHN_DISPLAY,
						  &ch.vo_frames[old]);
			ch.vo[old].held = false;
		}
		ch.pending.erase(ch.pending.begin());
		ch.skipped++;
	}

	ch.vo_frames[g.index] = g;
	ch.vo[g.index].held = true;
	ch.pending.push_back((int)g.index);
}

void Player::service(Channel &ch)
{
	if (ch.state != Channel::Stopped)
		note_link(ch);

	switch (ch.state) {
	case Channel::Connecting: {
		if (ch.src.ended()) {
			stop_channel(ch, ch.src.from_file() ?
						 "the file ended" :
						 "the client gave up reopening "
						 "the stream");
			return;
		}
		if (ch.src.codec() == IOnVideoData::VideoTypeInvalid) {
			if (now_seconds() - ch.started > kConnectTimeout)
				stop_channel(ch,
					     "the server never said what it was "
					     "sending");
			return;
		}

		unsigned w = 0;
		unsigned h = 0;

		ch.src.hinted_size(&w, &h);
		if (w != 0 && h != 0) {
			/*
			 * The size came out of the stream's own parameter set,
			 * so the decoder can be built straight away - no
			 * throwaway decoder, no waiting for a second keyframe,
			 * and the frames go on its queue before it starts.
			 */
			ch.stream_w = w;
			ch.stream_h = h;
			layout_cell(w, h, ch.cell, cfg_.fill, &ch.geo);
			printf("channel %u: stream is %ux%u (read from its "
			       "parameter set)\n",
			       ch.idx, w, h);
			if (!open_decoder(ch, false)) {
				stop_channel(ch, "the decoder could not be built");
				return;
			}
			ch.state = Channel::Running;
			fflush(stdout);
			return;
		}

		if (ch.src.depth() == 0)
			return;

		printf("channel %u: the parameter set could not be read, so "
		       "the size has to be learnt by decoding once. This takes "
		       "a group of pictures.\n",
		       ch.idx);
		if (!open_decoder(ch, true)) {
			stop_channel(ch, "the probe decoder could not be built");
			return;
		}
		ch.state = Channel::Probing;
		return;
	}

	case Channel::Probing: {
		kd_frame f;
		int ret;

		feed(ch);
		if (ch.state == Channel::Stopped)
			return;

		ret = kd_dec_get_frame(ch.dec, &f, 0);
		if (ret == KD_ERR_SRC_CHANGE) {
			kd_dec_frameinfo info;

			if (kd_dec_get_frameinfo(ch.dec, &info) != KD_OK) {
				stop_channel(ch, "the decoder would not say what "
						 "size the stream is");
				return;
			}
			ch.stream_w = info.width;
			ch.stream_h = info.height;
			layout_cell(info.width, info.height, ch.cell, cfg_.fill,
				    &ch.geo);
			printf("channel %u: stream is %ux%u, rebuilding the "
			       "decoder. This takes one group of pictures.\n",
			       ch.idx, info.width, info.height);

			close_decoder(ch);
			ch.src.resync();
			ch.stashed = false;

			if (!open_decoder(ch, false)) {
				stop_channel(ch, "the decoder could not be "
						 "rebuilt");
				return;
			}
			ch.state = Channel::Running;
			fflush(stdout);
			return;
		}
		if (ret == KD_ERR_EOS) {
			stop_channel(ch, "the stream ended before its size was "
					 "known");
			return;
		}
		if (ret == KD_OK) {
			/* Should not happen without output buffers, but if it
			 * does the frame must not be kept. */
			kd_dec_release_frame(ch.dec, &f);
		}
		if (ch.src.ended() && ch.src.depth() == 0)
			stop_channel(ch, ch.src.from_file() ?
						 "the file ended" :
						 "the client gave up reopening "
						 "the stream");
		return;
	}

	case Channel::Running: {
		feed(ch);
		if (ch.state == Channel::Stopped)
			return;

		expire_consumers(ch);
		/* Before asking the decoder for a frame, not only after: what
		 * the consumers just gave back is what it has to decode into. */
		drain_reclaim(ch);

		for (;;) {
			kd_frame f;
			int ret = kd_dec_get_frame(ch.dec, &f, 0);

			if (ret == KD_ERR_AGAIN)
				break;
			if (ret == KD_ERR_EOS) {
				stop_channel(ch, "the stream ended");
				return;
			}
			if (ret == KD_ERR_SRC_CHANGE) {
				/*
				 * Before the first frame this only means the
				 * parameter set did not describe the stream:
				 * swap the frames for ones that fit and carry
				 * on. Later on it is a real mid-stream change,
				 * and by then the frames are being scanned out
				 * - which this demo does not follow.
				 */
				if (ch.decoded != 0) {
					stop_channel(ch,
						     "the stream changed "
						     "resolution part way "
						     "through, which this demo "
						     "does not follow");
					return;
				}
				if (!reattach_buffers(ch)) {
					stop_channel(ch, "its frames could not "
							 "be replaced");
					return;
				}
				break;
			}
			if (ret != KD_OK) {
				stop_channel(ch,
					     std::string("decoding failed: ") +
							     kd_strerror(ret));
				return;
			}

			ch.decoded++;
			ch.held[f.index] = f;
			ch.held_valid[f.index] = true;

			/* One pass of the engine, every consumer at once. */
			const double t0 = now_seconds();
			unsigned mask = 0;

			ret = kd_vpss_put_frame(ch.vg, f.index, f.pts, &mask);
			if (ret != KD_VPSS_OK && ret != KD_VPSS_ERR_AGAIN) {
				stop_channel(ch,
					     std::string("the scale engine "
							 "failed: ") +
							     kd_vpss_strerror(
								     ret));
				return;
			}

			const double dt = (now_seconds() - t0) * 1e3;

			if (ret == KD_VPSS_OK) {
				ch.scaled++;
				ch.put_total_ms += dt;
				if (dt > ch.put_max_ms)
					ch.put_max_ms = dt;

				if (mask & (1u << CHN_DISPLAY))
					take_display_frame(ch);

				if (cfg_.ai && (mask & (1u << CHN_AI))) {
					kd_vpss_frame g;

					if (kd_vpss_get_chn_frame(ch.vg, CHN_AI,
								  &g) ==
					    KD_VPSS_OK) {
						ch.ai_frames[g.index] = g;
						ch.ai[g.index].held = true;
						if (ai_) {
							/* Comes back through
							 * expire_consumers(),
							 * inferred or dropped. */
							ai_->offer(ch.idx,
								   g.index);
						} else {
							ch.ai[g.index].held_until =
								now_seconds() +
								(double)kAiStubHoldMs /
									1e3;
						}
					}
				}
			} else {
				/*
				 * Nothing could take the frame. put_frame()
				 * leaves the input untouched when it says so,
				 * which also means the reclaim list will never
				 * offer it - it goes back to the decoder from
				 * here or not at all.
				 */
				kd_dec_release_frame(ch.dec, &ch.held[f.index]);
				ch.held_valid[f.index] = false;
				ch.skipped++;
			}

			/* The engine has read the input by now, so the decoder
			 * can have it back. */
			drain_reclaim(ch);
		}

		if (ch.src.ended() && ch.src.depth() == 0 && ch.pending.empty())
			stop_channel(ch, ch.src.from_file() ?
						 "the file ended" :
						 "the client gave up reopening "
						 "the stream");
		return;
	}

	case Channel::Stopped:
	default:
		return;
	}
}

/* --------------------------------------------------------------------- */

/*
 * Put the latest detections on the box layer.
 *
 * A box comes back in the pixels of the AI leg's own frame, which the scale
 * engine made from the whole decoded picture with no crop. The display leg
 * took a crop of that same decoded picture and scaled it into its cell. So
 * the way across is through the decoded frame: AI pixels up to decoded
 * pixels, decoded pixels minus the crop origin, then scaled by what the
 * display leg scaled by and offset to where the cell sits.
 *
 * Boxes on a part of the picture the display leg cropped away land outside
 * the cell; Osd::rect() clips them, so they are simply not seen.
 */
void Player::draw_boxes()
{
	std::vector<AIBox> boxes;
	uint64_t seq;
	bool anything_new = false;

	if (!osd_on_)
		return;

	/*
	 * Erasing wipes every channel's boxes at once, so a redraw has to
	 * redraw all of them. One channel having a new result is therefore
	 * enough to make the whole canvas worth rebuilding - and if none has,
	 * there is nothing to do at all. This is what keeps a loop that spins
	 * every couple of milliseconds from repainting thirty times between
	 * two inferences.
	 */
	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];

		ai_->latest(ch.idx, &boxes, &seq);
		if (seq != ch.box_seq) {
			ch.box_seq = seq;
			anything_new = true;
		}
	}
	if (!anything_new)
		return;

	osd_.begin();

	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];

		if (ch.state != Channel::Running)
			continue;
		if (ch.geo.crop.w == 0 || ch.geo.crop.h == 0)
			continue;

		ai_->latest(ch.idx, &boxes, &seq);
		if (boxes.empty())
			continue;

		const double up_x = (double)ch.info.width / cfg_.ai_w;
		const double up_y = (double)ch.info.height / cfg_.ai_h;
		const double sx = (double)ch.geo.out.w / ch.geo.crop.w;
		const double sy = (double)ch.geo.out.h / ch.geo.crop.h;

		for (size_t b = 0; b < boxes.size(); b++) {
			const AIBox &k = boxes[b];
			const double dx = k.x * up_x, dy = k.y * up_y;
			const double dw = k.w * up_x, dh = k.h * up_y;
			const int bx = (int)(ch.geo.pic.x +
					     (dx - ch.geo.crop.x) * sx);
			const int by = (int)(ch.geo.pic.y +
					     (dy - ch.geo.crop.y) * sy);
			const int bw = (int)(dw * sx), bh = (int)(dh * sy);

			osd_.rect(bx, by, bw, bh, kOsdGreen, kBoxThick);

			/* The landmark points ride along in the same frame as
			 * the box: five facial keypoints for a face, four
			 * corners for a plate. A face gets the vendor demo's
			 * colour per feature, a plate stays the box colour. */
			const int dot = (int)kBoxThick + 1;
			const bool faces = k.nkps == 5;

			for (unsigned p = 0; p + 1 < 2 * k.nkps; p += 2) {
				const double px = k.kps[p] * up_x;
				const double py = k.kps[p + 1] * up_y;
				const uint32_t col = faces ?
					kOsdFaceKps[p / 2] : kOsdGreen;

				osd_.fill((int)(ch.geo.pic.x +
						(px - ch.geo.crop.x) * sx) -
					  dot / 2,
					  (int)(ch.geo.pic.y +
						(py - ch.geo.crop.y) * sy) -
					  dot / 2,
					  dot, dot, col);
			}

			/* What the box reads as - the plate number - drawn
			 * above it, or below when there is no room. */
			if (k.text[0]) {
				font_.render(k.text, text_mask_, &tw_, &th_);

				if (tw_ && th_) {
					int ty = by - (int)th_ - 4;

					if (ty < 0)
						ty = by + bh + 4;
					osd_.mask(bx, ty, text_mask_.data(),
						  tw_, th_, kOsdGreen);
				}
			}
		}
	}
}

void Player::present()
{
	int committed[kMaxChannels];
	unsigned n = 0;

	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];

		if (ch.state != Channel::Running || ch.pending.empty())
			continue;

		/*
		 * The mode only has to be set once per request. Leaving every
		 * layer's "first" flag on would put the connector and CRTC
		 * properties into the same request several times over.
		 */
		if (n != 0)
			ch.plane->first = false;

		/* The oldest first: the queue is there to spread a burst over
		 * the flips that follow it, not to skip ahead. */
		display_update_buffer(ch.vo[ch.pending.front()].fb,
				      ch.geo.pic.x, ch.geo.pic.y);
		committed[n++] = (int)i;
	}

	if (n == 0) {
		/* Nothing new anywhere. Give the decoders a moment rather
		 * than spinning on them. */
		usleep(2000);
		return;
	}

	/* Rides along with the first picture, so the box layer appears in the
	 * same refresh as the video rather than in a request of its own. */
	if (osd_on_)
		osd_.attach_once();

	if (display_commit(disp_) != 0) {
		fprintf(stderr, "the screen refused the update\n");
		return;
	}
	display_wait_vsync(disp_);

	for (unsigned k = 0; k < n; k++) {
		Channel &ch = *chans_[committed[k]];

		/*
		 * Now that the new frame is the one being scanned out, the
		 * one it replaced can go back to its channel - not before,
		 * or the engine would write over a picture still on screen.
		 */
		const int shown_now = ch.pending.front();

		if (ch.onscreen >= 0 && ch.onscreen != shown_now &&
		    ch.vo[ch.onscreen].held) {
			kd_vpss_release_chn_frame(ch.vg, CHN_DISPLAY,
						  &ch.vo_frames[ch.onscreen]);
			ch.vo[ch.onscreen].held = false;
		}

		ch.onscreen = shown_now;
		ch.pending.erase(ch.pending.begin());
		ch.shown++;
	}
}

/* --------------------------------------------------------------------- */

/* @elapsed is since the run started, @since is since the previous report -
 * the rate is per second either way, whatever interval -v was given. */
void Player::report(double elapsed, double since)
{
	unsigned long decoded = 0, shown = 0, skipped = 0, rate = 0;

	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];

		decoded += ch.decoded;
		shown += ch.shown;
		skipped += ch.skipped;
		rate += ch.shown - ch.shown_mark;
	}

	printf("%5.1fs  %lu decoded, %lu shown (%.1f fps), %lu skipped\n",
	       elapsed, decoded, shown,
	       since > 0.0 ? (double)rate / since : 0.0, skipped);

	/* Whole board, not this process: the decoder, the scale engine and
	 * the display all take memory from CMA and time from the same two
	 * cores, so a per process figure would miss most of the cost. */
	sysstat_report(&sys_, "         ");

	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];
		const unsigned vo_drop = ch.vg != nullptr ?
						 kd_vpss_chn_dropped(ch.vg,
								     CHN_DISPLAY) :
						 0;
		char timing[64] = "";
		char csc[48] = "";
		char ai[32] = "";

		if (ch.scaled != 0)
			snprintf(timing, sizeof(timing), ", put %.2f/%.2f ms",
				 ch.put_total_ms / ch.scaled, ch.put_max_ms);
		if (ch.csc_count != 0)
			snprintf(csc, sizeof(csc), ", 2D %.2f/%.2f ms",
				 ch.csc_total_ms / ch.csc_count, ch.csc_max_ms);
		/*
		 * A leg that drops frames is the point of the demo, not a
		 * fault: it is what a consumer slower than the stream costs,
		 * and the number to watch is that the other legs keep up.
		 */
		if (cfg_.ai)
			snprintf(ai, sizeof(ai), ", AI %u dropped",
				 ch.vg != nullptr ?
					 kd_vpss_chn_dropped(ch.vg, CHN_AI) :
					 0);

		printf("         channel %u: %lu decoded, %lu shown, %lu skipped"
		       ", display %u dropped%s%s%s\n",
		       ch.idx, ch.decoded, ch.shown, ch.skipped, vo_drop, ai,
		       timing, csc);

		if (ai_) {
			AIStats st;

			ai_->get_stats(ch.idx, &st);
			if (st.done != 0)
				printf("                    %s: %llu inferred "
				       "(%.1f/s), %llu too late, %llu in last "
				       "frame, %llu found so far, "
				       "pre %.2f infer %.2f post %.2f ms\n",
				       ai_->task_name(ch.idx).c_str(),
				       (unsigned long long)st.done,
				       (double)st.done / elapsed,
				       (unsigned long long)st.dropped,
				       (unsigned long long)st.boxes,
				       (unsigned long long)st.boxes_total,
				       st.pre_ms / st.done, st.infer_ms / st.done,
				       st.post_ms / st.done);

			/*
			 * The counts say the model ran; these say what it
			 * came back with. In AI leg pixels - the same frame
			 * post() was given - so a box can be checked against
			 * --ai-size by eye.
			 */
			if (cfg_.ai_debug) {
				std::vector<AIBox> boxes;
				uint64_t seq;

				ai_->latest(ch.idx, &boxes, &seq);
				for (size_t i = 0; i < boxes.size(); i++)
					printf("                        "
					       "[%zu] %.0f,%.0f %.0fx%.0f "
					       "score %.2f%s%s\n",
					       i, boxes[i].x, boxes[i].y,
					       boxes[i].w, boxes[i].h,
					       boxes[i].score,
					       boxes[i].text[0] ? "  " : "",
					       boxes[i].text[0] ?
						       boxes[i].text :
						       "");
			}
		}
		ch.shown_mark = ch.shown;
	}
	fflush(stdout);
}

void Player::summary(double elapsed)
{
	unsigned long in = 0, dropped = 0, decoded = 0, shown = 0, skipped = 0;
	unsigned long reconnects = 0;

	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];
		char back[64] = "";
		char legs[160] = "";

		if (ch.src.reconnects() != 0)
			snprintf(back, sizeof(back), ", %lu reconnect%s",
				 ch.src.reconnects(),
				 ch.src.reconnects() == 1 ? "" : "s");
		if (ch.vg != nullptr && ch.scaled != 0) {
			char aidrop[32] = "";

			if (cfg_.ai)
				snprintf(aidrop, sizeof(aidrop),
					 ", AI %u dropped",
					 kd_vpss_chn_dropped(ch.vg, CHN_AI));

			snprintf(legs, sizeof(legs),
				 ", %lu scaled (put %.2f/%.2f ms)%s",
				 ch.scaled, ch.put_total_ms / ch.scaled,
				 ch.put_max_ms, aidrop);
		}

		printf("channel %u (%s): %lu in, %lu more dropped, %lu decoded, "
		       "%lu shown, %lu skipped%s%s%s%s\n",
		       ch.idx, ch.url.c_str(), ch.src.queued_total(),
		       ch.src.dropped(), ch.decoded, ch.shown, ch.skipped, legs,
		       back,
		       ch.stop_reason.empty() ? "" : " - ",
		       ch.stop_reason.c_str());

		in += ch.src.queued_total();
		dropped += ch.src.dropped();
		decoded += ch.decoded;
		shown += ch.shown;
		skipped += ch.skipped;
		reconnects += ch.src.reconnects();
	}

	/*
	 * "in" and "dropped" count two sets that do not overlap: what reached
	 * the decoder, and what was thrown away before it. Everything that
	 * arrived is the two added together, which is why this does not say
	 * "of which".
	 */
	printf("%lu access units in, %lu more thrown away before decoding, "
	       "%lu frames decoded, %lu shown, %lu skipped, %.1fs\n",
	       in, dropped, decoded, shown, skipped, elapsed);
	if (reconnects != 0)
		printf("the link came back %lu time%s without the channels "
		       "being rebuilt\n",
		       reconnects, reconnects == 1 ? "" : "s");

	/* The CPU figure here covers the stretch since the last -v block,
	 * not the whole run; the memory ones are a reading taken now. */
	sysstat_report(&sys_, "");

	if (ai_) {
		uint64_t total = 0;
		double infer = 0;

		for (size_t i = 0; i < chans_.size(); i++) {
			AIStats st;

			ai_->get_stats(chans_[i]->idx, &st);
			total += st.done;
			infer += st.infer_ms;
		}
		/*
		 * One KPU for every channel, so this is the number that says
		 * how much of it is left: the share of the run spent inside
		 * the model, summed over the channels that took turns on it.
		 *
		 * A duty cycle, not a measure of how hard the KPU worked while
		 * it had something to do - a model can hold it for every one of
		 * those milliseconds and still leave most of its multipliers
		 * idle. Wall clock is all there is to measure with: the KPU is
		 * reached through /dev/k230-gnne, whose driver exports no
		 * performance counters.
		 */
		if (total != 0)
			printf("%llu inferences in %.1fs, %.2f ms each, KPU "
			       "busy %.0f%% of the time%s\n",
			       (unsigned long long)total, elapsed,
			       infer / total, infer / 10.0 / elapsed,
			       ai_->zero_copy() ? "" :
						  " (frames copied, not shared)");
	}
	fflush(stdout);
}

/* --------------------------------------------------------------------- */

void Player::teardown()
{
	/*
	 * The inference thread goes first, before anything it shares the
	 * board with is taken apart.
	 *
	 * It keeps submitting work to the KPU for as long as it has frames
	 * queued, and the queues are normally full, so leaving it running
	 * here means it is still feeding the KPU while the decoders, the
	 * scale engine groups and the buffers underneath them are being
	 * destroyed. Measured before this call was added: about one exit in
	 * six wedged, always the same way - the inference thread stuck in an
	 * untimed poll on /dev/k230-gnne waiting for a completion that never
	 * came, and the main thread stuck in drop_channel() waiting for the
	 * inference thread. The run itself was healthy to the last frame
	 * every time, so it is the overlap that does it, not the KPU.
	 */
	if (ai_)
		ai_->stop();

	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];

		ch.src.close();
		close_decoder(ch);
		free_pipeline(ch);
		if (ch.plane != nullptr) {
			display_free_plane(ch.plane);
			ch.plane = nullptr;
		}
	}
	chans_.clear();

	/* The thread is already stopped and every channel dropped, so this
	 * only gives the AI2D device back. */
	ai_.reset();

	/* Before display_exit(), which takes the whole device away. */
	osd_.close();
	osd_on_ = false;

	if (disp_ != nullptr) {
		display_exit(disp_);
		disp_ = nullptr;
	}
}

int Player::run()
{
	if (!setup())
		return 1;

	const double t0 = now_seconds();
	double last_report = t0;
	double next_report = t0 + cfg_.stats_sec;

	sysstat_init(&sys_);

	for (;;) {
		unsigned live = 0;

		for (size_t i = 0; i < chans_.size(); i++) {
			service(*chans_[i]);
			if (chans_[i]->state != Channel::Stopped)
				live++;
		}

		/*
		 * Before present(), which blocks on vsync when it has
		 * anything to show. Drawing first means the boxes and the
		 * picture they belong to reach the screen in the same
		 * refresh.
		 */
		draw_boxes();
		present();

		const double now = now_seconds();

		if (cfg_.verbose && now >= next_report) {
			report(now - t0, now - last_report);
			last_report = now;
			next_report = now + cfg_.stats_sec;
		}

		if (g_stop) {
			printf("interrupted\n");
			break;
		}
		if (live == 0) {
			printf("every stream has stopped\n");
			break;
		}
		if (cfg_.seconds > 0 && now - t0 >= (double)cfg_.seconds)
			break;
	}

	summary(now_seconds() - t0);
	teardown();
	return 0;
}

} /* namespace */

/* --------------------------------------------------------------------- */

void usage(const char *argv0)
{
	printf("Usage: %s [options] <rtsp-url|file>...\n"
	       "\n"
	       "Pull one or more video sources, decode them on the VPU, and fan "
	       "each one out through the scale engine: a display copy scaled "
	       "exactly into its share of the screen, and an AI copy at a small "
	       "size. Up to %u sources, laid out as a grid.\n"
	       "\n"
	       "A source is an rtsp:// URL or the path of an mp4, fragmented "
	       "mp4 or transport stream file. The same source can be given "
	       "several times, which is the easy way to try a four way split "
	       "against one server - or one file.\n"
	       "\n"
	       "  --layout <RxC>     force the grid, e.g. 2x2 (default: the\n"
	       "                     grid that leaves the least black, worked\n"
	       "                     out from the stream count and the screen)\n"
	       "  --fill <0..1>      how much of a picture may be cropped to\n"
	       "                     fill its cell (default 0.35). 0 keeps all\n"
	       "                     of it and leaves black bars, 1 always\n"
	       "                     fills the cell\n"
	       "  --no-ai            drop the AI leg, decode-to-display only\n"
	       "  --ai-model <path>  run this kmodel on the AI leg. Give it\n"
	       "                     once per stream to run a different model\n"
	       "                     on each; the last one named covers the\n"
	       "                     streams left over. Without it the AI leg\n"
	       "                     is a stub that holds frames and nothing\n"
	       "                     else\n"
	       "  --ai-task <name>   which detector runs the models: face,\n"
	       "                     plate, vehicle (yolo, cars and lorries\n"
	       "                     and buses and motorcycles) or object\n"
	       "                     (yolo, all eighty classes). Repeatable\n"
	       "                     and aligned with --ai-model like it:\n"
	       "                     channel i takes entry i, a short list\n"
	       "                     repeats its last entry. Default face\n"
	       "  --ai-class <list>  for vehicle and object: what to look\n"
	       "                     for, comma separated COCO names or\n"
	       "                     indices, e.g. car,bus,person. Overrides\n"
	       "                     what the task would look for by itself\n"
	       "  --ai-reco <path>   the plate recognition kmodel, read on\n"
	       "                     every plate the detectors find. Off by\n"
	       "                     default; plates come out as boxes only\n"
	       "  --ai-size <WxH>    AI leg size (default 640x360). The width\n"
	       "                     must be a multiple of 16, or the frame\n"
	       "                     comes out padded and a model cannot read\n"
	       "                     it\n"
	       "  --ai-thresh <x>    detection threshold (default 0.6)\n"
	       "  --ai-nms <x>       overlap above which two detections are\n"
	       "                     taken for one (default 0.2)\n"
	       "  --ai-font <path>   the font AIBox.text is drawn with\n"
	       "                     (default /root/app/edge_ai_box/\n"
	       "                     plate_font.ttf). A missing file leaves\n"
	       "                     the text undrawn\n"
	       "  --ai-debug         list the latest detections under each -v\n"
	       "                     line, in AI leg pixels\n"
	       "  --no-boxes         find the faces but draw nothing\n"
	       "  --file-rate <x>    for a file source, how fast to play it.\n"
	       "                     1.0 is the speed the file says (default);\n"
	       "                     0 hands pictures over as fast as the\n"
	       "                     hardware takes them, which is the\n"
	       "                     throughput test\n"
	       "  --loop             start a file again when it ends\n"
	       "  -t <seconds>       stop after this long (default: never)\n"
	       "  -v [seconds]       a block of progress every few seconds\n"
	       "                     (default every 5)\n"
	       "  -h, --help         this\n",
	       argv0, kMaxChannels);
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

bool parse_size(const char *s, unsigned *w, unsigned *h)
{
	char *end;
	long a = strtol(s, &end, 10);

	if (end == s || (*end != 'x' && *end != 'X'))
		return false;

	const char *second = end + 1;
	long b = strtol(second, &end, 10);

	if (end == second || *end != '\0')
		return false;
	if (a < 2 || b < 2 || (a & 1) || (b & 1) || a > 8191 || b > 8191)
		return false;

	*w = (unsigned)a;
	*h = (unsigned)b;
	return true;
}

int main(int argc, char **argv)
{
	BoxCfg cfg;

	signal(SIGINT, [](int) { g_stop = 1; });
	signal(SIGTERM, [](int) { g_stop = 1; });

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		const char *next = i + 1 < argc ? argv[i + 1] : nullptr;

		if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
			usage(argv[0]);
			return 0;
		}
		if (strcmp(a, "-v") == 0) {
			cfg.verbose = true;
			/*
			 * An interval may follow, and a source path may follow
			 * just as well, so the next argument is only taken when
			 * it is a number and nothing else.
			 */
			if (next != nullptr) {
				char *end;
				const double v = strtod(next, &end);

				if (end != next && *end == '\0' && v > 0.0) {
					cfg.stats_sec = v;
					i++;
				}
			}
			continue;
		}
		if (strcmp(a, "--no-ai") == 0) {
			cfg.ai = false;
			continue;
		}
		if (strcmp(a, "--no-boxes") == 0) {
			cfg.boxes = false;
			continue;
		}
		if (strcmp(a, "--ai-debug") == 0) {
			cfg.ai_debug = true;
			continue;
		}
		if (strcmp(a, "--loop") == 0) {
			cfg.file.loop = true;
			continue;
		}
		/*
		 * Everything from here on takes a value - so an argument
		 * with nothing after it is one of these run out of line, and
		 * anything else is a URL. The URL is usually the last thing on
		 * the line, which is why this cannot be a plain "no next
		 * argument" test.
		 */
		if (strcmp(a, "--layout") != 0 &&
		    strcmp(a, "--fill") != 0 && strcmp(a, "--ai-size") != 0 &&
		    strcmp(a, "--ai-model") != 0 && strcmp(a, "--ai-task") != 0 &&
		    strcmp(a, "--ai-reco") != 0 &&
		    strcmp(a, "--ai-class") != 0 &&
		    strcmp(a, "--ai-font") != 0 &&
		    strcmp(a, "--ai-thresh") != 0 &&
		    strcmp(a, "--ai-nms") != 0 &&
		    strcmp(a, "--file-rate") != 0 && strcmp(a, "-t") != 0) {
			if (a[0] == '-' && a[1] != '\0')
				goto bad_arg;
			cfg.urls.push_back(a);
			continue;
		}
		if (next == nullptr)
			goto bad_arg;
		if (strcmp(a, "--layout") == 0) {
			if (!parse_layout(next, &cfg.rows, &cfg.cols))
				goto bad_arg;
		} else if (strcmp(a, "--fill") == 0) {
			cfg.fill = atof(next);
			if (cfg.fill < 0.0 || cfg.fill > 1.0)
				goto bad_arg;
		} else if (strcmp(a, "--ai-size") == 0) {
			if (!parse_size(next, &cfg.ai_w, &cfg.ai_h))
				goto bad_arg;
		} else if (strcmp(a, "--ai-task") == 0) {
			if (strcmp(next, "face") != 0 &&
			    strcmp(next, "plate") != 0 &&
			    strcmp(next, "vehicle") != 0 &&
			    strcmp(next, "object") != 0)
				goto bad_arg;
			cfg.ai_tasks.push_back(next);
		} else if (strcmp(a, "--ai-class") == 0) {
			/* A comma separated list of COCO names, or indices
			 * for a model whose classes have no names here. */
			const char *p = next;

			cfg.ai_classes.clear();
			while (*p) {
				const char *comma = strchr(p, ',');
				const size_t len = comma ? (size_t)(comma - p) :
							   strlen(p);
				std::string one(p, len);
				int id;

				if (one.empty())
					goto bad_arg;
				if (one.find_first_not_of("0123456789") ==
				    std::string::npos)
					id = atoi(one.c_str());
				else
					id = ObjectDetection::class_id(
						one.c_str());
				if (id < 0) {
					fprintf(stderr,
						"--ai-class: no class called "
						"'%s'\n",
						one.c_str());
					goto bad_arg;
				}
				cfg.ai_classes.push_back(id);
				p = comma ? comma + 1 : p + len;
			}
			if (cfg.ai_classes.empty())
				goto bad_arg;
		} else if (strcmp(a, "--ai-reco") == 0) {
			cfg.ai_reco = next;
		} else if (strcmp(a, "--ai-font") == 0) {
			cfg.ai_font = next;
		} else if (strcmp(a, "--ai-model") == 0) {
			cfg.ai_models.push_back(next);
		} else if (strcmp(a, "--ai-thresh") == 0) {
			cfg.ai_obj_thresh = (float)atof(next);
		} else if (strcmp(a, "--ai-nms") == 0) {
			cfg.ai_nms_thresh = (float)atof(next);
		} else if (strcmp(a, "--file-rate") == 0) {
			cfg.file.rate = atof(next);
			if (cfg.file.rate < 0.0)
				goto bad_arg;
		} else { /* -t */
			cfg.seconds = atoi(next);
		}
		i++;
		continue;

	bad_arg:
		fprintf(stderr, "%s needs a value it understands\n", a);
		usage(argv[0]);
		return 1;
	}

	if (cfg.urls.empty()) {
		fprintf(stderr, "no stream to play\n");
		usage(argv[0]);
		return 1;
	}
	if (cfg.urls.size() > kMaxChannels) {
		fprintf(stderr,
			"%zu streams asked for; at most %u can be played, "
			"one display layer each\n",
			cfg.urls.size(), kMaxChannels);
		return 1;
	}

	Player player(cfg);

	return player.run();
}
