/*
 * One peer connection per browser, straight from the box.
 *
 * No encoder is involved anywhere below here. The access units that reach a
 * viewer are the camera's own, taken off the tee on their way to the
 * decoder, so a watching browser costs the video hardware nothing at all -
 * only a memory copy and a socket.
 *
 * Each viewer owns a thread that does two things in turn: run libpeer's
 * event loop, and push whatever access units have queued up. Keeping both
 * on one thread is what makes the shutdown ordering simple, because nothing
 * else is ever inside the peer connection.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AIBOX_WEB_EGRESS_DIRECT_H
#define AIBOX_WEB_EGRESS_DIRECT_H

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "au_tee.h"
#include "media_egress.h"

extern "C" {
#include <peer.h>
}

class WebrtcViewer;

class EgressDirect : public IMediaEgress {
    public:
	explicit EgressDirect(AuTee &tee, unsigned max_viewers = 8);
	~EgressDirect() override;

	/** Say what channel @ch carries, before anyone asks to watch it. */
	void set_codec(unsigned ch, MediaCodec codec);

	bool start() override;
	void stop() override;
	bool open(unsigned ch, int *id, std::string *offer_sdp) override;
	bool answer(int id, const std::string &sdp) override;
	void close(int id) override;
	void close_all() override;
	unsigned viewers() const override;

    private:
	void reaper();
	/** Takes the viewer out of the table; caller does the slow teardown
	 *  with no lock held. */
	std::unique_ptr<WebrtcViewer> detach(int id);

	AuTee &tee_;
	const unsigned max_viewers_;

	mutable std::mutex lock_;
	std::vector<std::unique_ptr<WebrtcViewer>> viewers_;
	int next_id_ = 1;

	std::vector<MediaCodec> codecs_;

	bool started_ = false;
	std::atomic<bool> running_ { false };
	std::thread reaper_;
};

#endif /* AIBOX_WEB_EGRESS_DIRECT_H */
