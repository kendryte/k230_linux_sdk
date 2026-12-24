/*
 * One peer connection per browser, straight from the box.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <sys/resource.h>
#include <unistd.h>

#include "egress_direct.h"
#include "overlay.h"

namespace {

/* About a second of pictures. Long enough to ride out a scheduling hiccup,
 * short enough that a viewer that has stopped draining is noticed quickly. */
constexpr size_t kQueueDepth = 30;

/*
 * How many results may wait to go out.
 *
 * Each one belongs to a particular picture, so the old ones are not noise to
 * be discarded in favour of the newest: a page that is holding the video back
 * to match them needs the whole run. Short all the same - a viewer that has
 * stopped draining has lost the connection, and the boxes it missed describe
 * pictures it will never show.
 */
constexpr size_t kMetaDepth = 8;

/* How often a viewer says what its RTP clock is doing. The page needs one
 * such pair to start drawing and one after every reconnect; a second is far
 * more often than either, and the message is forty bytes. */
constexpr auto kSyncPeriod = std::chrono::seconds(1);

/*
 * How long the connection thread sleeps when it has nothing to do.
 *
 * libpeer's receive is a non-blocking recvfrom, so the only way to notice an
 * incoming packet is to go round the loop and look. Once the connection is
 * up almost nothing comes in - a receiver report a few times a second, the
 * odd SCTP acknowledgement - so looking every millisecond is a thousand
 * wakeups a second to find nothing, on a box whose Linux side has one core
 * that the inference worker is also running on.
 *
 * Nothing waits on this timeout in the outgoing direction: a picture or a
 * set of boxes wakes the thread the moment it is queued. The timeout only
 * bounds how late an incoming packet is looked at, and nothing on this
 * connection has a deadline anywhere near it.
 */
constexpr auto kIdlePoll = std::chrono::milliseconds(10);

/*
 * Before the connection is up the loop is the thing making progress - ICE
 * connectivity checks and the DTLS handshake are both driven by going round
 * it - and the far side is waiting on each round trip. So that stretch keeps
 * the old cadence; it lasts a second or two, once.
 */
constexpr auto kHandshakePoll = std::chrono::milliseconds(1);

/*
 * How far behind the rest of the program a viewer runs.
 *
 * The Linux side of this chip has one core, and the inference worker and the
 * main loop are both on it. Those two have a deadline - a frame every 33 ms,
 * per channel - and a viewer does not: a picture that goes out a few
 * milliseconds later arrives inside a jitter buffer that is already tens of
 * milliseconds deep, and nobody can tell. So when both want the core at once
 * the viewer gives way.
 *
 * Niceness is per thread on Linux, and lowering it needs no privilege.
 */
constexpr int kViewerNice = 5;

/* Video is always 90 kHz, for both H.264 and H.265. */
constexpr uint64_t kVideoClockRate = 90000;

/* libpeer gathers candidates inside its event loop and reports them all at
 * once, so this is a bound on gathering, not a round trip to anywhere. */
constexpr int kOfferTimeoutMs = 3000;

/* An offer nobody ever answered is a browser that closed the tab. */
constexpr auto kAnswerGrace = std::chrono::seconds(30);

/*
 * The label the page opens its data channel with. The browser opens it, not
 * the box: DCEP stream numbers are split by DTLS role, even for the client
 * and odd for the server, and libpeer always opens on stream zero. Zero is
 * the browser's to use, so letting it do the opening is the only way the two
 * agree on a number.
 */
const char kMetaLabel[] = "ai";

using Clock = std::chrono::steady_clock;

/* True when the access unit starts with a parameter set rather than slice
 * data. RTSP sources put them in front of every keyframe; if one does not,
 * the browser has nothing to configure its decoder with and shows black. */
bool starts_with_parameter_set(const AccessUnit &au, MediaCodec codec)
{
	if (au.data.size() < 5)
		return false;
	/* Four byte start code, as the source guarantees. */
	uint8_t b = au.data[4];

	if (codec == CODEC_H265)
		return ((b >> 1) & 0x3f) >= 32 && ((b >> 1) & 0x3f) <= 34;
	return (b & 0x1f) == 7;
}

} /* namespace */

/* ------------------------------------------------------------------ */

class WebrtcViewer : public AuSink {
    public:
	WebrtcViewer(int id, unsigned ch, MediaCodec codec)
		: id_(id), ch_(ch), codec_(codec)
	{
	}

	~WebrtcViewer() override
	{
		shutdown();
	}

	int id() const { return id_; }
	unsigned channel() const { return ch_; }

	/** Build the connection and come back with a complete offer. */
	bool begin(std::string *offer_sdp);

	/*
	 * Handed over rather than applied here: setting the remote
	 * description walks the same ICE and DTLS state the connection
	 * thread is sitting in, so it is done by that thread, between two
	 * turns of the loop, where nothing else is looking.
	 */
	void set_answer(const std::string &sdp)
	{
		{
			std::lock_guard<std::mutex> g(answer_lock_);

			answer_ = sdp;
			answer_pending_ = true;
			answered_.store(true, std::memory_order_relaxed);
		}
		wake();
	}

	/** True once this session is only taking up a slot. */
	bool finished() const;

	/** Stop the thread and let go of the peer connection. Must not be
	 *  called until the tee has let go of this sink. */
	void shutdown();

	void on_au(const std::shared_ptr<const AccessUnit> &au) override;
	void on_meta(const std::shared_ptr<const std::string> &json) override;

    private:
	static void on_candidate(char *sdp, void *user);
	static void on_state(PeerConnectionState state, void *user);
	void run();
	/** Bring the connection thread round the loop now rather than at the
	 *  end of its sleep. */
	void wake();
	/** Sleep until woken or until the next turn is due. */
	void idle();
	void send_one(const AccessUnit &au);
	void send_meta();
	void send_sync();
	/** True once the page's channel is open and @sid_ is known. */
	bool find_sid();

	const int id_;
	const unsigned ch_;
	const MediaCodec codec_;

	PeerConnection *pc_ = nullptr;
	std::thread thread_;
	std::atomic<bool> running_ { false };

	/* Set by the connection thread, read by the main loop thread. */
	std::atomic<bool> streaming_ { false };
	std::atomic<PeerConnectionState> state_ { PEER_CONNECTION_NEW };

	std::mutex offer_lock_;
	std::condition_variable offer_cv_;
	std::string offer_;
	bool offer_ready_ = false;

	std::atomic<bool> answered_ { false };
	Clock::time_point offered_at_;

	std::mutex answer_lock_;
	std::string answer_;
	bool answer_pending_ = false;

	/*
	 * How the main loop thread brings this one round: anything that gives
	 * the connection thread work to do raises @woken_ and signals, so a
	 * picture never waits out a sleep.
	 */
	std::mutex wake_lock_;
	std::condition_variable wake_cv_;
	bool woken_ = false;

	std::mutex qlock_;
	std::deque<std::shared_ptr<const AccessUnit> > q_;

	/*
	 * A queue, because each result names the picture it belongs to and the
	 * page matches them up. Overwriting the one that had not gone out yet
	 * would take a picture's boxes away from it, not merely delay them.
	 */
	std::mutex mlock_;
	std::deque<std::shared_ptr<const std::string> > meta_;
	uint64_t meta_dropped_ = 0;

	/* Connection thread only: the stream the page's channel came in on,
	 * known once its open message has arrived. */
	bool have_sid_ = false;
	uint16_t sid_ = 0;

	/* Main loop thread only. */
	bool awaiting_key_ = true;
	bool warned_no_ps_ = false;
	uint64_t dropped_ = 0;

	/* Connection thread only. */
	bool have_base_ = false;
	uint64_t base_in_ = 0;
	uint64_t base_out_ = 0;
	uint64_t last_out_ = 0;

	/*
	 * The RTP clock, mirrored.
	 *
	 * libpeer takes its base from the first access unit it is given and
	 * never says what it arrived at, so the same sum is kept here to have
	 * a number to tell the page. The two agree because they start from the
	 * same access unit: libpeer only takes a base once the connection has
	 * completed, which is the same condition run() checks before calling
	 * send_one() at all, and both run on this thread.
	 */
	bool have_rtp_base_ = false;
	uint64_t rtp_base_us_ = 0;
	int64_t last_pts_ = 0;
	uint32_t last_rtp_ = 0;
	bool have_sent_ = false;
	/* Forces a sync message out rather than waiting for the next period:
	 * set when the mapping has just changed and the page's is now wrong. */
	bool sync_now_ = true;
	Clock::time_point sync_at_;
};

void WebrtcViewer::wake()
{
	{
		std::lock_guard<std::mutex> g(wake_lock_);
		woken_ = true;
	}
	wake_cv_.notify_one();
}

void WebrtcViewer::idle()
{
	/* Read once: the state can change under us, and either answer leads
	 * to a correct, merely differently timed, next turn. */
	const bool up = state_.load(std::memory_order_relaxed) ==
			PEER_CONNECTION_COMPLETED;
	std::unique_lock<std::mutex> g(wake_lock_);

	if (!woken_)
		wake_cv_.wait_for(g, up ? kIdlePoll : kHandshakePoll,
				  [this] { return woken_; });
	woken_ = false;
}

void WebrtcViewer::on_candidate(char *sdp, void *user)
{
	WebrtcViewer *self = static_cast<WebrtcViewer *>(user);

	/* Not trickle ICE: this fires once, with the whole local description
	 * in it, after gathering has finished. */
	std::lock_guard<std::mutex> g(self->offer_lock_);
	self->offer_ = sdp ? sdp : "";
	self->offer_ready_ = true;
	self->offer_cv_.notify_all();
}

void WebrtcViewer::on_state(PeerConnectionState state, void *user)
{
	WebrtcViewer *self = static_cast<WebrtcViewer *>(user);

	self->state_.store(state, std::memory_order_relaxed);
	self->streaming_.store(state == PEER_CONNECTION_COMPLETED,
			       std::memory_order_relaxed);
	printf("web: viewer %d on channel %u is %s\n", self->id_, self->ch_,
	       peer_connection_state_to_string(state));
}

bool WebrtcViewer::begin(std::string *offer_sdp)
{
	PeerConfiguration cfg;

	memset(&cfg, 0, sizeof(cfg));
	cfg.audio_codec = CODEC_NONE;
	cfg.video_codec = codec_;
	/* Asking for one here is what puts the application section in the
	 * offer; without it the page has nowhere to open its channel. */
	cfg.datachannel = DATA_CHANNEL_STRING;
	cfg.user_data = this;

	pc_ = peer_connection_create(&cfg);
	if (!pc_) {
		fprintf(stderr, "web: no peer connection for channel %u\n", ch_);
		return false;
	}
	peer_connection_oniceconnectionstatechange(pc_, on_state);
	peer_connection_onicecandidate(pc_, on_candidate);

	/* The loop has to be turning before the offer is asked for, because
	 * gathering happens inside it. */
	running_.store(true, std::memory_order_release);
	thread_ = std::thread(&WebrtcViewer::run, this);

	peer_connection_create_offer(pc_);

	std::unique_lock<std::mutex> g(offer_lock_);
	offer_cv_.wait_for(g, std::chrono::milliseconds(kOfferTimeoutMs),
			   [this] { return offer_ready_; });
	if (!offer_ready_) {
		fprintf(stderr, "web: channel %u gathered no candidates\n", ch_);
		return false;
	}
	*offer_sdp = offer_;
	offered_at_ = Clock::now();
	return true;
}

bool WebrtcViewer::finished() const
{
	switch (state_.load(std::memory_order_relaxed)) {
	case PEER_CONNECTION_CLOSED:
	case PEER_CONNECTION_FAILED:
	case PEER_CONNECTION_DISCONNECTED:
		return true;
	default:
		break;
	}
	/* A tab that was closed between the offer and the answer leaves a
	 * connection that will never go anywhere. */
	return !answered_.load(std::memory_order_relaxed) &&
	       Clock::now() - offered_at_ > kAnswerGrace;
}

void WebrtcViewer::shutdown()
{
	if (running_.exchange(false, std::memory_order_acq_rel)) {
		/* Otherwise the join waits out whatever is left of a sleep. */
		wake();
		if (thread_.joinable())
			thread_.join();
	}

	if (pc_) {
		peer_connection_close(pc_);
		peer_connection_destroy(pc_);
		pc_ = nullptr;
	}
	if (dropped_)
		printf("web: viewer %d dropped %llu access units\n", id_,
		       (unsigned long long)dropped_);
	if (meta_dropped_)
		printf("web: viewer %d dropped %llu sets of detections\n", id_,
		       (unsigned long long)meta_dropped_);
}

void WebrtcViewer::on_au(const std::shared_ptr<const AccessUnit> &au)
{
	/* Before the connection completes there is nowhere to put these, and
	 * whatever arrives in the meantime is stale by the time there is. */
	if (!streaming_.load(std::memory_order_relaxed)) {
		awaiting_key_ = true;
		return;
	}

	/*
	 * A decoder that starts mid picture shows garbage, and there is no
	 * way to ask an IP camera for a keyframe on demand, so a new viewer
	 * simply waits out the camera's own keyframe interval.
	 */
	if (awaiting_key_) {
		if (!au->key) {
			dropped_++;
			return;
		}
		if (!warned_no_ps_ && !starts_with_parameter_set(*au, codec_)) {
			warned_no_ps_ = true;
			fprintf(stderr,
				"web: channel %u keyframes carry no parameter "
				"sets; the browser may show nothing\n", ch_);
		}
		awaiting_key_ = false;
	}

	{
		std::lock_guard<std::mutex> g(qlock_);
		if (q_.size() >= kQueueDepth) {
			/* The network cannot keep up. Dropping from the middle
			 * of a sequence only produces broken pictures, so throw
			 * the lot away and start again at the next keyframe. */
			dropped_ += q_.size() + 1;
			q_.clear();
			awaiting_key_ = true;
			return;
		}
		q_.push_back(au);
	}
	wake();
}

void WebrtcViewer::on_meta(const std::shared_ptr<const std::string> &json)
{
	if (!streaming_.load(std::memory_order_relaxed))
		return;

	{
		std::lock_guard<std::mutex> g(mlock_);

		/* Drop-oldest, like the pictures: when the far side has
		 * stopped taking them, the newest are the ones with any chance
		 * of being useful. */
		while (meta_.size() >= kMetaDepth) {
			meta_.pop_front();
			meta_dropped_++;
		}
		meta_.push_back(json);
	}
	wake();
}

/*
 * Nowhere to send anything until the page has opened its channel, which it
 * does once the association is up. Until then the detections are simply
 * dropped - the video is the part that matters, and a browser that never
 * opens a channel is a browser that does not want them.
 */
bool WebrtcViewer::find_sid()
{
	if (have_sid_)
		return true;
	if (peer_connection_lookup_sid(pc_, kMetaLabel, &sid_) != 0)
		return false;
	have_sid_ = true;
	/* The page has only just appeared, so whatever it was told before it
	 * was listening, it did not hear. */
	sync_now_ = true;
	return true;
}

void WebrtcViewer::send_meta()
{
	/* Before anything is taken off the queue, so that a result is not
	 * thrown away for want of somewhere to send it that the next turn of
	 * the loop would have found. */
	if (!find_sid())
		return;

	for (;;) {
		std::shared_ptr<const std::string> json;

		{
			std::lock_guard<std::mutex> g(mlock_);
			if (meta_.empty())
				return;
			json = meta_.front();
			meta_.pop_front();
		}

		peer_connection_datachannel_send_sid(
			pc_, const_cast<char *>(json->c_str()), json->size(),
			sid_);
	}
}

/*
 * Tell the page where the RTP clock is.
 *
 * The boxes carry the access unit's own timestamp; what the page can read off
 * a video frame is an RTP timestamp. One pair of the two is all it needs to
 * work out the offset between them, and the offset only ever changes when
 * this viewer rebases - which is why this is sent by the viewer and not with
 * the boxes, which are built once and shared by every viewer at a different
 * point in its own session.
 */
void WebrtcViewer::send_sync()
{
	const Clock::time_point now = Clock::now();
	std::string json;

	if (!have_sent_)
		return;
	if (!sync_now_ && now - sync_at_ < kSyncPeriod)
		return;
	if (!find_sid())
		return;

	sync_now_ = false;
	sync_at_ = now;

	json = overlay_sync_json(last_pts_, last_rtp_);
	peer_connection_datachannel_send_sid(
		pc_, const_cast<char *>(json.c_str()), json.size(), sid_);
}

void WebrtcViewer::send_one(const AccessUnit &au)
{
	uint64_t ts;

	/*
	 * Timestamps are rebased so every session starts near zero: the
	 * source's own clock is whatever the camera felt like, and it jumps
	 * backwards when the stream reconnects.
	 */
	if (!have_base_ || au.ts < base_in_) {
		have_base_ = true;
		base_in_ = au.ts;
		base_out_ = last_out_;
		/* The page's pts to RTP mapping was built from the old base
		 * and would put every box on the wrong picture. */
		sync_now_ = true;
	}
	ts = base_out_ + (au.ts - base_in_);
	last_out_ = ts;

	if (!have_rtp_base_) {
		have_rtp_base_ = true;
		rtp_base_us_ = ts;
	}
	/* The same arithmetic libpeer is about to do, kept so there is a
	 * number to hand the page. Truncating division and a wrap at 32 bits,
	 * both deliberate: it has to match, not to be exact. */
	last_rtp_ = (uint32_t)(((ts - rtp_base_us_) * kVideoClockRate) /
			       1000000);
	last_pts_ = (int64_t)au.ts;
	have_sent_ = true;

	peer_connection_send_video(pc_, au.data.data(), au.data.size(), ts);
}

void WebrtcViewer::run()
{
	/* PRIO_PROCESS with a who of zero means this thread, not the process:
	 * what Linux calls a process id here is a thread id. */
	if (setpriority(PRIO_PROCESS, 0, kViewerNice) != 0)
		fprintf(stderr, "web: viewer %d could not step aside for the "
				"inference thread\n", id_);

	while (running_.load(std::memory_order_acquire)) {
		std::string answer;

		{
			std::lock_guard<std::mutex> g(answer_lock_);
			if (answer_pending_) {
				answer.swap(answer_);
				answer_pending_ = false;
			}
		}
		if (!answer.empty())
			peer_connection_set_remote_description(
				pc_, answer.c_str(), SDP_TYPE_ANSWER);

		peer_connection_loop(pc_);

		for (;;) {
			std::shared_ptr<const AccessUnit> au;
			{
				std::lock_guard<std::mutex> g(qlock_);
				if (q_.empty())
					break;
				au = q_.front();
				q_.pop_front();
			}
			if (streaming_.load(std::memory_order_relaxed))
				send_one(*au);
		}

		if (streaming_.load(std::memory_order_relaxed)) {
			/* Before the boxes: a page that has not been told
			 * where the RTP clock is cannot place them, and the
			 * first results arrive within a frame of the first
			 * picture. */
			send_sync();
			send_meta();
		}

		idle();
	}
}

/* ------------------------------------------------------------------ */

EgressDirect::EgressDirect(AuTee &tee, unsigned max_viewers)
	: tee_(tee), max_viewers_(max_viewers)
{
}

EgressDirect::~EgressDirect()
{
	stop();
}

void EgressDirect::set_codec(unsigned ch, MediaCodec codec)
{
	std::lock_guard<std::mutex> g(lock_);

	if (codecs_.size() <= ch)
		codecs_.resize(ch + 1, CODEC_NONE);
	codecs_[ch] = codec;
}

bool EgressDirect::start()
{
	if (started_)
		return true;
	if (peer_init() != 0) {
		fprintf(stderr, "web: peer_init failed\n");
		return false;
	}
	started_ = true;
	running_.store(true, std::memory_order_release);
	reaper_ = std::thread(&EgressDirect::reaper, this);
	return true;
}

void EgressDirect::stop()
{
	if (running_.exchange(false, std::memory_order_acq_rel))
		if (reaper_.joinable())
			reaper_.join();

	std::vector<std::unique_ptr<WebrtcViewer> > doomed;
	{
		std::lock_guard<std::mutex> g(lock_);
		doomed.swap(viewers_);
	}
	for (auto &v : doomed) {
		tee_.unsubscribe(v->channel(), v.get());
		v->shutdown();
	}
	doomed.clear();

	if (started_) {
		peer_deinit();
		started_ = false;
	}
}

bool EgressDirect::open(unsigned ch, int *id, std::string *offer_sdp)
{
	MediaCodec codec;
	int new_id;

	if (!started_)
		return false;

	{
		std::lock_guard<std::mutex> g(lock_);
		if (viewers_.size() >= max_viewers_) {
			fprintf(stderr, "web: %u viewers already, refusing\n",
				max_viewers_);
			return false;
		}
		codec = ch < codecs_.size() ? codecs_[ch] : CODEC_NONE;
		new_id = next_id_++;
	}
	if (codec != CODEC_H264 && codec != CODEC_H265) {
		fprintf(stderr, "web: channel %u is not streaming yet\n", ch);
		return false;
	}

	/* Built outside the lock: gathering candidates takes long enough that
	 * holding up every other request for it would be rude. */
	auto viewer = std::unique_ptr<WebrtcViewer>(
		new WebrtcViewer(new_id, ch, codec));
	if (!viewer->begin(offer_sdp)) {
		viewer->shutdown();
		return false;
	}

	WebrtcViewer *raw = viewer.get();
	{
		std::lock_guard<std::mutex> g(lock_);
		viewers_.push_back(std::move(viewer));
	}
	/* Subscribed last: until this call the tee has never heard of it. */
	tee_.subscribe(ch, raw);

	*id = new_id;
	printf("web: viewer %d watching channel %u\n", new_id, ch);
	return true;
}

bool EgressDirect::answer(int id, const std::string &sdp)
{
	std::lock_guard<std::mutex> g(lock_);

	for (auto &v : viewers_)
		if (v->id() == id) {
			v->set_answer(sdp);
			return true;
		}
	return false;
}

std::unique_ptr<WebrtcViewer> EgressDirect::detach(int id)
{
	std::lock_guard<std::mutex> g(lock_);

	for (auto it = viewers_.begin(); it != viewers_.end(); ++it)
		if ((*it)->id() == id) {
			std::unique_ptr<WebrtcViewer> v = std::move(*it);
			viewers_.erase(it);
			return v;
		}
	return nullptr;
}

void EgressDirect::close(int id)
{
	std::unique_ptr<WebrtcViewer> v = detach(id);

	if (!v)
		return;
	/*
	 * Order matters. Once unsubscribe() returns the tee is no longer
	 * holding this sink, and no publish can be part way through calling
	 * it, so the thread and the connection can be taken down.
	 */
	tee_.unsubscribe(v->channel(), v.get());
	v->shutdown();
	printf("web: viewer %d gone\n", id);
}

void EgressDirect::close_all()
{
	std::vector<std::unique_ptr<WebrtcViewer> > doomed;

	{
		std::lock_guard<std::mutex> g(lock_);
		doomed.swap(viewers_);
	}

	/* Same order as close(): off the tee first, so that no publish can be
	 * part way through the sink when its thread is joined. */
	for (auto &v : doomed) {
		tee_.unsubscribe(v->channel(), v.get());
		v->shutdown();
	}

	if (!doomed.empty())
		printf("web: %u viewer(s) dropped, the channels have changed\n",
		       (unsigned)doomed.size());

	/*
	 * The codecs go too. They are indexed by channel number, and the
	 * channel that number refers to may be a different camera, or gone
	 * altogether, by the time the next viewer asks - in which case
	 * open() would hand out an offer for the wrong format and the browser
	 * would show nothing. An empty table means "not streaming yet", which
	 * is true until the new pipeline reports in.
	 */
	{
		std::lock_guard<std::mutex> g(lock_);
		codecs_.clear();
	}
}

unsigned EgressDirect::viewers() const
{
	std::lock_guard<std::mutex> g(lock_);

	return (unsigned)viewers_.size();
}

void EgressDirect::reaper()
{
	while (running_.load(std::memory_order_acquire)) {
		std::vector<int> doomed;

		{
			std::lock_guard<std::mutex> g(lock_);
			for (auto &v : viewers_)
				if (v->finished())
					doomed.push_back(v->id());
		}
		for (int id : doomed)
			close(id);

		for (int i = 0; i < 10 &&
				running_.load(std::memory_order_acquire); i++)
			usleep(100000);
	}
}
