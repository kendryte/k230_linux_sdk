/*
 * The web side of the box, behind one object.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cstdio>
#include <cstring>
#include <csignal>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>

#include "web_console.h"

namespace {

/*
 * Every address the page can be reached at. A box with both a network port
 * and a USB gadget has two of them and only the operator knows which one the
 * browser is behind, so all of them are collected rather than the first.
 *
 * The interface name is kept alongside the URL because on a box with two of
 * them the address alone does not say which cable to plug into.
 */
void local_addresses(int port, std::vector<std::string> *urls,
		     std::vector<std::string> *ifnames)
{
	struct ifaddrs *list = nullptr;

	if (getifaddrs(&list) != 0)
		return;

	for (const struct ifaddrs *ifa = list; ifa != nullptr;
	     ifa = ifa->ifa_next) {
		const struct sockaddr_in *sin;
		char ip[INET_ADDRSTRLEN];
		char url[64];

		if (ifa->ifa_addr == nullptr ||
		    ifa->ifa_addr->sa_family != AF_INET)
			continue;
		if (ifa->ifa_flags & IFF_LOOPBACK)
			continue;
		if (!(ifa->ifa_flags & IFF_UP))
			continue;

		sin = (const struct sockaddr_in *)ifa->ifa_addr;
		if (inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip)) == nullptr)
			continue;

		snprintf(url, sizeof(url), "http://%s:%d/", ip, port);
		urls->push_back(url);
		if (ifnames != nullptr)
			ifnames->push_back(ifa->ifa_name ? ifa->ifa_name : "?");
	}

	freeifaddrs(list);
}

void announce(int port)
{
	std::vector<std::string> urls, ifnames;

	local_addresses(port, &urls, &ifnames);

	for (size_t i = 0; i < urls.size(); i++)
		printf("web: %s  (%s)\n", urls[i].c_str(), ifnames[i].c_str());

	/* Listening on every address still reaches nobody when none exists,
	 * and that looks the same as a working start without this line. */
	if (urls.empty()) {
		printf("web: port %d is open, but the box has no network "
		       "address, so the page cannot be reached\n", port);
		printf("web: try: ip link set eth0 up; "
		       "udhcpc -i eth0 -n -q\n");
	}
}

} /* namespace */

WebConsole::WebConsole(int port)
	: egress_(tee_), signaling_(*this, *this, port)
{
}

WebConsole::~WebConsole()
{
	stop();
}

bool WebConsole::start()
{
	if (running_)
		return true;

	/* A browser that goes away mid-response would otherwise take the
	 * whole box down with it. */
	signal(SIGPIPE, SIG_IGN);

	if (!egress_.start())
		return false;
	if (!signaling_.start()) {
		egress_.stop();
		return false;
	}
	running_ = true;
	announce(signaling_.port());
	return true;
}

std::vector<std::string> WebConsole::urls() const
{
	std::vector<std::string> out;

	local_addresses(signaling_.port(), &out, nullptr);
	return out;
}

void WebConsole::stop()
{
	if (!running_)
		return;
	/* Signaling first: no new viewer can appear while the existing ones
	 * are being taken down. */
	signaling_.stop();
	egress_.stop();
	running_ = false;
}

void WebConsole::set_channels(unsigned n)
{
	std::lock_guard<std::mutex> g(status_lock_);

	channels_ = n;
	status_.clear();
	status_.resize(n);
}

void WebConsole::set_state(std::string json)
{
	std::lock_guard<std::mutex> g(status_lock_);

	state_ = std::move(json);
}

void WebConsole::publish(unsigned ch, const std::shared_ptr<const AccessUnit> &au)
{
	tee_.publish(ch, au);
}

void WebConsole::publish_boxes(unsigned ch, uint64_t seq, int64_t pts,
			       const std::vector<OverlayBox> &boxes)
{
	tee_.publish_meta(ch, std::make_shared<const std::string>(
				      overlay_json(ch, seq, pts, boxes)));
}

void WebConsole::update(unsigned ch, const char *state, const char *codec,
			unsigned width, unsigned height)
{
	{
		std::lock_guard<std::mutex> g(status_lock_);

		/* A channel that has just been removed can still have an
		 * update on its way from a thread that has not noticed yet. */
		if (ch >= channels_)
			return;

		Status &s = status_[ch];

		s.state = state;
		s.codec = codec;
		s.width = width;
		s.height = height;
	}

	/* The egress needs the codec before it can offer anything, and this
	 * is the only place that knows it. */
	if (codec)
		egress_.set_codec(ch, strcmp(codec, "h265") ? CODEC_H264
							    : CODEC_H265);
}

std::string WebConsole::describe()
{
	std::string out = "[";

	std::lock_guard<std::mutex> g(status_lock_);
	for (unsigned i = 0; i < channels_; i++) {
		const Status &s = status_[i];

		if (i)
			out += ",";
		out += "{\"id\":" + std::to_string(i) +
		       ",\"state\":\"" + s.state + "\"" +
		       ",\"codec\":" +
		       (s.codec ? "\"" + std::string(s.codec) + "\"" : "null") +
		       ",\"width\":" + std::to_string(s.width) +
		       ",\"height\":" + std::to_string(s.height) + "}";
	}
	out += "]";
	return out;
}

bool WebConsole::want(unsigned ch, int *id, std::string *sdp)
{
	{
		std::lock_guard<std::mutex> g(status_lock_);

		if (ch >= channels_)
			return false;
	}
	return egress_.open(ch, id, sdp);
}

bool WebConsole::answered(int id, const std::string &sdp)
{
	return egress_.answer(id, sdp);
}

void WebConsole::done(int id)
{
	egress_.close(id);
}

std::string WebConsole::get_config()
{
	if (config_ == nullptr)
		return "{}";
	return config_->get_config();
}

bool WebConsole::put_config(const std::string &json,
			    std::vector<std::string> *errors)
{
	if (config_ == nullptr) {
		if (errors != nullptr)
			errors->push_back("这台设备不支持在网页上改配置");
		return false;
	}
	return config_->put_config(json, errors);
}

std::string WebConsole::list_models()
{
	if (config_ == nullptr)
		return "[]";
	return config_->list_models();
}

bool WebConsole::config_writable()
{
	return config_ != nullptr && config_->config_writable();
}

std::string WebConsole::get_state()
{
	std::lock_guard<std::mutex> g(status_lock_);

	/* Empty only in the moment between the server starting and the main
	 * loop's first push, which is well under a second. */
	return state_.empty() ? std::string("{}") : state_;
}
