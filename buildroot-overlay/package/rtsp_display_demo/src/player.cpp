/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "player.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>

#include <linux/videodev2.h>
#include <unistd.h>

#include "csc2d.h"
#include "display.h"
#include "drmbuf.h"
#include "rtsp_source.h"
#include "v4l2node.h"
#include "vcodec.h"

namespace
{

/*
 * Pairs, not formats. See the comment on struct CscFormat.
 *
 * r/g/b are where the display layer will read each colour from, worked out
 * from the DRM name: DRM_FORMAT_BGR888 puts R in the first byte,
 * DRM_FORMAT_RGB888 and DRM_FORMAT_ARGB8888 put B there.
 */
const CscFormat kFormats[] = {
	/* 24 bit is the default: a quarter less data to move across memory
	 * that has no cache, and no alpha channel to get wrong. */
	{ "rgb", V4L2_PIX_FMT_RGB24, DRM_FORMAT_BGR888, 3, 0, 1, 2, -1,
	  "R,G,B" },
	{ "bgr", V4L2_PIX_FMT_BGR24, DRM_FORMAT_RGB888, 3, 2, 1, 0, -1,
	  "B,G,R" },
	/* The only 32 bit pairing there is: ARGB8888 is the one four byte
	 * format the OSD planes take, and B,G,R,A in memory is what it reads,
	 * which V4L2 spells ABGR32. The engine's other order, ARGB32, would
	 * need DRM_FORMAT_BGRA8888 and the planes do not offer it. */
	{ "abgr", V4L2_PIX_FMT_ABGR32, DRM_FORMAT_ARGB8888, 4, 2, 1, 0, 3,
	  "B,G,R,A" },
};

volatile sig_atomic_t g_stop;

double now_seconds()
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

unsigned floor16(unsigned v)
{
	return v & ~15u;
}

unsigned round16(double v)
{
	unsigned u = v > 0.0 ? (unsigned)(v + 8.0) : 0u;

	u &= ~15u;
	return u != 0 ? u : 16;
}

unsigned even(unsigned v)
{
	return v & ~1u;
}

int clamp255(int v)
{
	if (v < 0)
		return 0;
	if (v > 255)
		return 255;
	return v;
}

/* How long a channel is given to say what codec it carries before it is
 * written off. Long enough for a server that is slow to answer, short enough
 * that a wrong URL does not hold the screen black. */
const double kConnectTimeout = 15.0;

const unsigned kMaxChannels = 6;
const unsigned kRgbBuffers = 3;

struct Rect {
	unsigned x = 0, y = 0, w = 0, h = 0;
};

/*
 * Everything about where one channel's picture comes from and goes.
 *
 * Three sizes, not one, because the decoder, the framebuffer and the screen
 * each see a different rectangle: the decoder shrinks the stream to dec_w x
 * dec_h keeping its shape, the framebuffer describes only @crop of that, and
 * @crop is what lands on screen at @pic. Nothing resamples in between - the
 * display controller on this chip has no scaler at all - so the crop is free
 * and the decoder's scaler is the only one that runs.
 */
struct Layout {
	unsigned dec_w = 0, dec_h = 0;
	Rect crop;
	Rect pic;
};

struct Slot {
	struct drmbuf plane[2] = {};
	unsigned nplanes = 0;
	struct display_buffer *fb = nullptr; /* video layer channels only */
};

struct RgbSlot {
	struct drmbuf buf = {};
	struct display_buffer *fb = nullptr;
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
	RtspSource src;

	Rect cell; /* the share of the screen this channel gets */
	Layout geo; /* how the picture is made to fill it */
	unsigned stream_w = 0, stream_h = 0;

	struct display_plane *plane = nullptr;
	bool rgb_sink = false;
	uint32_t plane_fourcc = 0;

	kd_dec *dec = nullptr;
	kd_bufgroup *grp = nullptr;
	kd_dec_frameinfo info = {};
	std::vector<Slot> slots;
	std::vector<kd_frame> held;
	std::vector<bool> held_valid;

	struct csc2d *csc = nullptr;
	std::vector<RgbSlot> rgb;

	State state = Connecting;
	double started = 0;
	bool colour_checked = false;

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

	int pending = -1; /* ready to go on screen */
	int onscreen = -1; /* being scanned out now */

	unsigned long decoded = 0;
	unsigned long shown = 0;
	unsigned long skipped = 0;
	unsigned long shown_mark = 0; /* for the per second rate */

	std::string stop_reason;
};

/* --------------------------------------------------------------------- */

/*
 * Centre a decoded frame of @dec_w x @dec_h in @cell: whatever is larger than
 * the cell is cropped off, whatever is smaller leaves black around it.
 *
 * The crop starts on an even line and a multiple of 16 across, so that the
 * chroma still lines up with the luma and every line of the window begins as
 * aligned as the decoder left it.
 */
void place_in_cell(unsigned dec_w, unsigned dec_h, const Rect &cell, Layout *out)
{
	unsigned vis_w = even(dec_w < cell.w ? dec_w : cell.w);
	unsigned vis_h = even(dec_h < cell.h ? dec_h : cell.h);

	if (vis_w == 0)
		vis_w = 2;
	if (vis_h == 0)
		vis_h = 2;

	out->dec_w = dec_w;
	out->dec_h = dec_h;

	out->crop.x = floor16((dec_w - vis_w) / 2);
	out->crop.y = even((dec_h - vis_h) / 2);
	out->crop.w = vis_w;
	out->crop.h = vis_h;

	out->pic.x = cell.x + (cell.w - vis_w) / 2;
	out->pic.y = cell.y + (cell.h - vis_h) / 2;
	out->pic.w = vis_w;
	out->pic.h = vis_h;
}

/*
 * The whole geometry of one channel, from the stream's size and the cell it
 * was given.
 *
 * The scale is uniform, so nothing is ever stretched, and never above 1:1,
 * because the decoder's scaler only shrinks. What is left is the choice
 * between "as large as fits inside the cell", which leaves black, and "large
 * enough to cover it", which runs off the edges: @fill says how much of one
 * side may run off before it is better to live with the black. 0 keeps the
 * whole picture and the old letterbox; 1 always fills the cell.
 */
void layout_cell(unsigned src_w, unsigned src_h, const Rect &cell, double fill,
		 Layout *out)
{
	if (src_w == 0 || src_h == 0 || cell.w == 0 || cell.h == 0) {
		place_in_cell(cell.w, cell.h, cell, out);
		return;
	}

	if (fill < 0.0)
		fill = 0.0;
	/* 0.95 rather than 1.0 only to keep the divide below off zero. The
	 * result is the same: both ask for more scale than @covers, and that
	 * is where it lands either way. */
	if (fill > 0.95)
		fill = 0.95;

	const double sx = (double)cell.w / (double)src_w;
	const double sy = (double)cell.h / (double)src_h;
	const double fits = sx < sy ? sx : sy;
	const double covers = sx < sy ? sy : sx;

	double s = fits / (1.0 - fill);

	if (s > covers)
		s = covers;
	if (s > 1.0)
		s = 1.0;

	place_in_cell(round16((double)src_w * s), round16((double)src_h * s),
		      cell, out);
}

/*
 * The grid that puts the most picture on the screen.
 *
 * Which shape of cell is best depends on the shape of the streams and not one
 * of them has connected yet, so this asks the question for an ordinary 16:9
 * source; every landscape source gives the same answer. The screen is what
 * really decides, and on a panel that is taller than it is wide the obvious
 * 2x2 is the worst of the choices for four streams - its cells are upright and
 * the videos are not.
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
				    ((double)lay.dec_w * lay.dec_h);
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
	explicit Player(const PlayerCfg &cfg) : cfg_(cfg)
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
	bool open_decoder(Channel &ch, unsigned scale_w, unsigned scale_h,
			  bool probing);
	void close_decoder(Channel &ch);
	void recentre_pic(Channel &ch);
	bool build_buffers(Channel &ch);
	bool build_buffers_once(Channel &ch);
	bool reattach_buffers(Channel &ch);
	void release_slots(std::vector<Slot> &slots, std::vector<RgbSlot> &rgb,
			   struct csc2d *csc);
	void free_buffers(Channel &ch);

	void service(Channel &ch);
	void feed(Channel &ch);
	void stop_channel(Channel &ch, const std::string &why);
	void note_link(Channel &ch);
	void release_slot(Channel &ch, int slot);

	void present();
	void report(double elapsed);
	void summary(double elapsed);

	void colour_check(Channel &ch, unsigned slot, unsigned rgb_index);

	PlayerCfg cfg_;
	struct display *disp_ = nullptr;
	std::vector<std::unique_ptr<Channel> > chans_;
	const CscFormat *fmt_ = nullptr;
	char csc_dev_[64] = { 0 };
	bool have_csc_dev_ = false;
	unsigned rows_ = 1, cols_ = 1;
};

/* --------------------------------------------------------------------- */

bool Player::setup()
{
	unsigned n = (unsigned)cfg_.urls.size();

	fmt_ = cfg_.csc != nullptr ? cfg_.csc : &kFormats[0];

	disp_ = display_init(cfg_.drm_index);
	if (disp_ == nullptr) {
		fprintf(stderr, "cannot open /dev/dri/card%u\n", cfg_.drm_index);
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
		 * Rounding the size instead would leave a band of screen that
		 * no channel owns.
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

	if (!assign_sinks())
		return false;

	/*
	 * Probe the 2D node once, here. Opening video nodes to find out what
	 * they are is not harmless on this board - closing a camera node
	 * tears its ISP pipeline down - so discovery reads sysfs instead, and
	 * happens in one place.
	 */
	for (size_t i = 0; i < chans_.size(); i++) {
		if (!chans_[i]->rgb_sink)
			continue;
		if (v4l2node_find("nonai-2d", 0, csc_dev_, sizeof(csc_dev_)) !=
		    0) {
			fprintf(stderr,
				"no 2D engine node found, so nothing can "
				"convert NV12 for the RGB layers. Load the "
				"nonai2d driver, or pass --no-csc and play at "
				"most three streams.\n");
			return false;
		}
		have_csc_dev_ = true;
		break;
	}

	unsigned live = 0;

	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];

		if (ch.state == Channel::Stopped)
			continue;
		if (!ch.src.open(ch.url)) {
			stop_channel(ch, "the URL could not be opened");
			continue;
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

bool Player::assign_sinks()
{
	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];
		struct display_plane *p;
		uint32_t want = i < cfg_.plane_ids.size() ? cfg_.plane_ids[i] : 0;

		/* NV12 first: it is what the decoder makes, so those channels
		 * reach the screen without anything in between. */
		p = display_get_plane_by_id(disp_, DRM_FORMAT_NV12, want);
		if (p != nullptr) {
			ch.plane = p;
			ch.plane_fourcc = DRM_FORMAT_NV12;
			ch.rgb_sink = false;
			continue;
		}

		if (!cfg_.allow_csc) {
			stop_channel(ch,
				     want != 0 ?
					     "that layer does not take NV12 and "
					     "--no-csc rules out the 2D engine" :
					     "there is no video layer left and "
					     "--no-csc rules out the 2D engine");
			continue;
		}

		p = display_get_plane_by_id(disp_, fmt_->drm, want);
		if (p == nullptr) {
			stop_channel(ch,
				     want != 0 ?
					     "the layer asked for is taken or "
					     "takes neither NV12 nor RGB" :
					     "there is no layer left of any kind");
			continue;
		}
		ch.plane = p;
		ch.plane_fourcc = fmt_->drm;
		ch.rgb_sink = true;
	}

	return true;
}

/* --------------------------------------------------------------------- */

/* Put the picture back in the middle of its cell at whatever size the decoder
 * settled on, which is not always the size it was asked for. */
void Player::recentre_pic(Channel &ch)
{
	if (ch.info.width == ch.geo.dec_w && ch.info.height == ch.geo.dec_h)
		return;

	place_in_cell(ch.info.width, ch.info.height, ch.cell, &ch.geo);
}

bool Player::open_decoder(Channel &ch, unsigned scale_w, unsigned scale_h,
			  bool probing)
{
	kd_dec_cfg cfg;
	int ret;

	kd_dec_cfg_default(&cfg);
	cfg.codec = ch.src.codec() == IOnVideoData::VideoTypeH265 ?
			    KD_CODEC_H265 :
			    KD_CODEC_H264;
	cfg.pixfmt = KD_PIXFMT_NV12;
	cfg.width = probing ? 0 : ch.stream_w;
	cfg.height = probing ? 0 : ch.stream_h;
	cfg.scale_width = probing ? 0 : scale_w;
	cfg.scale_height = probing ? 0 : scale_h;
	/*
	 * 0 means the library does not allocate the output itself, which is
	 * what makes the DRM buffers usable directly and what makes
	 * KD_ERR_SRC_CHANGE arrive.
	 */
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

		recentre_pic(ch);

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
	kd_dec_destroy(ch.dec);
	ch.dec = nullptr;
	if (ch.grp != nullptr) {
		kd_bufgroup_destroy(ch.grp);
		ch.grp = nullptr;
	}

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
 * Build the frames, or leave nothing behind.
 *
 * Half an allocation is of no use to anybody, and every caller of this treats
 * a failure as fatal to the channel - so without the unwind the DRM buffers
 * that did get made would sit there until the process exits.
 */
bool Player::build_buffers(Channel &ch)
{
	if (build_buffers_once(ch))
		return true;

	free_buffers(ch);
	if (ch.grp != nullptr) {
		kd_bufgroup_destroy(ch.grp);
		ch.grp = nullptr;
	}

	return false;
}

bool Player::build_buffers_once(Channel &ch)
{
	const unsigned count = ch.info.min_buffers + 2;
	const unsigned stride = ch.info.plane_stride[0] != 0 ?
					ch.info.plane_stride[0] :
					ch.info.stride;
	int ret;

	/*
	 * NV12 as two planes is what this driver reports and what everything
	 * downstream is built around: one dmabuf each, which is the only
	 * layout the 2D engine will take, and which DRM is happy to stitch
	 * back into one framebuffer. A single-plane report would mean guessing
	 * where the chroma starts, and a wrong guess shows a green picture
	 * without anybody saying why - so it stops here instead.
	 */
	if (ch.info.nplanes != 2) {
		fprintf(stderr,
			"channel %u: the decoder reports NV12 in %u plane(s) "
			"and this expects 2\n",
			ch.idx, ch.info.nplanes);
		return false;
	}

	ch.slots.resize(count);
	ch.held.resize(count);
	ch.held_valid.assign(count, false);

	ret = kd_bufgroup_create_external(&ch.grp, count);
	if (ret != KD_OK) {
		fprintf(stderr, "channel %u: no buffer group: %s\n", ch.idx,
			kd_strerror(ret));
		return false;
	}

	for (unsigned i = 0; i < count; i++) {
		Slot &s = ch.slots[i];
		int fds[2];
		size_t sizes[2];

		s.nplanes = ch.info.nplanes;

		/*
		 * Asked for as a stride wide and 8 bits per pixel, so DRM's
		 * pitch comes back equal to the decoder's. Height is the
		 * plane's own byte count divided by that, which covers the
		 * chroma plane and any slack the driver wants.
		 */
		for (unsigned p = 0; p < s.nplanes; p++) {
			const size_t want = ch.info.plane_size[p];
			const unsigned lines =
				(unsigned)((want + stride - 1) / stride);

			if (drmbuf_alloc(disp_->fd, stride, lines,
					 &s.plane[p]) != 0) {
				fprintf(stderr,
					"channel %u: DRM would not give %zu "
					"bytes for plane %u\n",
					ch.idx, want, p);
				return false;
			}
			fds[p] = s.plane[p].fd;
			sizes[p] = s.plane[p].size;
		}

		ret = kd_bufgroup_commit_planes(ch.grp, i, fds, sizes,
						s.nplanes);
		if (ret != KD_OK) {
			fprintf(stderr,
				"channel %u: the decoder would not take frame "
				"%u: %s\n",
				ch.idx, i, kd_strerror(ret));
			return false;
		}

		if (!ch.rgb_sink) {
			/*
			 * The framebuffer describes only the part of the frame
			 * that is on screen. Everything outside it is decoded
			 * and never read - which is how a cell gets filled
			 * without a scaler anywhere but in the decoder.
			 */
			s.fb = display_import_buffer_window(
				ch.plane, fds, s.nplanes, ch.geo.crop.x,
				ch.geo.crop.y, ch.geo.crop.w, ch.geo.crop.h,
				ch.geo.dec_h, stride);
			if (s.fb == nullptr) {
				fprintf(stderr,
					"channel %u: DRM would not show frame "
					"%u\n",
					ch.idx, i);
				return false;
			}
		}
	}

	ret = kd_dec_attach_output(ch.dec, ch.grp);
	if (ret != KD_OK) {
		fprintf(stderr, "channel %u: attaching the frames failed: %s\n",
			ch.idx, kd_strerror(ret));
		return false;
	}

	if (!ch.rgb_sink) {
		printf("channel %u: video layer %u, %ux%u decoded, %ux%u of it "
		       "on screen at (%u,%u), %u frames\n",
		       ch.idx, ch.plane->plane_id, ch.geo.dec_w, ch.geo.dec_h,
		       ch.geo.pic.w, ch.geo.pic.h, ch.geo.pic.x, ch.geo.pic.y,
		       count);
		return true;
	}

	/* --- the 2D engine path --------------------------------------- */

	ch.csc = csc2d_open(csc_dev_, stride, ch.geo.dec_h, fmt_->v4l2, count,
			    kRgbBuffers);
	if (ch.csc == nullptr)
		return false;

	const unsigned dst_bpl = csc2d_dst_bytesperline(ch.csc);

	for (unsigned i = 0; i < count; i++) {
		Slot &s = ch.slots[i];
		int fds[2] = { s.plane[0].fd, s.plane[1].fd };
		size_t sizes[2] = { s.plane[0].size, s.plane[1].size };

		if (csc2d_bind_src(ch.csc, i, fds, sizes, 2) != 0)
			return false;
	}

	ch.rgb.resize(kRgbBuffers);
	for (unsigned i = 0; i < kRgbBuffers; i++) {
		RgbSlot &r = ch.rgb[i];

		if (drmbuf_alloc(disp_->fd, dst_bpl, ch.geo.dec_h, &r.buf) != 0)
			return false;

		/*
		 * The engine has no stride, so it always writes dst_bpl bytes
		 * per line. If DRM were to align its own allocation to
		 * something else, every line would start in the wrong place
		 * and the picture would lean over - without anybody saying so.
		 */
		if (r.buf.pitch != dst_bpl) {
			fprintf(stderr,
				"channel %u: DRM gave a line of %u bytes but "
				"the 2D engine always writes %u, so the "
				"picture would shear\n",
				ch.idx, r.buf.pitch, dst_bpl);
			return false;
		}

		if (csc2d_bind_dst(ch.csc, i, r.buf.fd, r.buf.size) != 0)
			return false;

		r.fb = display_import_buffer_window(ch.plane, &r.buf.fd, 1,
						   ch.geo.crop.x,
						   ch.geo.crop.y,
						   ch.geo.crop.w,
						   ch.geo.crop.h,
						   ch.geo.dec_h, dst_bpl);
		if (r.fb == nullptr) {
			fprintf(stderr,
				"channel %u: DRM would not show the converted "
				"frame %u\n",
				ch.idx, i);
			return false;
		}
	}

	if (csc2d_start(ch.csc) != 0)
		return false;

	printf("channel %u: RGB layer %u via the 2D engine on %s as %s "
	       "(%s in memory), %ux%u decoded, %ux%u of it on screen at "
	       "(%u,%u), %u frames\n",
	       ch.idx, ch.plane->plane_id, csc2d_dev(ch.csc), fmt_->name,
	       fmt_->wrote, ch.geo.dec_w, ch.geo.dec_h, ch.geo.pic.w,
	       ch.geo.pic.h, ch.geo.pic.x, ch.geo.pic.y, count);
	return true;
}

/*
 * The stream was not the size the hint said. Build frames for what it really
 * is and put those on the decoder instead.
 *
 * The old frames are only released after the new group has replaced them: the
 * decoder is still holding them until then, and closing their dmabuf fds any
 * earlier would pull memory out from under it.
 */
bool Player::reattach_buffers(Channel &ch)
{
	std::vector<Slot> old_slots;
	std::vector<RgbSlot> old_rgb;
	struct csc2d *old_csc = ch.csc;
	kd_bufgroup *old_grp = ch.grp;
	bool ok;

	if (kd_dec_get_frameinfo(ch.dec, &ch.info) != KD_OK) {
		fprintf(stderr,
			"channel %u: the decoder would not describe its "
			"frames\n",
			ch.idx);
		return false;
	}

	printf("channel %u: the stream is really %ux%u, replacing its frames\n",
	       ch.idx, ch.info.width, ch.info.height);

	recentre_pic(ch);

	old_slots.swap(ch.slots);
	old_rgb.swap(ch.rgb);
	ch.csc = nullptr;
	ch.grp = nullptr;
	ch.held.clear();
	ch.held_valid.clear();
	ch.pending = -1;
	ch.onscreen = -1;

	ok = build_buffers(ch);

	release_slots(old_slots, old_rgb, old_csc);
	if (old_grp != nullptr)
		kd_bufgroup_destroy(old_grp);

	return ok;
}

void Player::release_slots(std::vector<Slot> &slots, std::vector<RgbSlot> &rgb,
			   struct csc2d *csc)
{
	for (size_t i = 0; i < rgb.size(); i++) {
		if (rgb[i].fb != nullptr)
			display_free_buffer(rgb[i].fb);
		drmbuf_free(disp_->fd, &rgb[i].buf);
	}
	rgb.clear();

	if (csc != nullptr)
		csc2d_close(csc);

	for (size_t i = 0; i < slots.size(); i++) {
		Slot &s = slots[i];

		if (s.fb != nullptr)
			display_free_buffer(s.fb);
		for (unsigned p = 0; p < s.nplanes; p++)
			drmbuf_free(disp_->fd, &s.plane[p]);
	}
	slots.clear();
}

void Player::free_buffers(Channel &ch)
{
	release_slots(ch.slots, ch.rgb, ch.csc);
	ch.csc = nullptr;
	ch.held.clear();
	ch.held_valid.clear();
	ch.pending = -1;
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

void Player::release_slot(Channel &ch, int slot)
{
	if (slot < 0 || ch.rgb_sink)
		return;
	if (!ch.held_valid[slot])
		return;

	kd_dec_release_frame(ch.dec, &ch.held[slot]);
	ch.held_valid[slot] = false;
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
		       "reopening it - the picture will hold until it is "
		       "back\n",
		       ch.idx);
		/* Whatever was held back for the decoder belongs to the
		 * sequence that just ended. */
		ch.stashed = false;
		return;
	}

	printf("channel %u: the stream is back after %.1fs (%lu drop%s so "
	       "far)\n",
	       ch.idx, now_seconds() - ch.link_down_at, ch.src.reconnects(),
	       ch.src.reconnects() == 1 ? "" : "s");
}

void Player::service(Channel &ch)
{
	if (ch.state != Channel::Stopped)
		note_link(ch);

	switch (ch.state) {
	case Channel::Connecting: {
		if (ch.src.ended()) {
			stop_channel(ch, "the client gave up reopening the stream");
			return;
		}
		if (ch.src.codec() == IOnVideoData::VideoTypeInvalid) {
			if (now_seconds() - ch.started > kConnectTimeout)
				stop_channel(ch,
					     "the server never said what it "
					     "was sending");
			return;
		}

		unsigned w = 0;
		unsigned h = 0;

		ch.src.hinted_size(&w, &h);
		if (w != 0 && h != 0) {
			/*
			 * The size came out of the stream's own parameter set,
			 * so the decoder can be built at the right scale right
			 * away - no throwaway decoder, no waiting for a second
			 * keyframe, and the frames go on its queue before it
			 * starts.
			 */
			ch.stream_w = w;
			ch.stream_h = h;
			layout_cell(w, h, ch.cell, cfg_.fill, &ch.geo);
			printf("channel %u: stream is %ux%u (read from its "
			       "parameter set), scaling to %ux%u\n",
			       ch.idx, w, h, ch.geo.dec_w, ch.geo.dec_h);
			if (!open_decoder(ch, ch.geo.dec_w, ch.geo.dec_h,
					  false)) {
				stop_channel(ch, "the decoder could not be "
						 "built");
				return;
			}
			ch.state = Channel::Running;
			fflush(stdout);
			return;
		}

		if (ch.src.depth() == 0)
			return;

		printf("channel %u: the parameter set could not be read, so "
		       "the size has to be learnt by decoding once. This "
		       "takes a group of pictures.\n",
		       ch.idx);
		if (!open_decoder(ch, 0, 0, true)) {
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
				stop_channel(ch, "the decoder would not say "
						 "what size the stream is");
				return;
			}
			ch.stream_w = info.width;
			ch.stream_h = info.height;
			layout_cell(info.width, info.height, ch.cell, cfg_.fill,
				    &ch.geo);
			printf("channel %u: stream is %ux%u, rebuilding the "
			       "decoder to scale it to %ux%u. This takes one "
			       "group of pictures.\n",
			       ch.idx, info.width, info.height, ch.geo.dec_w,
			       ch.geo.dec_h);

			close_decoder(ch);
			ch.src.resync();
			ch.stashed = false;

			if (!open_decoder(ch, ch.geo.dec_w, ch.geo.dec_h,
					  false)) {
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
			stop_channel(ch, "the client gave up reopening the stream");
		return;
	}

	case Channel::Running: {
		feed(ch);
		if (ch.state == Channel::Stopped)
			return;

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

			if (!ch.rgb_sink) {
				/*
				 * The frame stays the decoder's until it has
				 * been replaced on screen - the display
				 * controller is reading it straight out of
				 * this memory.
				 */
				ch.held[f.index] = f;
				ch.held_valid[f.index] = true;

				if (ch.pending >= 0 &&
				    ch.pending != (int)f.index) {
					/* Decoded faster than the screen
					 * flips; the older picture goes. */
					release_slot(ch, ch.pending);
					ch.skipped++;
				}
				ch.pending = (int)f.index;
				continue;
			}

			/* Pick a destination that is neither on screen nor
			 * already waiting to go there. */
			int dst = -1;

			for (unsigned i = 0; i < kRgbBuffers; i++) {
				if ((int)i == ch.onscreen ||
				    (int)i == ch.pending)
					continue;
				dst = (int)i;
				break;
			}
			if (dst < 0) {
				kd_dec_release_frame(ch.dec, &f);
				ch.skipped++;
				continue;
			}

			if (csc2d_run(ch.csc, f.index, (unsigned)dst, 200) !=
			    0) {
				kd_dec_release_frame(ch.dec, &f);
				stop_channel(ch, "the 2D engine stopped "
						 "converting");
				return;
			}

			if (cfg_.verbose && !ch.colour_checked) {
				colour_check(ch, f.index, (unsigned)dst);
				ch.colour_checked = true;
			}

			/* The conversion is finished, so the decoder can have
			 * its frame straight back. Only the converted copy has
			 * to live until it leaves the screen. */
			kd_dec_release_frame(ch.dec, &f);

			if (ch.pending >= 0 && ch.pending != dst)
				ch.skipped++;
			ch.pending = dst;
		}

		if (ch.src.ended() && ch.src.depth() == 0 && ch.pending < 0)
			stop_channel(ch, "the client gave up reopening the stream");
		return;
	}

	case Channel::Stopped:
	default:
		return;
	}
}

/* --------------------------------------------------------------------- */

void Player::present()
{
	int committed[kMaxChannels];
	unsigned n = 0;

	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];
		struct display_buffer *fb;

		if (ch.state != Channel::Running || ch.pending < 0)
			continue;

		fb = ch.rgb_sink ? ch.rgb[ch.pending].fb :
				   ch.slots[ch.pending].fb;
		if (fb == nullptr)
			continue;

		/*
		 * The mode only has to be set once per request. Leaving every
		 * layer's "first" flag on would put the connector and CRTC
		 * properties into the same request several times over.
		 */
		if (n != 0)
			ch.plane->first = false;

		display_update_buffer(fb, ch.geo.pic.x, ch.geo.pic.y);
		committed[n++] = (int)i;
	}

	if (n == 0) {
		/* Nothing new anywhere. Give the decoders a moment rather
		 * than spinning on them. */
		usleep(2000);
		return;
	}

	if (display_commit(disp_) != 0) {
		fprintf(stderr, "the screen refused the update\n");
		return;
	}
	display_wait_vsync(disp_);

	for (unsigned k = 0; k < n; k++) {
		Channel &ch = *chans_[committed[k]];

		/* Now that the new frame is the one being scanned out, the
		 * one it replaced can go back. */
		if (ch.onscreen >= 0 && ch.onscreen != ch.pending)
			release_slot(ch, ch.onscreen);

		ch.onscreen = ch.pending;
		ch.pending = -1;
		ch.shown++;
	}
}

/* --------------------------------------------------------------------- */

void Player::colour_check(Channel &ch, unsigned slot, unsigned rgb_index)
{
	Slot &s = ch.slots[slot];
	RgbSlot &r = ch.rgb[rgb_index];
	const unsigned stride = s.plane[0].pitch;

	if (drmbuf_map(disp_->fd, &s.plane[0]) != 0 ||
	    drmbuf_map(disp_->fd, &s.plane[1]) != 0 ||
	    drmbuf_map(disp_->fd, &r.buf) != 0)
		return;

	const uint8_t *luma = (const uint8_t *)s.plane[0].map;
	const uint8_t *chroma = (const uint8_t *)s.plane[1].map;
	const uint8_t *rgb = (const uint8_t *)r.buf.map;

	/*
	 * Find the most colourful pixel on a coarse grid. Grey tells nothing
	 * apart - red and blue exchanged looks identical on it - so the check
	 * is worth only as much as the pixel it picks. The grid is coarse
	 * because this memory has no cache: reading it runs at about 95 MB/s.
	 */
	unsigned best_x = 0, best_y = 0;
	int best = -1;

	for (unsigned y = 0; y + 1 < ch.geo.dec_h; y += 16) {
		for (unsigned x = 0; x + 1 < ch.geo.dec_w; x += 16) {
			const uint8_t u = chroma[(y / 2) * stride +
						 (x / 2) * 2];
			const uint8_t v = chroma[(y / 2) * stride +
						 (x / 2) * 2 + 1];
			const int score = abs((int)u - 128) + abs((int)v - 128);

			if (score > best) {
				best = score;
				best_x = x;
				best_y = y;
			}
		}
	}

	const int Y = luma[best_y * stride + best_x];
	const int U = chroma[(best_y / 2) * stride + (best_x / 2) * 2];
	const int V = chroma[(best_y / 2) * stride + (best_x / 2) * 2 + 1];

	/* Full range first: this engine uses BT.601 full range, not the
	 * limited range most video is authored in. The difference is five to
	 * seven levels - small enough to look like a bug somewhere else. */
	const int full_r = clamp255((int)(Y + 1.402 * (V - 128) + 0.5));
	const int full_g = clamp255(
		(int)(Y - 0.344136 * (U - 128) - 0.714136 * (V - 128) + 0.5));
	const int full_b = clamp255((int)(Y + 1.772 * (U - 128) + 0.5));

	const double yl = (Y - 16) * 255.0 / 219.0;
	const int lim_r = clamp255((int)(yl + 1.596 * (V - 128) + 0.5));
	const int lim_g = clamp255(
		(int)(yl - 0.391 * (U - 128) - 0.813 * (V - 128) + 0.5));
	const int lim_b = clamp255((int)(yl + 2.018 * (U - 128) + 0.5));

	printf("channel %u: 2D engine colour check at pixel (%u,%u): Y/U/V "
	       "%d/%d/%d means R/G/B %d/%d/%d full range, %d/%d/%d limited\n",
	       ch.idx, best_x, best_y, Y, U, V, full_r, full_g, full_b, lim_r,
	       lim_g, lim_b);

	const uint8_t *px = rgb + (size_t)best_y * r.buf.pitch +
			    (size_t)best_x * fmt_->bpp;
	char hex[32];
	int off = 0;

	for (unsigned i = 0; i < fmt_->bpp && off < (int)sizeof(hex) - 4; i++)
		off += snprintf(hex + off, sizeof(hex) - off, "%s%02x",
				i != 0 ? " " : "", px[i]);

	const int got_r = px[fmt_->r];
	const int got_g = px[fmt_->g];
	const int got_b = px[fmt_->b];

	printf("channel %u: the engine wrote %s (%s), so the display will read "
	       "R/G/B %d/%d/%d\n",
	       ch.idx, hex, fmt_->wrote, got_r, got_g, got_b);

	const int d_r = abs(got_r - full_r);
	const int d_g = abs(got_g - full_g);
	const int d_b = abs(got_b - full_b);
	const int worst = d_r > d_g ? (d_r > d_b ? d_r : d_b) :
				      (d_g > d_b ? d_g : d_b);

	const int s_r = abs(got_b - full_r);
	const int s_b = abs(got_r - full_b);
	const int swapped = s_r > d_g ? (s_r > s_b ? s_r : s_b) :
					(d_g > s_b ? d_g : s_b);

	const bool passthrough = abs(got_r - Y) <= 2 && abs(got_g - U) <= 2 &&
				 abs(got_b - V) <= 2;

	if (worst <= 12)
		printf("channel %u: colours are right\n", ch.idx);
	else if (passthrough)
		printf("channel %u: the engine copied Y,U,V across without "
		       "converting - the driver has no branch for %s and fell "
		       "back to a unit matrix\n",
		       ch.idx, fmt_->name);
	else if (swapped <= 12)
		printf("channel %u: reds and blues are swapped - try another "
		       "--csc-format\n",
		       ch.idx);
	else
		printf("channel %u: colours are off by %d and it is not a "
		       "red/blue swap, so it is the conversion coefficients\n",
		       ch.idx, worst);

	fflush(stdout);
}

/* --------------------------------------------------------------------- */

void Player::report(double elapsed)
{
	unsigned long decoded = 0, shown = 0, skipped = 0, rate = 0;

	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];

		decoded += ch.decoded;
		shown += ch.shown;
		skipped += ch.skipped;
		rate += ch.shown - ch.shown_mark;
	}

	unsigned long dropped = 0;

	for (size_t i = 0; i < chans_.size(); i++)
		dropped += chans_[i]->src.dropped();

	printf("%5.1fs  %lu decoded, %lu shown (%.1f fps), %lu skipped, "
	       "%lu dropped\n",
	       elapsed, decoded, shown, (double)rate, skipped, dropped);

	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];

		printf("         channel %u: %lu decoded, %lu shown, %lu "
		       "skipped\n",
		       ch.idx, ch.decoded, ch.shown, ch.skipped);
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

		if (ch.src.reconnects() != 0)
			snprintf(back, sizeof(back), ", %lu reconnect%s",
				 ch.src.reconnects(),
				 ch.src.reconnects() == 1 ? "" : "s");

		printf("channel %u (%s): %lu in, %lu more dropped, %lu "
		       "decoded, %lu shown, %lu skipped%s%s%s\n",
		       ch.idx, ch.url.c_str(), ch.src.queued_total(),
		       ch.src.dropped(), ch.decoded, ch.shown, ch.skipped, back,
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
	fflush(stdout);
}

/* --------------------------------------------------------------------- */

void Player::teardown()
{
	for (size_t i = 0; i < chans_.size(); i++) {
		Channel &ch = *chans_[i];

		ch.src.close();
		close_decoder(ch);
		free_buffers(ch);
		if (ch.plane != nullptr) {
			display_free_plane(ch.plane);
			ch.plane = nullptr;
		}
	}
	chans_.clear();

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
	double next_report = t0 + 1.0;

	for (;;) {
		unsigned live = 0;

		for (size_t i = 0; i < chans_.size(); i++) {
			service(*chans_[i]);
			if (chans_[i]->state != Channel::Stopped)
				live++;
		}

		present();

		const double now = now_seconds();

		if (cfg_.verbose && now >= next_report) {
			report(now - t0);
			next_report = now + 1.0;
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

const CscFormat *csc_format_by_name(const char *name)
{
	const unsigned n = sizeof(kFormats) / sizeof(kFormats[0]);

	for (unsigned i = 0; i < n; i++) {
		if (strcmp(kFormats[i].name, name) == 0)
			return &kFormats[i];
	}
	return nullptr;
}

void player_stop(void)
{
	g_stop = 1;
}

int player_run(const PlayerCfg &cfg)
{
	PlayerCfg local = cfg;

	if (local.urls.empty()) {
		fprintf(stderr, "no stream to play\n");
		return 1;
	}
	if (local.urls.size() > kMaxChannels) {
		fprintf(stderr,
			"%zu streams asked for; the screen has 3 video layers "
			"and 4 RGB ones, so at most %u can be played\n",
			local.urls.size(), kMaxChannels);
		return 1;
	}
	if (local.fullscreen) {
		local.rows = 1;
		local.cols = 1;
	}

	Player player(local);

	return player.run();
}
