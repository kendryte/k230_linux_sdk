/*
 * The web side of the box, behind one object.
 *
 * It owns the three pieces - the tee on the bitstream, the thing that sends
 * it out, the thing that arranges sessions - and is the only type the rest
 * of the program needs to know about. Everything a browser can ask for ends
 * up here, and everything here is either a copy of bytes already in memory
 * or a socket, so the video hardware is untouched by any of it.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AIBOX_WEB_CONSOLE_H
#define AIBOX_WEB_CONSOLE_H

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "au_tee.h"
#include "config_api.h"
#include "egress_direct.h"
#include "overlay.h"
#include "signaling.h"
#include "signaling_http.h"

class WebConsole : public ISignalingTarget, public IConfigPage {
    public:
	WebConsole(int port);
	~WebConsole() override;

	/**
	 * Where the configuration requests go. Set once, before start(), by
	 * whoever owns the pipeline; a console without one still serves the
	 * preview page and says so on the configuration page.
	 */
	void set_config_target(IConfigTarget *target) { config_ = target; }

	bool start();
	void stop();

	/** Every address the page can be reached at, as complete URLs. The
	 *  same list start() prints, for a box that puts it on its screen. */
	std::vector<std::string> urls() const;

	/* ---- main loop thread ---- */

	/**
	 * How many channels there are now.
	 *
	 * Called after every rebuild. Channel numbers are positions in the
	 * configuration, so this both grows the table and clears what the old
	 * occupants of those positions were doing - anything else would leave
	 * a deleted camera's resolution showing under a new one's name.
	 */
	void set_channels(unsigned n);

	/** Ask before building an access unit to publish: false almost
	 *  always, and then publishing costs nothing. */
	bool wanted(unsigned ch) const { return tee_.wanted(ch); }

	/**
	 * Hand one access unit to whoever is watching @ch.
	 *
	 * The pointer is shared, not copied: every viewer and the decoder's
	 * own caller read the same bytes. So the caller must not write to it
	 * again until the last viewer has let go - see Channel::stash.
	 */
	void publish(unsigned ch, const std::shared_ptr<const AccessUnit> &au);

	/**
	 * Hand the latest detections for @ch to whoever is watching it.
	 *
	 * Call only when something has changed - once per inference, not once
	 * per turn of the main loop. The boxes are already fractions of the
	 * picture; turning the AI leg's pixels into those needs the channel's
	 * geometry and stays with the caller.
	 *
	 * @pts is the timestamp of the picture they were found in, so that a
	 * viewer can draw them on that picture rather than on whatever is on
	 * screen when they arrive.
	 */
	void publish_boxes(unsigned ch, uint64_t seq, int64_t pts,
			   const std::vector<OverlayBox> &boxes);

	/**
	 * Say how a channel is doing, for the page's channel list.
	 * @state and @codec must be string literals; they are kept, not
	 * copied. @codec is "h264", "h265" or null when not yet known.
	 */
	void update(unsigned ch, const char *state, const char *codec,
		    unsigned width, unsigned height);

	/**
	 * The whole of what the box is doing, already written as JSON, for
	 * the configuration page to show. Pushed from the main loop about
	 * once a second rather than built when asked for, so that a browser
	 * polling it cannot reach into the pipeline's own bookkeeping.
	 */
	void set_state(std::string json);

	/** End every viewer's session. Called before a rebuild, because the
	 *  channel a session was opened on may be a different camera after
	 *  it. */
	void drop_viewers() { egress_.close_all(); }

	/** How many browsers are watching something right now, for the
	 *  configuration page's status line. */
	unsigned viewers() const { return egress_.viewers(); }

	/* ---- ISignalingTarget, called on the signaling thread ---- */

	std::string describe() override;
	bool want(unsigned ch, int *id, std::string *sdp) override;
	bool answered(int id, const std::string &sdp) override;
	void done(int id) override;

	/* ---- IConfigPage, also on the signaling thread ---- */

	std::string get_config() override;
	bool put_config(const std::string &json,
			std::vector<std::string> *errors) override;
	std::string list_models() override;
	bool config_writable() override;
	std::string get_state() override;

    private:
	struct Status {
		const char *state = "connecting";
		const char *codec = nullptr;
		unsigned width = 0;
		unsigned height = 0;
	};

	AuTee tee_;
	EgressDirect egress_;
	SignalingHttp signaling_;

	IConfigTarget *config_ = nullptr;

	mutable std::mutex status_lock_;
	unsigned channels_ = 0;
	std::vector<Status> status_;
	std::string state_;

	bool running_ = false;
};

#endif /* AIBOX_WEB_CONSOLE_H */
