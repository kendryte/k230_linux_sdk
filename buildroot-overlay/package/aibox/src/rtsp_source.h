/*
 * One RTSP stream, turned into a queue of access units.
 *
 * librtsp_client hands over one NAL at a time, from its own thread, each
 * already carrying a four byte start code and with the parameter sets glued
 * in front of every keyframe. Two things have to happen before that can be
 * fed to a decoder:
 *
 *   - the NALs of one picture have to be gathered back up. They share a
 *     presentation time, so a change of timestamp is what ends an access
 *     unit. Handing the decoder whole access units and saying so lets the
 *     firmware start on a picture immediately instead of waiting to see the
 *     start of the next one.
 *
 *   - the network thread has to be decoupled from the decoding loop. The
 *     queue is that boundary, and it is bounded: when decoding falls behind,
 *     old pictures are worth less than the chance to catch up.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef RTSP_SOURCE_H
#define RTSP_SOURCE_H

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "rtsp_client.h"

struct AccessUnit {
	std::vector<uint8_t> data;
	uint64_t ts = 0;
	bool key = false;
};

class RtspSource : public IOnVideoData, public IRtspClientEvent {
    public:
	explicit RtspSource(unsigned queue_depth = 30);
	~RtspSource() override;

	bool open(const std::string &url);
	void close();

	/** Take the oldest access unit. False when there is nothing waiting. */
	bool pop(AccessUnit &out);

	/**
	 * Throw the queue away and pick up again at the next keyframe.
	 *
	 * Used when the decoder has to be rebuilt: whatever was queued belongs
	 * to a sequence the new decoder has not seen the start of, and feeding
	 * it would only produce broken pictures.
	 */
	void resync();

	/** H.264 or H.265, as announced in the stream description. Invalid
	 *  until the server has answered. */
	IOnVideoData::VideoType codec() const;

	/**
	 * Picture size read out of the parameter sets, 0 when they have not
	 * arrived or could not be read. Knowing it here is what lets the
	 * decoder be built at the right scale the first time.
	 */
	void hinted_size(unsigned *width, unsigned *height) const;

	/**
	 * The server has gone away for good - the client has stopped trying.
	 * A link that merely dropped does not show up here, because the client
	 * reopens it by itself.
	 */
	bool ended() const;

	/** The link is down and the client is reopening it. Pictures have
	 *  stopped arriving, but the channel is not over. */
	bool reconnecting() const;

	unsigned long queued_total() const; /* access units handed on */
	unsigned long dropped() const; /* access units thrown away */
	unsigned long reconnects() const; /* times the link came back */
	unsigned depth() const; /* waiting right now */

	/* IOnVideoData */
	void OnVideoType(VideoType type, uint8_t *extra_data,
			 size_t extra_data_size) override;
	void OnVideoData(const uint8_t *data, size_t size, uint64_t timestamp,
			 bool keyframe) override;

	/* IRtspClientEvent */
	void OnRtspClientEvent(int event) override;

    private:
	void finish_pending();
	void push(AccessUnit &&au);
	void note_parameter_sets(const uint8_t *data, size_t size);

	mutable std::mutex mutex_;
	std::deque<AccessUnit> queue_;
	unsigned depth_limit_;

	AccessUnit pending_;
	bool pending_valid_ = false;

	bool want_key_ = true;
	bool ended_ = false;
	bool opened_ = false;
	bool reconnecting_ = false;

	VideoType codec_ = VideoTypeInvalid;
	unsigned hint_w_ = 0;
	unsigned hint_h_ = 0;

	unsigned long total_ = 0;
	unsigned long dropped_ = 0;
	unsigned long reconnects_ = 0;

	KdRtspClient client_;
};

#endif /* RTSP_SOURCE_H */
