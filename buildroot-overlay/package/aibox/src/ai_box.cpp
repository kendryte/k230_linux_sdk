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
 * Each channel asks for an AI leg only when it has been given a model to run.
 * Inference runs on one thread for the whole process, because the KPU is one
 * core that takes one model at a time - four channels do not get four times
 * the work done, they take turns. Each channel names its own model, so the
 * four need not be running the same one.
 *
 * What is built is decided by a configuration file the web page writes, not
 * by a command line. That makes the pipeline something that is torn down and
 * rebuilt while the process runs, which is what most of the shape below is
 * for: setup_once() takes the hardware that lasts for the life of the process
 * - the screen, every display layer, the inference thread, the HTTP server -
 * and build_pipeline() makes the channels, so that a configuration that turns
 * out to be nonsense costs a black screen and never the web page that is the
 * only way to put it right.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <vector>

#include <unistd.h>

#include <linux/videodev2.h>

#include "ai/ai_engine.h"
#include "config.h"
#include "osd.h"
#include "osd_font.h"
#include "qr.h"
#include "ai/ai_task_face.h"
#include "ai/ai_task_object.h"
#include "ai/ai_task_person.h"
#include "ai/ai_task_plate.h"
#include "drmbuf.h"
#include "file_source.h"
#include "web/config_api.h"
#include "web/web_console.h"

extern "C" {
#include "csc2d.h"
#include "display.h"
#include "planeblank.h"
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
 * Three of a stream's AI buffers are always spoken for, so the queue waiting
 * for inference is three shorter than this.
 *
 * Seven, for a queue of four, because frames do not arrive evenly. A channel
 * occasionally goes quiet for about a hundred milliseconds and then delivers
 * three frames within four of each other, and a queue of two has nowhere to
 * put the third. Measured at four 720p streams: three frames lost in ten
 * minutes, every one of them to that pattern, and with the inference thread
 * idle at the time - so the backlog a longer queue holds is worked off at
 * once rather than waited through, and the frame behind it comes out about
 * eleven milliseconds later instead of not at all.
 */
const unsigned kAiBuffers = 7;

/* Line width of a detection box, in pixels. */
const unsigned kBoxThick = 2;

/* How often -v prints, unless it was given an interval of its own. */
const double kStatsSecDefault = 5.0;

/* How often the web page's snapshot of what the box is doing is refreshed.
 * The page polls at about this rate, so anything quicker is thrown away. */
const double kStateSec = 1.0;

/* How long the web thread waits for the main loop to finish a rebuild before
 * giving up on it. A rebuild is a second or two; ten is "the main loop is
 * stuck", and answering the browser beats hanging the server thread on it. */
const double kApplyTimeout = 10.0;

/* Lettering sizes. The plate numbers sit on top of a cell and have to fit
 * one; the idle screen has the whole monitor and is read from across a room,
 * so it gets its own face at its own size rather than a shared one that would
 * be wrong for one of the two. */
const unsigned kPlateFontPx = 28;
/* Sized off the screen for the same reason the badge is: a 44 px line of
 * Chinese is twenty characters of a 1080p monitor and two screenfuls of a
 * 480-wide panel. The divisor is the largest that still leaves an address
 * like http://192.168.100.123:8080/config on one line of such a panel; a
 * monitor hits the ceiling and keeps the size it always had. */
const unsigned kIdleFontDiv = 18;
const unsigned kIdleFontMin = 16;
const unsigned kIdleFontMax = 44;
/* The corner badge is read by somebody who has walked up to the monitor, not
 * from across the room, and it shares the screen with the pictures. Sized off
 * the screen so it stays legible on a small panel and stays a corner badge on
 * a large one. */
const unsigned kBadgeFontDiv = 40;
const unsigned kBadgeFontMin = 14;
const unsigned kBadgeFontMax = 24;
/* How wide the QR code should come out. The module count depends on how long
 * the address is, so this is a target that the nearest whole number of pixels
 * per module is picked for, never below two - one pixel a module is past what
 * a phone camera will resolve off a screen. */
const unsigned kQrTargetPx = 80;
/* The idle screen has the whole monitor and is read from where somebody is
 * standing, so its copy of the code is drawn large - but never so large that
 * it crowds the address off a small panel. */
const unsigned kIdleQrDiv = 3;
const unsigned kIdleQrMin = 96;
const unsigned kIdleQrMax = 240;
const unsigned kQrMinScale = 2;
/* Between the QR code and the text, and from the badge to the screen edge. */
const unsigned kBadgeGapPx = 8;
const unsigned kBadgeMarginPx = 16;

/* A size taken from the screen's width and kept inside sane bounds. */
unsigned scale_px(unsigned width, unsigned div, unsigned lo, unsigned hi)
{
	unsigned px = width / div;

	return px < lo ? lo : (px > hi ? hi : px);
}

struct Rect {
	unsigned x = 0, y = 0, w = 0, h = 0;
};

/*
 * What the command line is still for.
 *
 * Everything about the channels now lives in the configuration file, because
 * the browser is what writes it. What is left here are the questions that
 * have to be answered before that file can be found or the page it is edited
 * on can be served, plus the two debugging knobs that belong to a run rather
 * than to a box.
 */
struct RunOpts {
	std::string config_path = kDefaultConfigPath;
	/* 0 leaves the port to the configuration file. An override matters
	 * because a file that names a port nothing can reach would otherwise
	 * be unfixable from the page it locked everyone out of. */
	int web_port = 0;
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
	bool held = false; /* waiting to go on screen, or out for inference */
};

/*
 * One of the screen's layers, taken for the life of the process.
 *
 * Layers used to be taken when a channel needed one and given back when it
 * stopped, which was fine while the channel count was fixed. It is not any
 * more: display_free_plane() only unlinks the layer, so a deleted channel
 * would leave its last picture frozen on top of the re-arranged grid, and
 * every rebuild would leak the properties the next display_get_plane_by_id()
 * read back. So all of them are taken once, handed out by index, and turned
 * off with plane_blank() when a rebuild stops using one.
 */
struct Layer {
	struct display_plane *plane = nullptr;
	uint32_t fourcc = 0;
	bool rgb = false; /* needs the 2D engine on the way in */
	bool lit = false; /* a framebuffer has been committed to it */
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
	/* Where this channel sits in the configuration file, which is not the
	 * same number: a channel that is switched off keeps its place in the
	 * file and takes no grid cell. The page needs the file's numbering and
	 * everything else here needs the pipeline's. */
	unsigned cfg_idx = 0;
	ChanCfg ccfg;
	std::string url;
	MediaSource src;

	/* Whether this channel asked for inference, which is to say whether
	 * its scale group has a second leg at all. */
	bool ai_on = false;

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

	/*
	 * An access unit that has left the queue but that the decoder had no
	 * room for yet. Kept here so that it is offered again rather than
	 * lost - losing one out of the middle breaks every picture after it
	 * until the next keyframe.
	 *
	 * Shared, not held by value, because the same bytes are what a
	 * watching browser is sent: handing the tee this pointer is what lets
	 * the two share one buffer instead of copying the picture out. The
	 * buffer is refilled in place on the next turn whenever nobody took a
	 * reference to it, which is every turn when nobody is watching.
	 */
	std::shared_ptr<AccessUnit> stash;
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
	unsigned long long ai_done_mark = 0; /* the same, for inferences */
	double put_total_ms = 0;
	double put_max_ms = 0;
	/* The 2D engine pass, on an RGB layer only. It is synchronous and sits
	 * in the main loop, so what it costs is what every other channel waits
	 * for too. */
	unsigned long csc_count = 0;
	double csc_total_ms = 0;
	double csc_max_ms = 0;

	/* What the web console was last told, so that it is only told again
	 * when something has actually changed. */
	const char *web_state = nullptr;
	const char *web_codec = nullptr;
	unsigned web_w = 0, web_h = 0;
	/* Frames shown as of the previous /api/state snapshot, so that the
	 * page can be given a rate rather than a running total. Separate from
	 * shown_mark, which belongs to -v and moves on a different clock. */
	unsigned long state_mark = 0;
	double state_fps = 0;
	/* Tracked apart from box_seq: the screen and the browser are drawn
	 * from the same results but neither waits for the other, and the
	 * browser is not there most of the time. */
	uint64_t web_box_seq = 0;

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

class Player : public IConfigTarget
{
    public:
	Player(const BoxCfg &cfg, const RunOpts &opt) : cfg_(cfg), opt_(opt)
	{
	}
	~Player() override
	{
		teardown();
	}

	int run();

	/* ---- IConfigTarget, called on the web server's thread ---- */

	std::string get_config() override;
	bool put_config(const std::string &json,
			std::vector<std::string> *errors) override;
	std::string list_models() override;
	bool config_writable() override;

    private:
	bool setup_once();
	bool grab_layers();
	bool build_pipeline();
	void teardown_pipeline();
	void teardown();

	/** Take whatever the web thread left for us and rebuild on it. */
	void take_command();
	void abort_pending();
	bool apply(const BoxCfg &next);

	void draw_idle();
	void refresh_url();
	void draw_badge();
	unsigned qr_scale(unsigned target_px) const;
	void push_state();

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
	void web_status(Channel &ch);
	void web_boxes(Channel &ch);
	void take_display_frame(Channel &ch);
	void expire_consumers(Channel &ch);
	void drain_reclaim(Channel &ch);
	void present();
	void report(double elapsed, double since);
	void summary(double elapsed);

	bool attach_ai(Channel &ch, unsigned stride, size_t frame_size);
	void draw_boxes();

	BoxCfg cfg_;
	const RunOpts opt_;
	struct display *disp_ = nullptr;
	/* Every layer the screen has, taken at startup and handed out by
	 * index. The box layer is not in here - Osd owns its own. */
	std::vector<Layer> pool_;
	/* The box layer, and the one the idle screen writes its address on.
	 * Always opened, because a box with nothing configured has nothing
	 * else to put on the monitor. */
	Osd osd_;
	/* What AIBox.text gets drawn with, and the larger face the idle
	 * screen uses. Unloaded when the file is missing; text is simply
	 * skipped then. */
	OsdFont font_;
	OsdFont idle_font_;
	OsdFont badge_font_;
	std::vector<uint8_t> text_mask_; /* scratch for one string */
	unsigned tw_ = 0, th_ = 0;
	bool osd_on_ = false;
	/* Whether the box layer has reached the screen yet. With channels
	 * running it rides along with the first picture; with none, nothing
	 * else is committing, so it needs a request of its own - once. */
	bool osd_committed_ = false;
	/* Whether the address is on screen, so that the first channel to
	 * arrive knows to wipe it off. */
	bool idle_drawn_ = false;
	/* What it says, and when it was last looked at: an address can turn
	 * up minutes after the box has started. */
	std::vector<std::string> idle_lines_;
	double idle_at_ = 0.0;
	/*
	 * The address of the configuration page, drawn small in a corner while
	 * channels are running, so that somebody standing in front of a box
	 * that is working can still find out where to change it.
	 *
	 * Text and QR code are rendered once and kept: erasing the canvas wipes
	 * the badge along with the boxes, so this gets painted back several
	 * times a second and rendering it each time would be absurd.
	 */
	std::string url_text_;
	std::vector<uint8_t> url_mask_; /* the text, one alpha byte a pixel */
	unsigned url_w_ = 0, url_h_ = 0;
	std::vector<uint8_t> url_qr_; /* one byte a module, row-major */
	unsigned url_qr_n_ = 0; /* modules on a side, 0 for no code */
	double url_at_ = 0.0; /* when the address was last looked up */
	bool badge_drawn_ = false;
	/* Set when something other than draw_boxes() erased the canvas, so that
	 * the boxes are put back without waiting for the next inference. */
	bool boxes_dirty_ = false;
	/* The one inference thread, shared by every channel and kept across
	 * rebuilds: channels are added to and dropped from it, and the KPU is
	 * never left being fed while the pipeline under it is taken apart. */
	std::unique_ptr<AIEngine> ai_;
	/* The browser side: the only way to configure the box, so it is
	 * started before the pipeline and outlives every rebuild. */
	std::unique_ptr<WebConsole> web_;
	std::vector<std::unique_ptr<Channel> > chans_;
	unsigned rows_ = 0, cols_ = 0;
	/* Looked up once, here, and handed to every csc2d_open(): probing
	 * opens video nodes, and the camera driver tears its pipeline down
	 * when one of its own is closed. */
	char csc_dev_[64] = { 0 };
	bool have_csc_dev_ = false;
	/* CPU and memory, sampled once per -v block. Needs a previous
	 * sample to report a percentage, so it is primed in run(). */
	struct sysstat sys_ = {};
	/* A second reading for the web page, which asks on its own clock.
	 * One struct cannot serve both: each sample moves the baseline, so
	 * sharing it would have the two halving each other's window. */
	struct sysstat web_sys_ = {};
	double state_at_ = 0; /* when the last snapshot was built */
	/* Whether the configuration file can be written, so the page can grey
	 * out its save button. Probed once and then kept up to date from what
	 * saving actually does, rather than re-probed on every snapshot: that
	 * would mean creating and deleting a file on the card once a second
	 * for the life of the box. Atomic because the web thread reads it. */
	std::atomic<bool> writable_{ false };

	/*
	 * The configuration the web thread left for the main loop, and the
	 * answer going back.
	 *
	 * The scale engine, the decoders and DRM belong to the main loop
	 * alone, so the web thread gets no further than this: it validates, it
	 * saves, it leaves the document here, and it waits. @pending_ is null
	 * whenever there is nothing to do.
	 */
	std::mutex cmd_lock_;
	std::condition_variable cmd_cv_;
	std::unique_ptr<BoxCfg> pending_;
	bool pending_done_ = false;
	bool pending_ok_ = false;
	/*
	 * Which request the answer belongs to. A save that times out leaves
	 * the main loop still working on it, and without this the next save
	 * would be handed the previous one's verdict the moment that finished
	 * - told it had been applied when what had been applied was the
	 * document before it.
	 */
	unsigned long cmd_seq_ = 0;
	unsigned long cmd_done_seq_ = 0;
};

/* --------------------------------------------------------------------- */

/*
 * Everything that lasts as long as the process does.
 *
 * None of this is touched by a rebuild, and that is the whole point: a
 * configuration that cannot be built has to leave the screen, the layers and
 * above all the web server exactly where they were, because the web server is
 * the only way anyone has of putting it right.
 */
bool Player::setup_once()
{
	writable_.store(::config_writable(opt_.config_path.c_str()));

	/* The one card there is: the display controller is the only driver
	 * on this board that registers a DRM device. */
	disp_ = display_init(0);
	if (disp_ == nullptr) {
		fprintf(stderr, "cannot open /dev/dri/card0\n");
		return false;
	}
	printf("screen is %ux%u\n", disp_->width, disp_->height);

	if (!grab_layers())
		return false;

	if (!cfg_.ai_font.empty()) {
		const unsigned badge_px = scale_px(disp_->width, kBadgeFontDiv,
						   kBadgeFontMin,
						   kBadgeFontMax);
		const unsigned idle_px = scale_px(disp_->width, kIdleFontDiv,
						  kIdleFontMin, kIdleFontMax);

		font_.load(cfg_.ai_font.c_str(), kPlateFontPx);
		badge_font_.load(cfg_.ai_font.c_str(), badge_px);
		if (!idle_font_.load(cfg_.ai_font.c_str(), idle_px))
			printf("font %s missing or unreadable: plate numbers "
			       "and the address on screen will have no "
			       "lettering\n",
			       cfg_.ai_font.c_str());
	}

	/* The thread is started after the channels are built, here and after
	 * every rebuild. */
	ai_.reset(new AIEngine());

	/*
	 * Before the pipeline, and whatever the pipeline turns out to be. A
	 * box with no channels is the normal state of one that has just been
	 * unpacked, and the page is how it stops being that.
	 */
	web_.reset(new WebConsole(cfg_.web_port));
	web_->set_config_target(this);
	if (!web_->start()) {
		fprintf(stderr,
			"the web page cannot be served, so there is no way to "
			"configure this box - stopping\n");
		return false;
	}

	return true;
}

/*
 * Take every layer the screen has, once.
 *
 * Order decides what ends up on top of what: the mixer has no zpos property,
 * so the stacking is fixed at higher layer number over lower. The boxes and
 * the idle screen have to be above every picture, so the highest-numbered RGB
 * layer is set aside for them before the pictures are given the rest. Doing
 * it the other way round - which is what taking "the first free RGB layer"
 * used to do - put the boxes underneath the video on a box showing one
 * stream.
 */
bool Player::grab_layers()
{
	std::vector<struct display_plane *> probe;
	std::vector<uint32_t> rgb_ids;
	struct display_plane *p;
	uint32_t osd_id = 0;

	while (pool_.size() < kMaxChannels &&
	       (p = display_get_plane_by_id(disp_, DRM_FORMAT_NV12, 0)) !=
		       nullptr) {
		Layer l;

		l.plane = p;
		l.fourcc = DRM_FORMAT_NV12;
		l.rgb = false;
		pool_.push_back(l);
	}

	/*
	 * Which RGB layers exist is asked before any of them is kept, because
	 * the one to set aside is the highest-numbered and that is not known
	 * until they have all been seen.
	 */
	while ((p = display_get_plane_by_id(disp_, DRM_FORMAT_ARGB8888, 0)) !=
	       nullptr) {
		probe.push_back(p);
		rgb_ids.push_back(p->plane_id);
	}
	for (size_t i = 0; i < probe.size(); i++)
		display_free_plane(probe[i]);

	if (rgb_ids.empty()) {
		fprintf(stderr, "the screen has no RGB layer, so there is "
				"nowhere to draw the boxes\n");
	} else {
		std::sort(rgb_ids.begin(), rgb_ids.end());
		osd_id = rgb_ids.back();
		rgb_ids.pop_back();
	}

	for (size_t i = 0; i < rgb_ids.size() && pool_.size() < kMaxChannels;
	     i++) {
		Layer l;

		/* By id and not "the next free one": the one set aside must
		 * not be handed out by accident. */
		l.plane = display_get_plane_by_id(disp_, kCscDrm, rgb_ids[i]);
		if (l.plane == nullptr)
			continue;
		l.fourcc = kCscDrm;
		l.rgb = true;
		pool_.push_back(l);
	}

	if (pool_.empty()) {
		fprintf(stderr, "the screen has no layer that can show a "
				"picture\n");
		return false;
	}

	if (osd_id != 0)
		osd_on_ = osd_.open(disp_, disp_->width, disp_->height, osd_id);
	if (!osd_on_)
		fprintf(stderr, "carrying on without boxes on screen\n");

	printf("%zu layer(s) for pictures:", pool_.size());
	for (size_t i = 0; i < pool_.size(); i++)
		printf(" %u%s", pool_[i].plane->plane_id,
		       pool_[i].rgb ? "(RGB)" : "");
	if (osd_on_)
		printf(", layer %u on top for the boxes", osd_.plane_id());
	printf("\n");

	return true;
}

/*
 * Build the channels the configuration asks for.
 *
 * Nothing in here is fatal to the process. A channel that cannot be built is
 * stopped with a reason the page shows, and zero channels is a perfectly good
 * state - it is what a box that has never been configured runs in, and the
 * screen says so.
 */
bool Player::build_pipeline()
{
	const unsigned n = cfg_.live_channels();

	rows_ = 0;
	cols_ = 0;

	if (n == 0) {
		const std::vector<std::string> urls =
			web_ ? web_->urls() : std::vector<std::string>();

		/* The page to add one on, spelled out: the line above it says
		 * where the box is, this one says where to go. */
		if (urls.empty())
			printf("no channels configured\n");
		for (size_t i = 0; i < urls.size(); i++)
			printf("no channels configured - open %sconfig to add "
			       "one\n",
			       urls[i].c_str());
		if (web_)
			web_->set_channels(0);
		idle_at_ = now_seconds();
		draw_idle();
		fflush(stdout);
		return true;
	}

	if (cfg_.rows != 0 && cfg_.cols != 0) {
		rows_ = cfg_.rows;
		cols_ = cfg_.cols;
	} else {
		choose_grid(n, disp_->width, disp_->height, cfg_.fill, &rows_,
			    &cols_);
	}

	/* Validation has already turned both of these away, so reaching them
	 * means the screen is smaller than anyone expected. */
	if (rows_ * cols_ < n || disp_->width / cols_ < 16 ||
	    disp_->height / rows_ < 16) {
		fprintf(stderr, "a %ux%u grid cannot hold %u channels on a "
				"%ux%u screen\n",
			rows_, cols_, n, disp_->width, disp_->height);
		return false;
	}

	for (unsigned i = 0; i < cfg_.channels.size(); i++) {
		const ChanCfg &cc = cfg_.channels[i];

		if (!cc.enabled)
			continue;

		std::unique_ptr<Channel> ch(new Channel());
		const unsigned slot = (unsigned)chans_.size();
		const unsigned col = slot % cols_;
		const unsigned row = slot / cols_;

		ch->idx = slot;
		ch->cfg_idx = i;
		ch->ccfg = cc;
		ch->url = cc.url;
		ch->ai_on = !cc.task.empty();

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

	printf("%u channel(s) in a %ux%u grid, cells of about %ux%u\n", n, rows_,
	       cols_, chans_[0]->cell.w, chans_[0]->cell.h);

	if (!assign_sinks())
		return false;

	/*
	 * Only the channels that landed on an RGB layer need the 2D engine, so
	 * a board without the node is only a problem for those - and it is
	 * their problem, not the whole box's: three channels on the video
	 * layers have no reason to go down with them.
	 */
	for (size_t i = 0; i < chans_.size(); i++) {
		if (!chans_[i]->rgb_sink || have_csc_dev_)
			continue;
		if (v4l2node_find("nonai-2d", 0, csc_dev_, sizeof(csc_dev_)) !=
		    0) {
			stop_channel(*chans_[i],
				     "there is no 2D engine node, so this "
				     "channel has no way onto an RGB layer");
			continue;
		}
		have_csc_dev_ = true;
	}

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

		printf("channel %u: %s%s%s", ch.idx, ch.url.c_str(),
		       ch.ccfg.name.empty() ? "" : " - ", ch.ccfg.name.c_str());
		if (ch.ai_on)
			printf(", %s on %ux%u RGB888P", ch.ccfg.task.c_str(),
			       cfg_.ai_w, cfg_.ai_h);
		printf("\n");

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

			printf("channel %u: %s, %s", ch.idx, f->format_name(),
			       len);
			if (cfg_.file.rate <= 0.0)
				printf(", played as fast as the hardware takes it");
			else if (cfg_.file.rate != 1.0)
				printf(", played at %.2gx", cfg_.file.rate);
			if (cfg_.file.loop)
				printf(", looping");
			printf("\n");
		}

		ch.started = now_seconds();
	}

	/*
	 * Last, so that no browser can ask to watch a channel before there is
	 * one. The count is the pipeline's, not the file's: a channel that is
	 * switched off has nothing to watch.
	 */
	if (web_)
		web_->set_channels((unsigned)chans_.size());

	/* The address was on the box layer while there was nothing else to
	 * put there. */
	if (idle_drawn_ && osd_on_) {
		osd_.begin();
		idle_drawn_ = false;
		badge_drawn_ = false;
	}

	fflush(stdout);
	return true;
}

/*
 * Hand out the layers taken at startup, cheapest first.
 *
 * The video layers take the scale engine's NV12 straight; the RGB layers cost
 * a pass of the 2D engine on the way, so they are used up last. pool_ is
 * already in that order.
 */
bool Player::assign_sinks()
{
	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];

		if (i >= pool_.size()) {
			stop_channel(ch, "there is no layer left of any kind");
			continue;
		}

		ch.plane = pool_[i].plane;
		ch.plane_fourcc = pool_[i].fourcc;
		ch.rgb_sink = pool_[i].rgb;

		/* Marked here and not when the first frame is committed:
		 * blanking a layer that never got one costs an atomic commit
		 * and nothing else, where missing one that did leaves a dead
		 * channel's last frame on the screen. */
		pool_[i].lit = true;

		/* The mode has to go into the request once per commit, and
		 * present() decides which layer carries it. */
		ch.plane->first = true;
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

	if (ch.ai_on) {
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
 * Which model a channel runs is the channel's own business: it is what the
 * configuration said for that channel and nothing else. The engine is told the
 * size rather than asked - the scale engine has already been configured for it
 * a few lines above, and the model is checked against it when it is built.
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

	const std::string model = ch.ccfg.model;
	const std::string task = ch.ccfg.task;
	const std::string reco = ch.ccfg.reco;
	const unsigned w = cfg_.ai_w, h = cfg_.ai_h;
	const float obj = ch.ccfg.thresh, nms = ch.ccfg.nms;

	if (task != "face" && task != "plate" && task != "vehicle" &&
	    task != "object" && task != "person") {
		fprintf(stderr, "channel %u: unknown task '%s' (face, plate, "
				"vehicle, object or person)\n",
			ch.idx, task.c_str());
		return false;
	}

	/*
	 * A class list given for the channel wins; otherwise "vehicle" is the
	 * road classes and "object" is the whole class list, which an empty
	 * vector asks the detector for.
	 */
	std::vector<int> classes = ch.ccfg.classes;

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
				      if (task == "person")
					      return std::unique_ptr<AITask>(
						      new PersonTask(model.c_str(),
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
			/*
			 * A viewer that was handed the last one is still
			 * holding it, so that buffer cannot be written again;
			 * one nobody took is refilled where it lies, keeping
			 * its capacity. Only this thread can ever add an
			 * owner, and only after this test, so a count of one
			 * here stays one.
			 */
			if (!ch.stash || ch.stash.use_count() > 1)
				ch.stash = std::make_shared<AccessUnit>();

			if (!ch.src.pop(*ch.stash))
				return;
			ch.stashed = true;

			/*
			 * The browser gets these bytes, not a re-encode of the
			 * picture they become: the decoder alone is most of
			 * what the video hardware can do, and there is nothing
			 * left over for an encoder.
			 *
			 * Here rather than after send_stream, because an
			 * access unit the decoder had no room for comes round
			 * this loop again and would be sent twice.
			 */
			if (web_ && web_->wanted(ch.idx))
				web_->publish(ch.idx, ch.stash);
		}

		int ret = kd_dec_send_stream(ch.dec, ch.stash->data.data(),
					     ch.stash->data.size(),
					     (int64_t)ch.stash->ts,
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
 * Give back the AI leg's frames once the inference thread has finished with
 * them.
 *
 * A frame not given back is a buffer the scale engine does not have, and it
 * refuses a frame whole rather than per leg, so an AI leg that leaks buffers
 * stops the display leg too.
 */
void Player::expire_consumers(Channel &ch)
{
	unsigned slot;

	if (ch.vg == nullptr || !ch.ai_on || !ai_)
		return;

	/*
	 * The inference thread never touches libvpss, so giving a frame back
	 * is the main thread's half of the exchange. Every slot offered comes
	 * back here exactly once, whether a model ran on it or a newer frame
	 * pushed it out of the mailbox.
	 */
	while (ai_->reclaim(ch.idx, &slot)) {
		if (slot >= ch.ai.size() || !ch.ai[slot].held)
			continue;
		kd_vpss_release_chn_frame(ch.vg, CHN_AI, &ch.ai_frames[slot]);
		ch.ai[slot].held = false;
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

/*
 * Tell the web console how a channel is doing.
 *
 * Pushed from here rather than read out of Channel by the signaling thread:
 * the channel belongs to the main loop, and a second thread picking fields
 * out of it while it is being rebuilt is how that sort of thing goes wrong.
 */
void Player::web_status(Channel &ch)
{
	static const char *const kNames[] = { "connecting", "probing",
					      "running", "stopped" };
	const char *state = kNames[ch.state];
	const char *codec = nullptr;

	switch (ch.src.codec()) {
	case IOnVideoData::VideoTypeH264:
		codec = "h264";
		break;
	case IOnVideoData::VideoTypeH265:
		codec = "h265";
		break;
	default:
		break;
	}

	if (state == ch.web_state && codec == ch.web_codec &&
	    ch.stream_w == ch.web_w && ch.stream_h == ch.web_h)
		return;

	ch.web_state = state;
	ch.web_codec = codec;
	ch.web_w = ch.stream_w;
	ch.web_h = ch.stream_h;
	web_->update(ch.idx, state, codec, ch.stream_w, ch.stream_h);
}

/*
 * Send a channel's detections to whoever is watching it in a browser.
 *
 * What the browser is playing is the camera's own bitstream, so what it has
 * on screen is the whole decoded picture - not the crop the local display
 * took, and not the grid cell it went into. The AI leg is also the whole
 * picture, scaled, with no crop, so the way across is a divide and nothing
 * else: a box at x in a frame ai_w wide is at x/ai_w of the way across
 * whatever size the browser happens to be showing.
 *
 * Nothing is sent unless someone is watching, and then only when the model
 * has said something new - not once per turn of the main loop.
 *
 * The timestamp goes with them. Inference runs behind the picture and skips
 * frames, so a result that arrives now does not describe what the browser is
 * showing now; @pts says which picture it does describe, and the page puts
 * the boxes on that one. It is the access unit's own timestamp, the same
 * number the bitstream was sent with, which is what makes the two comparable
 * at the far end.
 */
void Player::web_boxes(Channel &ch)
{
	std::vector<AIBox> boxes;
	std::vector<OverlayBox> out;
	uint64_t seq;
	int64_t pts;

	if (!ch.ai_on || !ai_ || !web_->wanted(ch.idx))
		return;

	ai_->latest(ch.idx, &boxes, &seq, &pts);
	if (seq == ch.web_box_seq)
		return;
	ch.web_box_seq = seq;

	const float fx = 1.0f / (float)cfg_.ai_w;
	const float fy = 1.0f / (float)cfg_.ai_h;

	out.reserve(boxes.size());
	for (size_t i = 0; i < boxes.size(); i++) {
		const AIBox &k = boxes[i];
		OverlayBox b;

		b.x = k.x * fx;
		b.y = k.y * fy;
		b.w = k.w * fx;
		b.h = k.h * fy;
		b.score = k.score;
		b.cls = k.cls;
		b.nkps = k.nkps;
		/* The whole array, not the @nkps that are in use: the unused
		 * tail is zero either way, and a constant bound is one less
		 * thing for the optimiser to get wrong. */
		for (unsigned p = 0; p + 1 < 10; p += 2) {
			b.kps[p] = k.kps[p] * fx;
			b.kps[p + 1] = k.kps[p + 1] * fy;
		}
		/* Borrowed, and only until publish_boxes() returns. */
		b.text = k.text[0] ? k.text : nullptr;
		out.push_back(b);
	}
	web_->publish_boxes(ch.idx, seq, pts, out);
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

				if (ch.ai_on && (mask & (1u << CHN_AI))) {
					kd_vpss_frame g;

					if (kd_vpss_get_chn_frame(ch.vg, CHN_AI,
								  &g) ==
					    KD_VPSS_OK) {
						ch.ai_frames[g.index] = g;
						ch.ai[g.index].held = true;
						/* Comes back through
						 * expire_consumers(), inferred
						 * or dropped. The timestamp
						 * rides along so the result can
						 * be matched to the picture it
						 * came from; libvpss carries it
						 * over from put_frame()
						 * unchanged. */
						ai_->offer(ch.idx, g.index,
							   g.pts);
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
	/* The local display draws whatever is newest on whatever is on
	 * screen; only the web overlay has to put a result on the picture it
	 * belongs to, so the timestamp is read and dropped here. */
	int64_t pts;
	bool anything_new = false;

	if (!osd_on_ || !cfg_.boxes || !ai_)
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

		if (!ch.ai_on)
			continue;
		ai_->latest(ch.idx, &boxes, &seq, &pts);
		if (seq != ch.box_seq) {
			ch.box_seq = seq;
			anything_new = true;
		}
	}
	if (!anything_new && !boxes_dirty_)
		return;
	boxes_dirty_ = false;

	osd_.begin();
	/* The badge was on the canvas too. */
	badge_drawn_ = false;

	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];

		if (!ch.ai_on || ch.state != Channel::Running)
			continue;
		if (ch.geo.crop.w == 0 || ch.geo.crop.h == 0)
			continue;

		ai_->latest(ch.idx, &boxes, &seq, &pts);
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
		/*
		 * No picture to ride along with, so the box layer has to be
		 * committed on its own. That is the only way anything appears
		 * on a box with no channels, where the layer is carrying the
		 * address of the configuration page and there will never be a
		 * picture to wait for.
		 */
		if (osd_on_ && !osd_committed_) {
			osd_.attach_once();
			if (display_commit(disp_) == 0) {
				display_wait_vsync(disp_);
				osd_committed_ = true;
			}
		}

		/*
		 * Nothing new anywhere. Give the decoders a moment rather
		 * than spinning on them - and a longer one when there are no
		 * decoders at all, since the only thing the loop can still
		 * find is a configuration from the web thread, and ten
		 * milliseconds on the front of a rebuild that takes a second
		 * is nothing.
		 */
		usleep(chans_.empty() ? 10000 : 2000);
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
		if (ch.ai_on)
			snprintf(ai, sizeof(ai), ", AI %u dropped",
				 ch.vg != nullptr ?
					 kd_vpss_chn_dropped(ch.vg, CHN_AI) :
					 0);

		printf("         channel %u: %lu decoded, %lu shown, %lu skipped"
		       ", display %u dropped%s%s%s\n",
		       ch.idx, ch.decoded, ch.shown, ch.skipped, vo_drop, ai,
		       timing, csc);

		if (ai_ && ch.ai_on) {
			AIStats st;

			ai_->get_stats(ch.idx, &st);
			/* Over the interval, like the frame rate on the first
			 * line. A channel added from the page starts its own
			 * clock, so dividing the total by the run would read
			 * low for as long as the box stays up. */
			if (st.done != 0)
				printf("                    %s: %llu inferred "
				       "(%.1f/s), %llu too late, %llu in last "
				       "frame, %llu found so far, "
				       "pre %.2f infer %.2f post %.2f ms\n",
				       ai_->task_name(ch.idx).c_str(),
				       (unsigned long long)st.done,
				       since > 0.0 ? (double)(st.done -
							      ch.ai_done_mark) /
							     since :
						     0.0,
				       (unsigned long long)st.dropped,
				       (unsigned long long)st.boxes,
				       (unsigned long long)st.boxes_total,
				       st.pre_ms / st.done, st.infer_ms / st.done,
				       st.post_ms / st.done);

			/*
			 * The counts say the model ran; these say what it
			 * came back with. In AI leg pixels - the same frame
			 * post() was given - so a box can be checked against
			 * the configured AI size by eye.
			 */
			if (cfg_.ai_debug) {
				std::vector<AIBox> boxes;
				uint64_t seq;
				int64_t pts;

				ai_->latest(ch.idx, &boxes, &seq, &pts);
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
			ch.ai_done_mark = st.done;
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

			if (ch.ai_on)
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

			if (!chans_[i]->ai_on)
				continue;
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

/*
 * Take the channels apart and leave everything else standing.
 *
 * This runs between two configurations, so what it must not touch is what the
 * next one is going to need: the screen, the layers, the inference thread and
 * the web server all outlive it. Only the per channel half comes down.
 */
void Player::teardown_pipeline()
{
	/*
	 * The viewers go first. They hold access units of their own, but
	 * publish() reads ch.idx and the tee is the only thing standing
	 * between a browser and a channel being freed - and the channel
	 * numbers are about to mean something else anyway.
	 */
	if (web_) {
		web_->drop_viewers();
		web_->set_channels(0);
	}

	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];

		ch.src.close();
		close_decoder(ch);
		/* Gives the channel back to the inference thread as well; the
		 * thread itself keeps running. */
		free_pipeline(ch);
		ch.plane = nullptr;
	}
	chans_.clear();

	/*
	 * A layer nothing is going to write to again has to be told so.
	 * display_free_plane() only unlinks it, which would leave the last
	 * frame of a deleted channel frozen on screen for as long as the box
	 * is up.
	 */
	for (size_t i = 0; i < pool_.size(); i++) {
		if (!pool_[i].lit)
			continue;
		if (plane_blank(disp_->fd, pool_[i].plane->plane_id) != 0)
			fprintf(stderr, "layer %u would not turn off\n",
				pool_[i].plane->plane_id);
		pool_[i].lit = false;
	}

	/* Wipes the boxes and the badge with them: the cells they were drawn
	 * in are gone. */
	if (osd_on_)
		osd_.begin();
	idle_drawn_ = false;
	badge_drawn_ = false;
}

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

	teardown_pipeline();
	web_.reset();

	/* The thread is already stopped and every channel dropped, so this
	 * only gives the AI2D device back. */
	ai_.reset();

	/* Held for the life of the process, so this is the one place they go
	 * back. */
	for (size_t i = 0; i < pool_.size(); i++)
		display_free_plane(pool_[i].plane);
	pool_.clear();

	/* Before display_exit(), which takes the whole device away. */
	osd_.close();
	osd_on_ = false;

	if (disp_ != nullptr) {
		display_exit(disp_);
		disp_ = nullptr;
	}
}

/* --------------------------------------------------------------------- */

/*
 * Work out what the screen should be saying, and render it if that changed.
 *
 * An address is not something the box necessarily has at the moment it starts:
 * a lease takes a few seconds, a cable gets plugged in later, and a dongle
 * gets pulled out. So this is asked once a second for as long as the box runs,
 * and does nothing at all on the answers in between.
 */
void Player::refresh_url()
{
	std::string want;

	if (now_seconds() - url_at_ < 1.0)
		return;
	url_at_ = now_seconds();

	if (web_) {
		const std::vector<std::string> urls = web_->urls();

		/* The configuration page, not the front one: somebody reading
		 * this off a monitor is here to add a channel. One less click,
		 * one less page. */
		if (!urls.empty())
			want = urls[0] + "config";
	}

	if (want == url_text_)
		return;

	url_text_ = want;
	url_mask_.clear();
	url_w_ = url_h_ = 0;
	url_qr_n_ = 0;

	if (!url_text_.empty()) {
		if (badge_font_.ready())
			badge_font_.render(url_text_.c_str(), url_mask_, &url_w_,
					   &url_h_);
		url_qr_.resize(QR_MAX_SIZE * QR_MAX_SIZE);
		url_qr_n_ = qr_encode(url_text_.c_str(), url_qr_.data());
	}

	/* What is on the canvas was drawn for the old address, and the new one
	 * is a different width. Clear it and let both halves put themselves
	 * back - the boxes without waiting for the next inference, which they
	 * otherwise would. */
	if (osd_on_) {
		osd_.begin();
		badge_drawn_ = false;
		boxes_dirty_ = true;
		idle_drawn_ = false;
	}
}

/* Pixels per module, for a code that comes out near @target_px across. */
unsigned Player::qr_scale(unsigned target_px) const
{
	const unsigned side = url_qr_n_ + 2 * kQrQuiet;
	unsigned scale;

	if (url_qr_n_ == 0)
		return 0;

	scale = (target_px + side / 2) / side;
	return scale < kQrMinScale ? kQrMinScale : scale;
}

/*
 * The same address, small, in the bottom left corner, while channels are
 * running.
 *
 * Drawn after draw_boxes() rather than inside it because the two have
 * different reasons to repaint: the boxes follow the inference and the badge
 * follows nothing at all. What they share is the canvas, so every erase costs
 * the badge a repaint - a few thousand pixels, several times a second, against
 * a screen the display reads sixty times a second anyway.
 */
void Player::draw_badge()
{
	const int margin = (int)kBadgeMarginPx;
	const unsigned scale = cfg_.osd_qr ? qr_scale(kQrTargetPx) : 0;
	const int qr_side = (int)((url_qr_n_ + 2 * kQrQuiet) * scale);
	int block_h, x, y;

	if (!osd_on_ || badge_drawn_)
		return;
	/* The idle screen has the whole monitor and writes the same address
	 * across the middle of it; a corner copy would just be a second one. */
	if (cfg_.osd_url != OsdUrlAlways || chans_.empty())
		return;
	if (url_text_.empty())
		return;

	block_h = (int)url_h_ > qr_side ? (int)url_h_ : qr_side;
	x = margin;
	y = (int)disp_->height - margin - block_h;

	if (qr_side > 0) {
		osd_.qr_blit(x, y + (block_h - qr_side) / 2, url_qr_.data(),
			     url_qr_n_, scale, kOsdBlack, kOsdWhite);
		x += qr_side + (int)kBadgeGapPx;
	}

	if (url_w_ != 0 && url_h_ != 0) {
		const int ty = y + (block_h - (int)url_h_) / 2;

		/* Over a picture rather than over black, so the lettering
		 * carries its own shadow: green on a pale wall is nearly
		 * nothing, green with a dark edge is readable on anything. */
		osd_.mask(x + 1, ty + 1, url_mask_.data(), url_w_, url_h_,
			  kOsdBlack);
		osd_.mask(x, ty, url_mask_.data(), url_w_, url_h_, kOsdGreen);
	}

	badge_drawn_ = true;
}

/*
 * Put the address of the configuration page on the screen.
 *
 * A box with no channels shows nothing at all otherwise, and the one thing
 * somebody standing in front of the monitor needs is where to go to make it
 * show something. The serial console says the same, but a serial console is
 * not what a box like this is installed with.
 */
void Player::draw_idle()
{
	const unsigned want = scale_px(disp_->width, kIdleQrDiv, kIdleQrMin,
				       kIdleQrMax);
	const unsigned scale = cfg_.osd_qr ? qr_scale(want) : 0;
	const unsigned qr_side = (url_qr_n_ + 2 * kQrQuiet) * scale;
	std::vector<std::string> lines;
	int qy;

	if (!osd_on_ || !idle_font_.ready())
		return;
	/* Told not to put the address on the screen at all. The page is still
	 * there for anybody who already knows where it is. */
	if (cfg_.osd_url == OsdUrlOff)
		return;

	lines.push_back("还没有配置通道");
	if (web_) {
		const std::vector<std::string> urls = web_->urls();

		for (size_t i = 0; i < urls.size(); i++)
			lines.push_back(urls[i] + "config");
	}
	/* Two lines rather than one long one: a break put here is a break in
	 * a sensible place, and center_text() only breaks where it must. */
	if (lines.size() == 1) {
		lines.push_back("本机还没有网络地址");
		lines.push_back("接上网线后这里会显示网址");
	} else
		lines.push_back("或者手机扫下面的码");

	/*
	 * refresh_url() is what notices the address changing; this only draws
	 * when what it would put up is not already up there.
	 */
	if (idle_drawn_ && lines == idle_lines_)
		return;

	osd_.begin();
	badge_drawn_ = false;
	qy = osd_.center_text(idle_font_, lines, kOsdGreen, qr_side);
	if (qy >= 0 && qr_side != 0)
		osd_.qr_blit(((int)disp_->width - (int)qr_side) / 2, qy,
			     url_qr_.data(), url_qr_n_, scale, kOsdBlack,
			     kOsdWhite);
	idle_lines_ = lines;
	idle_drawn_ = true;
}

/*
 * Swap one configuration for another. Main thread only.
 *
 * A rebuild and not a patch: adding a channel changes the size of every cell,
 * so every other channel's display leg has to recompute its crop, reallocate
 * its buffers and re-import them anyway. There is no cheaper path hiding here,
 * only a second one that would be exercised less.
 */
bool Player::apply(const BoxCfg &next)
{
	bool ok;

	/*
	 * The inference thread stops for the swap, for the same reason it
	 * stops before teardown() at exit: while it runs it keeps feeding the
	 * KPU from buffers that belong to the decoders and the scale engine
	 * groups that are about to be destroyed. Letting the two overlap wedges
	 * the thread in an untimed wait on /dev/k230-gnne, and then
	 * drop_channel() waits for a thread that is never coming back - the
	 * main loop, display included, stops with it.
	 *
	 * It costs one inference, about 30 ms, on top of a rebuild that takes
	 * a second anyway.
	 */
	if (ai_)
		ai_->stop();

	teardown_pipeline();

	/* Under the lock only for as long as it takes to swap it: the web
	 * thread reads cfg_ in get_config() whenever a browser asks. */
	{
		std::lock_guard<std::mutex> lock(cmd_lock_);

		cfg_ = next;
	}

	ok = build_pipeline();

	/* After the channels are back: the thread has nothing to do until they
	 * are, and a channel added while it scans costs nothing either way. */
	if (ai_)
		ai_->start();

	return ok;
}

/*
 * Pick up a configuration the web thread left, if there is one.
 *
 * Called once per turn of the main loop. The web thread is blocked in
 * put_config() the whole time this runs, which is what makes it safe to touch
 * cfg_ here.
 */
void Player::take_command()
{
	std::unique_ptr<BoxCfg> next;
	unsigned long seq;

	{
		std::lock_guard<std::mutex> lock(cmd_lock_);

		if (!pending_)
			return;
		next = std::move(pending_);
		seq = cmd_seq_;
	}

	const bool ok = apply(*next);

	{
		std::lock_guard<std::mutex> lock(cmd_lock_);

		pending_ok_ = ok;
		pending_done_ = true;
		cmd_done_seq_ = seq;
	}
	cmd_cv_.notify_all();
}

/*
 * Release whoever is waiting on a rebuild that is never going to happen.
 *
 * Only on the way out. The server thread is joined during teardown, and it
 * cannot be joined while it is sitting in put_config() - without this, a
 * Ctrl-C that lands between a save arriving and the loop picking it up would
 * hold the process open until that wait timed out.
 */
void Player::abort_pending()
{
	{
		std::lock_guard<std::mutex> lock(cmd_lock_);

		pending_.reset();
		pending_ok_ = false;
		pending_done_ = true;
		cmd_done_seq_ = cmd_seq_;
	}
	cmd_cv_.notify_all();
}

int Player::run()
{
	if (!setup_once())
		return 1;

	if (!build_pipeline())
		fprintf(stderr, "the saved configuration could not be built; "
				"open the web page and correct it\n");
	ai_->start();

	const double t0 = now_seconds();
	double last_report = t0;
	double next_report = t0 + opt_.stats_sec;

	sysstat_init(&sys_);
	sysstat_init(&web_sys_);

	for (;;) {
		take_command();

		for (size_t i = 0; i < chans_.size(); i++) {
			service(*chans_[i]);
			web_status(*chans_[i]);
			web_boxes(*chans_[i]);
		}

		/* The address is on the screen either way, in the middle of an
		 * idle box or in the corner of a busy one, and it can change
		 * under both. Looked at once a second. */
		refresh_url();
		if (chans_.empty() && now_seconds() - idle_at_ >= 1.0) {
			idle_at_ = now_seconds();
			draw_idle();
		}

		/*
		 * Before present(), which blocks on vsync when it has
		 * anything to show. Drawing first means the boxes and the
		 * picture they belong to reach the screen in the same
		 * refresh.
		 */
		draw_boxes();
		draw_badge();
		present();

		const double now = now_seconds();

		if (now - state_at_ >= kStateSec) {
			push_state();
			state_at_ = now;
		}

		if (opt_.verbose && now >= next_report) {
			report(now - t0, now - last_report);
			last_report = now;
			next_report = now + opt_.stats_sec;
		}

		/*
		 * Every channel being stopped is not a reason to leave any
		 * more: with the channels coming from a web page, no channels
		 * is the state a box ships in and a bad URL is something the
		 * user is about to fix. Only a signal or -t ends the process.
		 */
		if (g_stop) {
			printf("interrupted\n");
			break;
		}
		if (opt_.seconds > 0 && now - t0 >= (double)opt_.seconds)
			break;
	}

	/* Before teardown(), which joins the server thread. */
	abort_pending();

	summary(now_seconds() - t0);
	teardown();
	return 0;
}

/* --------------------------------------------------------------------- */
/* What the web page asks for. The first four run on the HTTP thread.    */

std::string Player::get_config()
{
	/* The main thread swaps cfg_ in apply(); it holds the lock for the
	 * assignment alone, so this never waits on a rebuild. */
	std::lock_guard<std::mutex> lock(cmd_lock_);

	return config_to_json(cfg_);
}

bool Player::put_config(const std::string &json, std::vector<std::string> *errors)
{
	std::unique_ptr<BoxCfg> next(new BoxCfg());
	std::string err;

	if (!config_parse(json.c_str(), (int)json.size(), next.get(), errors))
		return false;

	/*
	 * Saved before it is applied, not after. A configuration that is
	 * valid but turns out not to build - a camera that is off, a model
	 * file that has been deleted - is still what the user asked for, and
	 * losing it on restart would be worse than showing them a channel
	 * that says why it is not running.
	 */
	if (!config_save(opt_.config_path.c_str(), *next, &err)) {
		writable_.store(false);
		errors->push_back(err);
		return false;
	}
	/* A card that was read-only at startup and has since been remounted
	 * is a real case, and this is where it shows. */
	writable_.store(true);

	{
		std::unique_lock<std::mutex> lock(cmd_lock_);
		const unsigned long mine = ++cmd_seq_;

		pending_.reset(new BoxCfg(*next));
		pending_done_ = false;
		pending_ok_ = false;

		/*
		 * Waiting, rather than answering straight away, is what lets
		 * the page say "saved and running" instead of "saved, go and
		 * look". A rebuild is a second or two; the timeout is only
		 * there so that a main loop stuck somewhere cannot hold an
		 * HTTP connection open for ever.
		 */
		if (!cmd_cv_.wait_for(lock,
				      std::chrono::milliseconds(
					      (int)(kApplyTimeout * 1e3)),
				      [this, mine] {
					      return pending_done_ &&
						     cmd_done_seq_ == mine;
				      })) {
			errors->push_back("配置已保存，但管线在 10 秒内没有建起来");
			return false;
		}

		if (!pending_ok_) {
			errors->push_back(
				"配置已保存，但这一版建不起来，请检查后重试");
			return false;
		}
	}

	return true;
}

/* A bare JSON array of paths: what the page offers instead of a text box. */
std::string Player::list_models()
{
	const std::vector<std::string> found = config_scan_models();
	std::string out = "[";

	for (size_t i = 0; i < found.size(); i++) {
		/* A path with a quote or a backslash in it would break the
		 * whole document, and with it the page's model list. Nobody
		 * names a kmodel that way, so dropping it beats escaping it.
		 */
		if (found[i].find_first_of("\"\\") != std::string::npos)
			continue;
		if (out.size() > 1)
			out += ",";
		out += "\"" + found[i] + "\"";
	}
	out += "]";
	return out;
}

bool Player::config_writable()
{
	return writable_.load();
}

/*
 * The running state, pushed to the web console once a second.
 *
 * One entry per channel in the configuration file and in the file's order,
 * including the switched-off ones, because that is the order the page has on
 * screen and it indexes this by row.
 */
void Player::push_state()
{
	struct sysstat_sample s;
	std::string out;
	char buf[256];
	unsigned slot = 0;
	const double now = now_seconds();

	if (!web_)
		return;

	sysstat_read(&web_sys_, &s);

	out = "{\"channels\":[";
	for (size_t i = 0; i < cfg_.channels.size(); i++) {
		if (i != 0)
			out += ",";

		if (!cfg_.channels[i].enabled) {
			out += "{\"state\":\"disabled\",\"text\":\"已停用\"}";
			continue;
		}

		if (slot >= chans_.size()) {
			/* Enabled but never built: the grid ran out of layers. */
			out += "{\"state\":\"stopped\",\"text\":\"没有图层\"}";
			slot++;
			continue;
		}

		Channel &ch = *chans_[slot++];
		static const char *const kNames[] = { "connecting", "probing",
						      "running", "stopped" };

		/* Frames per second over the gap between two of these, which
		 * is why the mark lives on the channel and not here. */
		if (now > state_at_ && state_at_ != 0.0)
			ch.state_fps = (double)(ch.shown - ch.state_mark) /
				       (now - state_at_);
		ch.state_mark = ch.shown;

		snprintf(buf, sizeof(buf),
			 "{\"state\":\"%s\",\"width\":%u,\"height\":%u,"
			 "\"fps\":%.1f",
			 kNames[ch.state], ch.stream_w, ch.stream_h,
			 ch.state_fps);
		out += buf;

		if (ch.state == Channel::Stopped && !ch.stop_reason.empty()) {
			out += ",\"text\":\"";
			for (size_t c = 0; c < ch.stop_reason.size(); c++) {
				const char k = ch.stop_reason[c];

				if (k == '"' || k == '\\')
					out += '\\';
				out += k;
			}
			out += "\"";
		}
		out += "}";
	}
	out += "]";

	snprintf(buf, sizeof(buf),
		 ",\"cpu\":%.0f,\"mem_avail_mb\":%llu,\"cma_free_mb\":%llu,"
		 "\"cma_total_mb\":%llu,\"viewers\":%u,\"writable\":%s}",
		 s.cpu_pct, (unsigned long long)(s.mem_avail_kb / 1024),
		 s.cma_valid ? (unsigned long long)(s.cma_free_kb / 1024) : 0ull,
		 s.cma_valid ? (unsigned long long)(s.cma_total_kb / 1024) : 0ull,
		 web_->viewers(), config_writable() ? "true" : "false");
	out += buf;

	web_->set_state(std::move(out));
}

} /* namespace */

/* --------------------------------------------------------------------- */

void usage(const char *argv0)
{
	printf("Usage: %s [--config <path>] [--web-port <n>] [-v [seconds]] "
	       "[-t <seconds>]\n"
	       "\n"
	       "Pull video sources, decode them on the VPU, and fan each one "
	       "out through the scale engine: a display copy scaled exactly "
	       "into its share of the screen, and an AI copy at a small size. "
	       "Up to %u sources, laid out as a grid.\n"
	       "\n"
	       "Which sources, which models and how they are laid out is not "
	       "set here - it is set on the box's own web page, and kept in a "
	       "configuration file the page writes. A box that has never been "
	       "configured starts with no channels and puts the address of "
	       "that page on the screen and on this console.\n"
	       "\n"
	       "  --config <path>    where the configuration is kept\n"
	       "                     (default %s)\n"
	       "  --web-port <n>     what the web page listens on. Overrides\n"
	       "                     what the configuration file says, for a\n"
	       "                     box whose saved port cannot be reached\n"
	       "  -t <seconds>       stop after this long (default: never)\n"
	       "  -v [seconds]       a block of progress every few seconds\n"
	       "                     (default every 5)\n"
	       "  -h, --help         this\n",
	       argv0, kMaxChannels, kDefaultConfigPath);
}

int main(int argc, char **argv)
{
	RunOpts opt;
	BoxCfg cfg;
	std::string err;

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
			opt.verbose = true;
			/* An interval may follow, so the next argument is
			 * taken only when it is a number and nothing else. */
			if (next != nullptr) {
				char *end;
				const double v = strtod(next, &end);

				if (end != next && *end == '\0' && v > 0.0) {
					opt.stats_sec = v;
					i++;
				}
			}
			continue;
		}
		if (next == nullptr)
			goto bad_arg;
		if (strcmp(a, "--config") == 0) {
			opt.config_path = next;
		} else if (strcmp(a, "--web-port") == 0) {
			opt.web_port = atoi(next);
			if (opt.web_port < 1 || opt.web_port > 65535)
				goto bad_arg;
		} else if (strcmp(a, "-t") == 0) {
			opt.seconds = atoi(next);
		} else {
			goto bad_arg;
		}
		i++;
		continue;

	bad_arg:
		fprintf(stderr, "%s needs a value it understands\n", a);
		usage(argv[0]);
		return 1;
	}

	/*
	 * A file that is not there is not an error: it is what the first
	 * start looks like, and the defaults are a box with no channels. A
	 * file that is there but unreadable is reported and then treated the
	 * same way, because refusing to start would take away the only means
	 * of replacing it.
	 */
	if (!config_load(opt.config_path.c_str(), &cfg, &err)) {
		fprintf(stderr, "config: %s\n", err.c_str());
		cfg = BoxCfg();
	}
	if (opt.web_port != 0)
		cfg.web_port = opt.web_port;

	printf("config: %s (%u channel%s)%s\n", opt.config_path.c_str(),
	       cfg.live_channels(), cfg.live_channels() == 1 ? "" : "s",
	       config_writable(opt.config_path.c_str()) ?
		       "" :
		       " - read only, what the page saves will be lost on the "
		       "next boot");

	Player player(cfg, opt);

	return player.run();
}
