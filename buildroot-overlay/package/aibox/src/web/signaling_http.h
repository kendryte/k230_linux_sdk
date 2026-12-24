/*
 * Signaling over the box's own HTTP server, for use on a local network.
 *
 * No state of its own: everything it is asked for is forwarded, the watching
 * to an ISignalingTarget and the configuring to an IConfigPage. Swapping the
 * first for an MQTT client is what turns the box from something you reach by
 * typing its address into something a cloud service can reach.
 *
 *   GET  /                 the preview page
 *   GET  /config           the configuration page
 *   GET  /api/channels     what there is to watch
 *   GET  /api/offer?ch=N   start watching, returns {"id":K,"sdp":"..."}
 *   POST /api/answer?id=K  the browser's answer, as SDP
 *   GET  /api/stop?id=K    stop watching
 *   GET  /api/config       the configuration as stored
 *   PUT  /api/config       replace all of it, body is the document
 *   GET  /api/state        what every channel is doing right now
 *   GET  /api/models       the kmodels installed on the board
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AIBOX_WEB_SIGNALING_HTTP_H
#define AIBOX_WEB_SIGNALING_HTTP_H

#include <string>

#include "config_api.h"
#include "httpd.h"
#include "signaling.h"

class SignalingHttp : public ISignaling {
    public:
	SignalingHttp(ISignalingTarget &target, IConfigPage &config, int port)
		: target_(target), config_(config), port_(port)
	{
	}

	~SignalingHttp() override { stop(); }

	bool start() override;
	void stop() override;

	int port() const { return port_; }

    private:
	static void dispatch(void *user, const char *method, const char *path,
			     const char *query, const char *body, int body_len,
			     const char *peer, struct httpd_response *res);
	void handle(const char *method, const char *path, const char *query,
		    const char *body, int body_len, const char *peer,
		    struct httpd_response *res);

	void reply(struct httpd_response *res, int status, const char *type,
		   std::string &&text);

	ISignalingTarget &target_;
	IConfigPage &config_;
	const int port_;
	struct httpd *httpd_ = nullptr;

	/* The server answers one request at a time, so one buffer that
	 * outlives the handler is all the response body needs. */
	std::string body_;
};

#endif /* AIBOX_WEB_SIGNALING_HTTP_H */
