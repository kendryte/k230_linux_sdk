/*
 * A tee on the bitstream, between the source and the decoder.
 *
 * The box has no encoder to spare - the decoder alone is most of the video
 * hardware's budget - so anything the browser sees has to be the bytes the
 * camera already sent. Those bytes pass through Player::feed() on their way
 * to the decoder, and this is where a copy is taken.
 *
 * The cost when nobody is watching has to be zero, not small: the local
 * four-up display is the product, the browser is an extra. So subscribers
 * are tracked in an atomic bitmask and wanted() is a lock-free load. The
 * caller asks first and only then pays for the copy.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AIBOX_WEB_AU_TEE_H
#define AIBOX_WEB_AU_TEE_H

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "rtsp_source.h" /* AccessUnit */

/**
 * Somewhere for access units to go. Implemented by whatever is streaming
 * them out - today a WebRTC viewer, tomorrow a recorder.
 *
 * Both calls are made on the main loop thread, so neither must block: take a
 * reference, put it on a queue, return.
 */
class AuSink {
    public:
	virtual ~AuSink() = default;
	virtual void on_au(const std::shared_ptr<const AccessUnit> &au) = 0;

	/**
	 * What was found in the pictures, as one line of JSON.
	 *
	 * It travels beside the bitstream rather than in it because the
	 * bitstream is the camera's and must not be touched: the box has no
	 * encoder to spare to burn boxes into the picture, so the browser is
	 * sent the numbers and draws them itself. A sink with nothing to do
	 * with them - a recorder - leaves this alone.
	 */
	virtual void on_meta(const std::shared_ptr<const std::string> &json)
	{
		(void)json;
	}
};

/** Up to this many channels can be subscribed to, one bit each. */
constexpr unsigned kAuTeeMaxChannels = 32;

class AuTee {
    public:
	/** True when at least one sink is listening to this channel. Cheap
	 *  enough to call for every access unit of every channel. */
	bool wanted(unsigned ch) const
	{
		if (ch >= kAuTeeMaxChannels)
			return false;
		return (mask_.load(std::memory_order_relaxed) >> ch) & 1u;
	}

	/** Hand one access unit to every sink on @ch. Main loop thread. */
	void publish(unsigned ch, const std::shared_ptr<const AccessUnit> &au);

	/** The same, for the detections that go with them. Built once and
	 *  shared, however many are watching. Main loop thread. */
	void publish_meta(unsigned ch,
			  const std::shared_ptr<const std::string> &json);

	void subscribe(unsigned ch, AuSink *sink);
	void unsubscribe(unsigned ch, AuSink *sink);

    private:
	void refresh_mask();

	mutable std::mutex lock_;
	std::vector<AuSink *> sinks_[kAuTeeMaxChannels];
	std::atomic<uint32_t> mask_ { 0 };
};

#endif /* AIBOX_WEB_AU_TEE_H */
