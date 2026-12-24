/*
 * How the box and a viewer agree to start talking.
 *
 * The second of the two seams. On a local network this is the built-in HTTP
 * server and the viewer is the browser that just loaded the page. Against a
 * cloud it becomes an MQTT client and the viewer is whoever the broker says
 * it is. Either way the conversation is the same four messages, so only the
 * class behind ISignaling changes.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AIBOX_WEB_SIGNALING_H
#define AIBOX_WEB_SIGNALING_H

#include <string>

/** What a signaling transport is allowed to ask the box to do. */
class ISignalingTarget {
    public:
	virtual ~ISignalingTarget() = default;

	/** The channel list, as JSON, for a viewer that just arrived. */
	virtual std::string describe() = 0;

	/** Start watching @ch. @sdp comes back holding the offer. */
	virtual bool want(unsigned ch, int *id, std::string *sdp) = 0;

	virtual bool answered(int id, const std::string &sdp) = 0;

	virtual void done(int id) = 0;
};

class ISignaling {
    public:
	virtual ~ISignaling() = default;

	virtual bool start() = 0;
	virtual void stop() = 0;
};

#endif /* AIBOX_WEB_SIGNALING_H */
