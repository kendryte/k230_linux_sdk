/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "rtsp_source.h"

#include <cstdio>

#include "spsinfo.h"

RtspSource::RtspSource(unsigned queue_depth)
	: depth_limit_(queue_depth ? queue_depth : 1)
{
}

RtspSource::~RtspSource()
{
	close();
}

bool RtspSource::open(const std::string &url)
{
	RtspClientInitParam param;
	param.on_video_data = this;
	param.on_event = this;
	/*
	 * Reconnecting is the client's own job, and its default is to keep
	 * trying for as long as the stream is open. Nothing here has to poll,
	 * reopen or count: the events say when the pictures stop and when they
	 * start again.
	 */

	if (client_.Init(param) != 0) {
		fprintf(stderr, "rtsp: cannot set up a client for %s\n",
			url.c_str());
		return false;
	}

	/*
	 * Open() returns as soon as the session thread is running, long before
	 * the server has answered. Everything that follows arrives on that
	 * thread.
	 */
	if (client_.Open(url.c_str()) != 0) {
		fprintf(stderr, "rtsp: cannot open %s\n", url.c_str());
		client_.DeInit();
		return false;
	}

	opened_ = true;
	return true;
}

void RtspSource::close()
{
	if (!opened_)
		return;
	opened_ = false;

	/* Close() joins the session thread, so it must not be called from a
	 * callback - the thread would be waiting for itself. */
	client_.Close();
	client_.DeInit();

	std::lock_guard<std::mutex> lock(mutex_);
	queue_.clear();
	pending_valid_ = false;
}

void RtspSource::note_parameter_sets(const uint8_t *data, size_t size)
{
	if (hint_w_ != 0 || codec_ == VideoTypeInvalid)
		return;

	unsigned w = 0;
	unsigned h = 0;
	if (spsinfo_parse(data, size, codec_ == VideoTypeH265 ? 1 : 0, &w,
			  &h) == 0) {
		hint_w_ = w;
		hint_h_ = h;
	}
}

void RtspSource::OnVideoType(VideoType type, uint8_t *extra_data,
			     size_t extra_data_size)
{
	std::lock_guard<std::mutex> lock(mutex_);
	codec_ = type;
	if (extra_data != nullptr && extra_data_size > 4)
		note_parameter_sets(extra_data, extra_data_size);
}

void RtspSource::finish_pending()
{
	if (!pending_valid_)
		return;
	pending_valid_ = false;

	if (pending_.data.empty())
		return;

	if (want_key_) {
		if (!pending_.key) {
			dropped_++;
			return;
		}
		want_key_ = false;
	}

	note_parameter_sets(pending_.data.data(), pending_.data.size());
	push(std::move(pending_));
	pending_.data.clear();
}

void RtspSource::push(AccessUnit &&au)
{
	if (queue_.size() >= depth_limit_) {
		/*
		 * Dropping the oldest picture alone would leave the decoder
		 * with a sequence that has a hole in it, and every later
		 * picture that referred to the missing one would come out
		 * broken. Start again from the next keyframe instead.
		 */
		dropped_ += queue_.size() + 1;
		queue_.clear();
		want_key_ = true;
		return;
	}

	queue_.push_back(std::move(au));
	total_++;
}

void RtspSource::OnVideoData(const uint8_t *data, size_t size,
			     uint64_t timestamp, bool keyframe)
{
	if (data == nullptr || size == 0)
		return;

	std::lock_guard<std::mutex> lock(mutex_);

	/* A new presentation time means the previous picture is complete. */
	if (pending_valid_ && timestamp != pending_.ts)
		finish_pending();

	if (!pending_valid_) {
		pending_.data.clear();
		pending_.ts = timestamp;
		pending_.key = keyframe;
		pending_valid_ = true;
	}

	pending_.key = pending_.key || keyframe;
	pending_.data.insert(pending_.data.end(), data, data + size);
}

void RtspSource::OnRtspClientEvent(int event)
{
	std::lock_guard<std::mutex> lock(mutex_);

	switch (event) {
	case RtspClientDisconnected:
		/*
		 * Not the end: the client is already reopening the stream.
		 * What is queued belongs to a sequence that is over, and the
		 * one that arrives next starts somewhere of its own, so throw
		 * it away and wait for a keyframe.
		 */
		reconnecting_ = true;
		dropped_ += queue_.size();
		queue_.clear();
		pending_valid_ = false;
		pending_.data.clear();
		want_key_ = true;
		break;

	case RtspClientConnected:
		if (reconnecting_) {
			reconnecting_ = false;
			reconnects_++;
		}
		break;

	case RtspClientStopped:
		reconnecting_ = false;
		ended_ = true;
		break;

	default:
		break;
	}
}

bool RtspSource::pop(AccessUnit &out)
{
	std::lock_guard<std::mutex> lock(mutex_);

	/*
	 * A picture is only known to be complete once the next one starts, so
	 * a stream that stops sending would strand its last picture here. That
	 * is one frame at the very end of a stream and nothing waits on it.
	 */
	if (queue_.empty())
		return false;

	out = std::move(queue_.front());
	queue_.pop_front();
	return true;
}

void RtspSource::resync()
{
	std::lock_guard<std::mutex> lock(mutex_);
	dropped_ += queue_.size();
	queue_.clear();
	pending_valid_ = false;
	pending_.data.clear();
	want_key_ = true;
}

IOnVideoData::VideoType RtspSource::codec() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return codec_;
}

void RtspSource::hinted_size(unsigned *width, unsigned *height) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	*width = hint_w_;
	*height = hint_h_;
}

bool RtspSource::ended() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return ended_;
}

bool RtspSource::reconnecting() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return reconnecting_;
}

unsigned long RtspSource::reconnects() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return reconnects_;
}

unsigned long RtspSource::queued_total() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return total_;
}

unsigned long RtspSource::dropped() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return dropped_;
}

unsigned RtspSource::depth() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return static_cast<unsigned>(queue_.size());
}
