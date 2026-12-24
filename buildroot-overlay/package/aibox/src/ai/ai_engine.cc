/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <chrono>

#include <nncase/runtime/runtime_tensor.h>

#include "ai_dmabuf.h"
#include "ai_engine.h"

namespace hrt = nncase::runtime::host_runtime_tensor;
using nncase::runtime::runtime_tensor;

static double now_seconds(void)
{
	return std::chrono::duration<double>(
		       std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

AIEngine::AIEngine()
{
}

AIEngine::~AIEngine()
{
	stop();
	if (ai2d_fd_ >= 0)
		close(ai2d_fd_);
}

/* Written by the worker, read by whoever prints statistics. A stale read
 * costs a wrong line of output and nothing else. */
bool AIEngine::zero_copy() const
{
	return zero_copy_;
}

bool AIEngine::add_channel(unsigned ch, unsigned w, unsigned h, unsigned c,
			   AITaskFactory make)
{
	std::lock_guard<std::mutex> guard(lock_);

	if (ch >= AI_MAX_CHANNELS || !make)
		return false;

	Chan &cc = chans_[ch];

	cc.make = std::move(make);
	cc.task.reset();
	cc.name = "pending";
	cc.w = w;
	cc.h = h;
	cc.c = c;
	cc.task_failed = false;
	cc.bufs.clear();
	cc.waiting.clear();
	cc.inflight = -1;
	cc.done.clear();
	cc.result.clear();
	cc.result_pts = 0;
	cc.seq = 0;
	memset(&cc.st, 0, sizeof(cc.st));
	cc.copy_tensor_ready = false;
	cc.alive = true;
	return true;
}

bool AIEngine::add_buffer(unsigned ch, unsigned slot, int dmabuf_fd, void *map,
			  size_t size)
{
	std::lock_guard<std::mutex> guard(lock_);

	if (ch >= AI_MAX_CHANNELS || !chans_[ch].alive)
		return false;

	Chan &c = chans_[ch];
	const size_t need = (size_t)c.w * c.h * c.c;

	if (size < need || map == nullptr) {
		fprintf(stderr,
			"AI channel %u slot %u: buffer is %zu bytes, a %ux%ux%u frame needs %zu\n",
			ch, slot, size, c.w, c.h, c.c, need);
		return false;
	}

	if (c.bufs.size() <= slot)
		c.bufs.resize(slot + 1);

	Buf &b = c.bufs[slot];

	b.fd = dmabuf_fd;
	b.map = map;
	b.size = size;
	b.ready = false;
	/* The import and the tensor that wraps it are the worker's to make. */
	return true;
}

void AIEngine::drop_channel(unsigned ch)
{
	std::unique_lock<std::mutex> guard(lock_);

	if (ch >= AI_MAX_CHANNELS || !chans_[ch].alive)
		return;

	Chan &c = chans_[ch];

	c.alive = false;
	c.waiting.clear();
	/* The worker may be inside this channel's model right now, and
	 * everything it is holding - the task, the tensor, the memory behind
	 * it - is about to go away. */
	while (c.inflight >= 0)
		idle_cv_.wait(guard);

	for (size_t i = 0; i < c.bufs.size(); i++) {
		if (c.bufs[i].ready && ai2d_fd_ >= 0)
			ai2d_dmabuf_release(ai2d_fd_, c.bufs[i].fd);
		c.bufs[i].tensor = runtime_tensor();
	}
	c.bufs.clear();
	c.done.clear();
	c.result.clear();
	c.result_pts = 0;
	c.copy_tensor = runtime_tensor();
	c.copy_tensor_ready = false;
	c.task.reset();
	c.make = nullptr;
	c.name = "pending";
}

bool AIEngine::start()
{
	{
		std::lock_guard<std::mutex> guard(lock_);

		if (running_)
			return true;
		running_ = true;
	}
	thread_ = std::thread(&AIEngine::worker, this);
	return true;
}

void AIEngine::stop()
{
	{
		std::lock_guard<std::mutex> guard(lock_);

		if (!running_)
			return;
		running_ = false;
	}
	work_cv_.notify_all();
	if (thread_.joinable())
		thread_.join();
}

void AIEngine::offer(unsigned ch, unsigned slot, int64_t pts)
{
	{
		std::lock_guard<std::mutex> guard(lock_);

		if (ch >= AI_MAX_CHANNELS || !chans_[ch].alive)
			return;

		Chan &c = chans_[ch];

		if (slot >= c.bufs.size())
			return;

		/*
		 * How many frames may wait. Three buffers are spoken for at
		 * any moment - one in the worker, one finished and not yet
		 * handed back, one that has to stay free or
		 * kd_vpss_put_frame() refuses the whole frame, every leg of
		 * it, display included. Three buffers would leave room for one,
		 * which is a mailbox; what the player gives leaves a queue, and a
		 * queue rides out an uneven delivery instead of throwing the frame
		 * away. What it has to be long enough for is a burst of three
		 * arriving within a few milliseconds of each other, which is what a
		 * channel does after it has gone quiet for a moment.
		 */
		size_t depth = c.bufs.size() > 4 ? c.bufs.size() - 3 : 1;

		/* Drop-oldest. The frame that loses goes back to the caller
		 * through reclaim() like any other, so no slot is stranded. */
		while (c.waiting.size() >= depth) {
			c.done.push_back(c.waiting.front().slot);
			c.waiting.pop_front();
			c.st.dropped++;
		}
		c.waiting.push_back(Queued { slot, pts });
	}
	work_cv_.notify_one();
}

bool AIEngine::reclaim(unsigned ch, unsigned *slot)
{
	std::lock_guard<std::mutex> guard(lock_);

	if (ch >= AI_MAX_CHANNELS || chans_[ch].done.empty())
		return false;

	*slot = chans_[ch].done.back();
	chans_[ch].done.pop_back();
	return true;
}

void AIEngine::latest(unsigned ch, std::vector<AIBox> *out, uint64_t *seq,
		      int64_t *pts)
{
	std::lock_guard<std::mutex> guard(lock_);

	if (ch >= AI_MAX_CHANNELS) {
		out->clear();
		*seq = 0;
		*pts = 0;
		return;
	}
	*out = chans_[ch].result;
	*seq = chans_[ch].seq;
	*pts = chans_[ch].result_pts;
}

void AIEngine::get_stats(unsigned ch, AIStats *out)
{
	std::lock_guard<std::mutex> guard(lock_);

	if (ch >= AI_MAX_CHANNELS)
		memset(out, 0, sizeof(*out));
	else
		*out = chans_[ch].st;
}

std::string AIEngine::task_name(unsigned ch)
{
	std::lock_guard<std::mutex> guard(lock_);

	if (ch >= AI_MAX_CHANNELS)
		return "none";
	return chans_[ch].name;
}

/*
 * Hand every imported buffer back to AI2D, to be imported again on next use.
 *
 * Opening /dev/k230-ai2d resets the list of imported buffers the driver keeps
 * per device rather than per open file. Anything imported before such an open
 * is no longer on any list: it can never be found to be released, and the
 * memory behind it stays attached to the AI2D device until the process exits.
 * Loading a model opens that device from inside the runtime, so every import
 * that is live at that moment is lost - measured at about 680 KB per channel
 * per rebuild.
 *
 * So nothing is left imported across a model load. Re-importing costs one
 * ioctl per buffer on the next frame.
 *
 * Worker thread only, and only where no inference is in flight: the tensors
 * dropped here are the ones the models read from.
 */
void AIEngine::unimport_all()
{
	std::lock_guard<std::mutex> guard(lock_);

	if (ai2d_fd_ < 0)
		return;

	for (unsigned ch = 0; ch < AI_MAX_CHANNELS; ch++) {
		Chan &c = chans_[ch];

		for (size_t i = 0; i < c.bufs.size(); i++) {
			if (!c.bufs[i].ready)
				continue;
			ai2d_dmabuf_release(ai2d_fd_, c.bufs[i].fd);
			c.bufs[i].tensor = runtime_tensor();
			c.bufs[i].ready = false;
		}
	}
}

/*
 * Build the channel's model. Worker thread, channel pinned, lock not held -
 * loading a kmodel takes long enough that holding it would stall every offer
 * in the process.
 */
bool AIEngine::build_task(unsigned ch, Chan &c)
{
	std::unique_ptr<AITask> t;

	unimport_all();

	try {
		t = c.make();
	} catch (const std::exception &e) {
		fprintf(stderr, "AI channel %u: loading the model failed: %s\n",
			ch, e.what());
		return false;
	} catch (...) {
		fprintf(stderr, "AI channel %u: loading the model failed\n", ch);
		return false;
	}

	if (!t) {
		fprintf(stderr, "AI channel %u: no model\n", ch);
		return false;
	}

	/*
	 * The scale engine was configured from the same numbers, so a mismatch
	 * means the two were set up from different ideas of the frame and the
	 * model would read past the end of it.
	 */
	if (t->want_width() != c.w || t->want_height() != c.h ||
	    t->want_channels() != c.c) {
		fprintf(stderr,
			"AI channel %u: model %s wants %ux%ux%u but the channel produces %ux%ux%u\n",
			ch, t->name(), t->want_width(), t->want_height(),
			t->want_channels(), c.w, c.h, c.c);
		return false;
	}

	{
		std::lock_guard<std::mutex> guard(lock_);

		c.name = t->name();
	}
	c.task = std::move(t);
	printf("AI channel %u: %s, %ux%u\n", ch, c.name.c_str(), c.w, c.h);
	return true;
}

/*
 * The tensor the model reads this frame from.
 *
 * On the first use of a buffer this imports it into AI2D and wraps it where it
 * lies, so from then on there is nothing to do per frame. If that fails
 * anywhere the engine gives up on the idea for good and falls back to copying
 * into a tensor of its own - slower, but the channel keeps running.
 */
runtime_tensor *AIEngine::input_for(Chan &c, unsigned slot)
{
	Buf &b = c.bufs[slot];
	const size_t need = (size_t)c.w * c.h * c.c;
	const nncase::dims_t shape{ 1, (size_t)c.c, (size_t)c.h,
				    (size_t)c.w };

	if (b.ready)
		return &b.tensor;

	while (zero_copy_) {
		uintptr_t phys = 0;

		if (ai2d_fd_ < 0) {
			ai2d_fd_ = ai2d_dmabuf_open();
			if (ai2d_fd_ < 0)
				break;
		}

		if (ai2d_dmabuf_phys(ai2d_fd_, b.fd, &phys) != 0)
			break;

		gsl::span<gsl::byte> span(
			reinterpret_cast<gsl::byte *>(b.map), need);
		auto t = hrt::create(nncase::typecode_t::dt_uint8, shape, span,
				     false, hrt::pool_shared, phys);

		if (!t.is_ok()) {
			fprintf(stderr,
				"AI: wrapping an imported buffer as a tensor failed\n");
			ai2d_dmabuf_release(ai2d_fd_, b.fd);
			break;
		}

		b.tensor = t.unwrap();
		b.ready = true;
		if (!zero_copy_said) {
			zero_copy_said = true;
			printf("AI: frames go to the KPU where they lie, no copy\n");
		}
		return &b.tensor;
	}

	if (zero_copy_) {
		zero_copy_ = false;
		fprintf(stderr,
			"AI: cannot point the KPU at the scale engine's buffers, "
			"copying every frame instead\n");
	}

	if (!c.copy_tensor_ready) {
		auto t = hrt::create(nncase::typecode_t::dt_uint8, shape,
				     hrt::pool_shared);

		if (!t.is_ok())
			return nullptr;
		c.copy_tensor = t.unwrap();
		c.copy_tensor_ready = true;
	}

	/*
	 * One pass over the frame with the CPU, out of memory with no cache
	 * behind it. This is the slow way and it is here only so that a failed
	 * import degrades instead of stopping the channel.
	 */
	auto host = c.copy_tensor.impl()
			    ->to_host()
			    .unwrap()
			    ->buffer()
			    .as_host()
			    .unwrap()
			    .map(nncase::runtime::map_access_::map_write)
			    .unwrap()
			    .buffer();

	memcpy(reinterpret_cast<char *>(host.data()), b.map,
	       need < b.size ? need : b.size);
	hrt::sync(c.copy_tensor, nncase::runtime::sync_op_t::sync_write_back,
		  true)
		.expect("syncing the AI input tensor failed");
	return &c.copy_tensor;
}

/*
 * The three stages, timed apart. The lock is not held for any of them: the
 * channel is pinned by @inflight while this runs, which is what drop_channel()
 * waits on.
 */
bool AIEngine::run_one(unsigned ch, Chan &c, unsigned slot,
		       std::vector<AIBox> *out, double *pre_ms,
		       double *infer_ms, double *post_ms)
{
	if (!c.task) {
		if (c.task_failed)
			return false;
		if (!build_task(ch, c)) {
			c.task_failed = true;
			return false;
		}
	}

	const double t0 = now_seconds();
	runtime_tensor *in = input_for(c, slot);

	if (in == nullptr)
		return false;

	c.task->pre(*in);

	const double t1 = now_seconds();

	c.task->infer();

	const double t2 = now_seconds();

	c.task->post(*out);

	const double t3 = now_seconds();

	*pre_ms = (t1 - t0) * 1e3;
	*infer_ms = (t2 - t1) * 1e3;
	*post_ms = (t3 - t2) * 1e3;
	return true;
}

void AIEngine::worker()
{
	std::vector<AIBox> out;

	for (;;) {
		std::unique_lock<std::mutex> guard(lock_);
		unsigned ch = 0;
		bool found = false;

		/* Before looking for work rather than only when there is
		 * none. The queues are normally full, so draining them would
		 * hold stop() up by one inference per frame still queued. */
		if (!running_)
			return;

		/*
		 * Round robin from wherever the last frame came from. Scanning
		 * from channel 0 every time would let a busy low-numbered
		 * channel keep the KPU to itself.
		 */
		for (unsigned i = 0; i < AI_MAX_CHANNELS; i++) {
			const unsigned n = (rr_ + i) % AI_MAX_CHANNELS;

			if (chans_[n].alive && !chans_[n].waiting.empty()) {
				ch = n;
				found = true;
				break;
			}
		}

		if (!found) {
			work_cv_.wait_for(guard, std::chrono::milliseconds(50));
			continue;
		}

		rr_ = (ch + 1) % AI_MAX_CHANNELS;

		Chan &c = chans_[ch];
		const unsigned slot = c.waiting.front().slot;
		const int64_t pts = c.waiting.front().pts;

		c.waiting.pop_front();
		c.inflight = (int)slot;
		guard.unlock();

		double pre_ms = 0, infer_ms = 0, post_ms = 0;
		bool ok;

		out.clear();
		try {
			ok = run_one(ch, c, slot, &out, &pre_ms, &infer_ms,
				     &post_ms);
		} catch (const std::exception &e) {
			fprintf(stderr, "AI channel %u: %s\n", ch, e.what());
			ok = false;
		} catch (...) {
			fprintf(stderr, "AI channel %u failed\n", ch);
			ok = false;
		}

		guard.lock();
		if (ok) {
			c.result.swap(out);
			c.result_pts = pts;
			c.seq++;
			c.st.done++;
			c.st.boxes = c.result.size();
			c.st.boxes_total += c.result.size();
			c.st.pre_ms += pre_ms;
			c.st.infer_ms += infer_ms;
			c.st.post_ms += post_ms;
			if (pre_ms > c.st.pre_max)
				c.st.pre_max = pre_ms;
			if (infer_ms > c.st.infer_max)
				c.st.infer_max = infer_ms;
			if (post_ms > c.st.post_max)
				c.st.post_max = post_ms;
		}
		c.done.push_back(slot);
		c.inflight = -1;
		guard.unlock();
		idle_cv_.notify_all();
	}
}
