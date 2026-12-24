/*
 * Signaling over the box's own HTTP server, for use on a local network.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "page.h"
#include "page_config.h"
#include "signaling_http.h"

namespace {

/** Pull "name=<number>" out of a query string. */
bool query_int(const char *query, const char *name, long *out)
{
	size_t name_len = strlen(name);
	const char *p = query;

	while (p && *p) {
		const char *amp = strchr(p, '&');

		if (!strncmp(p, name, name_len) && p[name_len] == '=') {
			char *end = nullptr;
			long v = strtol(p + name_len + 1, &end, 10);

			if (end == p + name_len + 1)
				return false;
			*out = v;
			return true;
		}
		if (!amp)
			break;
		p = amp + 1;
	}
	return false;
}

/** Enough JSON string escaping for an SDP: control characters and quotes. */
std::string json_escape(const std::string &in)
{
	std::string out;

	out.reserve(in.size() + 32);
	for (unsigned char c : in) {
		switch (c) {
		case '"':  out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20) {
				char buf[8];
				snprintf(buf, sizeof(buf), "\\u%04x", c);
				out += buf;
			} else {
				out += (char)c;
			}
		}
	}
	return out;
}

/*
 * Point the browser's mDNS candidates at the address its answer came from.
 *
 * A browser hides the machine's own address behind a <uuid>.local name unless
 * the page has been granted a camera or microphone, which this one never asks
 * for. The box cannot resolve that name, so it drops the candidate - and a
 * candidate is the only thing it has to check against, so the connection never
 * gets checked at all and ICE fails. The answer arrived over TCP from the very
 * machine the name stands for, so its address is the substitution to make.
 *
 * Only the address field changes: the port, the priority and the credentials
 * are the browser's and still apply.
 */
void rewrite_mdns_candidates(std::string &sdp, const char *peer)
{
	static const char kPrefix[] = "a=candidate:";
	size_t at = 0;

	if (!peer || !*peer)
		return;

	while (at < sdp.size()) {
		size_t eol = sdp.find("\r\n", at);
		size_t line_end = eol == std::string::npos ? sdp.size() : eol;
		size_t p = at;

		if (sdp.compare(at, sizeof(kPrefix) - 1, kPrefix) == 0) {
			/* foundation, component, transport, priority, then
			 * the address. */
			for (int field = 0; field < 4 && p < line_end; field++) {
				p = sdp.find(' ', p);
				if (p == std::string::npos || p >= line_end) {
					p = line_end;
					break;
				}
				p++;
			}

			if (p < line_end) {
				size_t sp = sdp.find(' ', p);
				size_t addr_end = (sp == std::string::npos ||
						   sp > line_end) ? line_end : sp;
				size_t len = addr_end - p;

				if (len > 6 &&
				    !sdp.compare(addr_end - 6, 6, ".local")) {
					size_t tail = line_end - addr_end;

					sdp.replace(p, len, peer);
					line_end = p + strlen(peer) + tail;
				}
			}
		}

		if (eol == std::string::npos)
			break;
		at = line_end + 2;
	}
}

} /* namespace */

bool SignalingHttp::start()
{
	if (httpd_)
		return true;
	httpd_ = httpd_start(port_, dispatch, this);
	if (!httpd_) {
		fprintf(stderr, "web: cannot listen on port %d\n", port_);
		return false;
	}
	return true;
}

void SignalingHttp::stop()
{
	if (httpd_) {
		httpd_stop(httpd_);
		httpd_ = nullptr;
	}
}

void SignalingHttp::dispatch(void *user, const char *method, const char *path,
			     const char *query, const char *body, int body_len,
			     const char *peer, struct httpd_response *res)
{
	static_cast<SignalingHttp *>(user)->handle(method, path, query, body,
						   body_len, peer, res);
}

void SignalingHttp::reply(struct httpd_response *res, int status,
			  const char *type, std::string &&text)
{
	body_ = std::move(text);
	res->status = status;
	res->content_type = type;
	res->body = body_.c_str();
	res->body_len = (int)body_.size();
}

void SignalingHttp::handle(const char *method, const char *path,
			   const char *query, const char *body, int body_len,
			   const char *peer, struct httpd_response *res)
{
	bool get = !strcmp(method, "GET");
	long n = 0;

	if (get && (!strcmp(path, "/") || !strcmp(path, "/index.html"))) {
		res->status = 200;
		res->content_type = "text/html; charset=utf-8";
		res->body = kAiboxPage;
		res->body_len = (int)sizeof(kAiboxPage) - 1;
		return;
	}

	if (get && !strcmp(path, "/config")) {
		res->status = 200;
		res->content_type = "text/html; charset=utf-8";
		res->body = kAiboxConfigPage;
		res->body_len = (int)sizeof(kAiboxConfigPage) - 1;
		return;
	}

	if (get && !strcmp(path, "/api/channels")) {
		reply(res, 200, "application/json", target_.describe());
		return;
	}

	if (get && !strcmp(path, "/api/config")) {
		reply(res, 200, "application/json", config_.get_config());
		return;
	}

	if (!strcmp(method, "PUT") && !strcmp(path, "/api/config")) {
		std::vector<std::string> errors;
		std::string out;

		if (!body || body_len <= 0) {
			reply(res, 400, "application/json",
			      "{\"ok\":false,\"errors\":[\"没有收到配置内容\"]}");
			return;
		}

		/*
		 * This blocks until the pipeline has been rebuilt, which is a
		 * second or two. The server handles one request at a time, so
		 * nothing else can arrive in the meantime - including a second
		 * save from an impatient browser, which is the behaviour that
		 * is wanted.
		 */
		if (config_.put_config(std::string(body, (size_t)body_len),
				       &errors)) {
			reply(res, 200, "application/json", "{\"ok\":true}");
			return;
		}

		out = "{\"ok\":false,\"errors\":[";
		for (size_t i = 0; i < errors.size(); i++)
			out += (i ? ",\"" : "\"") + json_escape(errors[i]) + "\"";
		out += "]}";
		/* 400 and not 500: what came in was the problem. */
		reply(res, 400, "application/json", std::move(out));
		return;
	}

	if (get && !strcmp(path, "/api/state")) {
		reply(res, 200, "application/json", config_.get_state());
		return;
	}

	if (get && !strcmp(path, "/api/models")) {
		reply(res, 200, "application/json", config_.list_models());
		return;
	}

	if (get && !strcmp(path, "/api/offer")) {
		std::string sdp;
		int id = 0;

		if (!query_int(query, "ch", &n) || n < 0) {
			reply(res, 400, "text/plain", "bad channel");
			return;
		}
		if (!target_.want((unsigned)n, &id, &sdp)) {
			reply(res, 503, "text/plain", "cannot start");
			return;
		}
		reply(res, 200, "application/json",
		      "{\"id\":" + std::to_string(id) + ",\"sdp\":\"" +
			      json_escape(sdp) + "\"}");
		return;
	}

	if (!strcmp(method, "POST") && !strcmp(path, "/api/answer")) {
		std::string sdp;

		if (!query_int(query, "id", &n)) {
			reply(res, 400, "text/plain", "bad id");
			return;
		}
		if (!body || body_len <= 0) {
			reply(res, 400, "text/plain", "no sdp");
			return;
		}
		sdp.assign(body, (size_t)body_len);
		rewrite_mdns_candidates(sdp, peer);
		if (!target_.answered((int)n, std::move(sdp))) {
			reply(res, 404, "text/plain", "no such session");
			return;
		}
		reply(res, 200, "text/plain", "ok");
		return;
	}

	if (get && !strcmp(path, "/api/stop")) {
		if (!query_int(query, "id", &n)) {
			reply(res, 400, "text/plain", "bad id");
			return;
		}
		target_.done((int)n);
		reply(res, 200, "text/plain", "ok");
		return;
	}

	reply(res, 404, "text/plain", "not found");
}
