/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "file_source.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <thread>

namespace
{

double monotonic_seconds()
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/*
 * Let go of a closed RTSP source somewhere other than here.
 *
 * Closing one can take as long as a TCP connect to a host that is not there:
 * the client only looks at its stop flag between returns from poll(), and a
 * connect that nobody answers keeps that poll parked for the kernel's whole
 * SYN timeout, about two minutes. The caller is the main loop, which also
 * drives the display and services every other channel, so one wrong camera
 * address must not be able to stop it.
 *
 * Handing the source to a thread of its own is safe because nothing outside
 * it points into it - the client thread only ever touches the source's own
 * queue - so it can outlive the channel it belonged to. One thread each and
 * not one shared queue, so that two unreachable cameras wait out their
 * timeouts side by side instead of one behind the other.
 */
void close_elsewhere(std::unique_ptr<RtspSource> src)
{
	RtspSource *raw = src.release();

	std::thread([raw] {
		double t = monotonic_seconds();

		raw->close();
		delete raw;
		t = monotonic_seconds() - t;
		if (t > 2.0)
			fprintf(stderr,
				"rtsp: a closed stream took %.0fs to let go "
				"of, the server was not answering\n",
				t);
	}).detach();
}

} /* namespace */

/* --------------------------------------------------------------------- */

FileSource::~FileSource()
{
	close();
}

bool FileSource::open(const std::string &path, const FileOpts &opts)
{
	kd_demux_cfg cfg;
	kd_mux_trackinfo ti;
	int ret;

	close();
	opts_ = opts;

	kd_demux_cfg_default(&cfg);
	cfg.path = path.c_str();
	/* The VPU decodes no audio, and a packet nobody can use is a packet
	 * better never handed over. */
	cfg.video_only = true;

	ret = kd_demux_open(&d_, &cfg);
	if (ret != KD_MUX_OK) {
		fprintf(stderr, "file: cannot open %s: %s\n", path.c_str(),
			kd_mux_strerror(ret));
		return false;
	}

	ret = kd_demux_video_track(d_, &ti);
	if (ret != KD_MUX_OK) {
		fprintf(stderr, "file: %s has no video track\n", path.c_str());
		close();
		return false;
	}

	if (ti.codec != KD_MUX_CODEC_H264 && ti.codec != KD_MUX_CODEC_H265) {
		fprintf(stderr, "file: %s carries %s, which the VPU does not "
				"decode\n",
			path.c_str(), kd_mux_codec_name(ti.codec));
		close();
		return false;
	}

	codec_ = ti.codec == KD_MUX_CODEC_H265 ? IOnVideoData::VideoTypeH265 :
						 IOnVideoData::VideoTypeH264;
	width_ = ti.width;
	height_ = ti.height;
	video_track_ = ti.track;
	duration_ = (double)kd_demux_duration(d_) / 1e6;

	return true;
}

void FileSource::close()
{
	if (d_ != nullptr) {
		kd_demux_close(d_);
		d_ = nullptr;
	}

	next_.data.clear();
	have_next_ = false;
	first_ = true;
	base_pts_ = 0;
	base_dts_ = 0;
	loop_offset_ = 0;
	started_ = 0;
	ended_ = false;
	codec_ = IOnVideoData::VideoTypeInvalid;
	width_ = height_ = 0;
	total_ = dropped_ = loops_ = 0;
}

/*
 * Pull one access unit into next_.
 *
 * Timestamps are rebased so the first picture of the file sits at zero and
 * every later one counts up from there, with a loop adding the length of a
 * pass. The decoder is handed the presentation time; the pacing below uses
 * the decode time, because that is the order packets go in.
 */
bool FileSource::read_next()
{
	for (;;) {
		kd_mux_packet pkt;
		int ret = kd_demux_read(d_, &pkt);

		if (ret == KD_MUX_ERR_EOS) {
			if (!opts_.loop) {
				ended_ = true;
				return false;
			}

			/*
			 * Carry on past the end of the file. The offset keeps
			 * timestamps rising across the seam - a decoder given
			 * a timestamp that jumped backwards would reorder
			 * pictures that have nothing to do with each other.
			 */
			loop_offset_ = next_dts_ + 40000; /* ~ one frame on */
			if (kd_demux_rewind(d_) != KD_MUX_OK) {
				ended_ = true;
				return false;
			}
			loops_++;
			base_pts_ = 0;
			base_dts_ = 0;
			first_ = true;
			continue;
		}

		if (ret != KD_MUX_OK) {
			fprintf(stderr, "file: reading failed: %s\n",
				kd_mux_strerror(ret));
			ended_ = true;
			return false;
		}

		if (pkt.track != video_track_) {
			dropped_++;
			continue;
		}

		if (first_) {
			base_pts_ = pkt.pts;
			base_dts_ = pkt.dts;
			first_ = false;
		}

		next_.data.assign(pkt.data, pkt.data + pkt.size);
		{
			int64_t pts = pkt.pts - base_pts_ + loop_offset_;

			next_.ts = (uint64_t)(pts > 0 ? pts : 0);
		}
		next_.key = pkt.keyframe;
		next_dts_ = pkt.dts - base_dts_ + loop_offset_;

		have_next_ = true;
		return true;
	}
}

bool FileSource::pop(AccessUnit &out)
{
	if (d_ == nullptr || ended_)
		return false;

	if (!have_next_ && !read_next())
		return false;

	/*
	 * Pacing. With rate 0 the file is handed over as fast as it is asked
	 * for, which is the throughput test. Otherwise the clock starts on
	 * the first picture and every later one waits for its turn, so what
	 * is on screen moves at the speed the file says it should.
	 */
	if (opts_.rate > 0.0) {
		const double now = monotonic_seconds();

		if (started_ == 0.0)
			started_ = now;

		const double due =
			started_ + ((double)next_dts_ / 1e6) / opts_.rate;

		if (now < due)
			return false;
	}

	out = std::move(next_);
	next_.data.clear();
	have_next_ = false;
	total_++;
	return true;
}

void FileSource::resync()
{
	/*
	 * The decoder is being rebuilt, so whatever was read belongs to a
	 * sequence it has not seen the start of. Going back to the beginning
	 * is both the cheapest way to reach a keyframe and the one that keeps
	 * a short file from running out during the rebuild.
	 */
	if (d_ == nullptr)
		return;

	have_next_ = false;
	next_.data.clear();
	if (kd_demux_rewind(d_) != KD_MUX_OK) {
		ended_ = true;
		return;
	}

	first_ = true;
	started_ = 0;
	loop_offset_ = 0;
}

IOnVideoData::VideoType FileSource::codec() const
{
	return codec_;
}

void FileSource::hinted_size(unsigned *width, unsigned *height) const
{
	*width = width_;
	*height = height_;
}

bool FileSource::ended() const
{
	return ended_;
}

unsigned long FileSource::queued_total() const
{
	return total_;
}

unsigned long FileSource::dropped() const
{
	return dropped_ + (d_ != nullptr ? kd_demux_skipped(d_) : 0);
}

unsigned FileSource::depth() const
{
	/* A file is never empty for want of data, only for want of its turn.
	 * Saying "one waiting" is what lets the player treat it like a stream
	 * that is keeping up. */
	return (have_next_ || !ended_) ? 1 : 0;
}

const char *FileSource::format_name() const
{
	return d_ != nullptr ? kd_mux_format_name(kd_demux_format(d_)) : "";
}

double FileSource::duration() const
{
	return duration_;
}

unsigned long FileSource::loops() const
{
	return loops_;
}

/* --------------------------------------------------------------------- */

bool MediaSource::is_file(const std::string &url)
{
	/* Anything that names a transport is a stream; everything else is a
	 * path. Checking for a scheme rather than for a leading slash lets a
	 * relative path work too. */
	return url.find("://") == std::string::npos;
}

bool MediaSource::open(const std::string &url, const FileOpts &opts)
{
	close();

	if (is_file(url)) {
		file_.reset(new FileSource());
		if (!file_->open(url, opts)) {
			file_.reset();
			return false;
		}
		return true;
	}

	rtsp_.reset(new RtspSource());
	if (!rtsp_->open(url)) {
		rtsp_.reset();
		return false;
	}

	return true;
}

void MediaSource::close()
{
	/* Returns at once. The closing itself can take minutes when the server
	 * is unreachable, and happens on a thread of its own. */
	if (rtsp_ != nullptr)
		close_elsewhere(std::move(rtsp_));
	if (file_ != nullptr)
		file_->close();
	rtsp_.reset();
	file_.reset();
}

bool MediaSource::pop(AccessUnit &out)
{
	if (file_ != nullptr)
		return file_->pop(out);
	return rtsp_ != nullptr ? rtsp_->pop(out) : false;
}

void MediaSource::resync()
{
	if (file_ != nullptr)
		file_->resync();
	else if (rtsp_ != nullptr)
		rtsp_->resync();
}

IOnVideoData::VideoType MediaSource::codec() const
{
	if (file_ != nullptr)
		return file_->codec();
	return rtsp_ != nullptr ? rtsp_->codec() : IOnVideoData::VideoTypeInvalid;
}

void MediaSource::hinted_size(unsigned *width, unsigned *height) const
{
	if (file_ != nullptr) {
		file_->hinted_size(width, height);
		return;
	}
	if (rtsp_ != nullptr) {
		rtsp_->hinted_size(width, height);
		return;
	}
	*width = 0;
	*height = 0;
}

bool MediaSource::ended() const
{
	if (file_ != nullptr)
		return file_->ended();
	return rtsp_ != nullptr ? rtsp_->ended() : true;
}

bool MediaSource::reconnecting() const
{
	/* A file has no link to lose. */
	return rtsp_ != nullptr ? rtsp_->reconnecting() : false;
}

unsigned long MediaSource::queued_total() const
{
	if (file_ != nullptr)
		return file_->queued_total();
	return rtsp_ != nullptr ? rtsp_->queued_total() : 0;
}

unsigned long MediaSource::dropped() const
{
	if (file_ != nullptr)
		return file_->dropped();
	return rtsp_ != nullptr ? rtsp_->dropped() : 0;
}

unsigned long MediaSource::reconnects() const
{
	return rtsp_ != nullptr ? rtsp_->reconnects() : 0;
}

unsigned MediaSource::depth() const
{
	if (file_ != nullptr)
		return file_->depth();
	return rtsp_ != nullptr ? rtsp_->depth() : 0;
}
