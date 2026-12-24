/*
 * Where the bitstream leaves the box.
 *
 * This is one of the two seams the design keeps between the box and the
 * outside world. On a local network each viewer gets its own peer
 * connection straight to the browser (EgressDirect). Pointed at a server
 * instead, the same four calls describe publishing one stream per channel
 * to an SFU: an offer goes up, an answer comes back, access units follow.
 * Nothing above this interface has to know which of the two it is talking
 * to.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AIBOX_WEB_MEDIA_EGRESS_H
#define AIBOX_WEB_MEDIA_EGRESS_H

#include <string>

class IMediaEgress {
    public:
	virtual ~IMediaEgress() = default;

	virtual bool start() = 0;
	virtual void stop() = 0;

	/**
	 * Begin one outgoing stream of channel @ch.
	 *
	 * On success @id names the session until it is closed and @offer_sdp
	 * holds a complete offer - complete because there is no trickle ICE
	 * here, so every candidate is already in it.
	 */
	virtual bool open(unsigned ch, int *id, std::string *offer_sdp) = 0;

	/** Give the far side's answer to session @id. */
	virtual bool answer(int id, const std::string &sdp) = 0;

	virtual void close(int id) = 0;

	/**
	 * End every session at once.
	 *
	 * What a change of configuration does: channel numbers are positions
	 * in a list, so adding or removing one moves every session after it
	 * onto a different camera. Rather than work out which viewers are
	 * still looking at what they asked for, they are all dropped and the
	 * page reconnects.
	 */
	virtual void close_all() = 0;

	/** How many sessions are live, for the status page. */
	virtual unsigned viewers() const = 0;
};

#endif /* AIBOX_WEB_MEDIA_EGRESS_H */
