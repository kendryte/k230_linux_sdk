/*
 * One thread, one KPU, any number of channels.
 *
 * The KPU is a single core that runs one model at a time, so there is exactly
 * one worker thread here no matter how many channels are on. More threads
 * would not buy throughput - they would queue on the same hardware - and
 * would make it impossible to say which channel a stall belongs to.
 *
 * Each channel keeps a short queue, as deep as its buffer count allows - two
 * frames at the five buffers the player gives it. A frame offered when the
 * queue is full pushes the oldest one out: the box is meant to show what is in
 * front of the camera now, and a backlog of inference on frames that are
 * already off the screen is worse than useless. The dropped frame is handed
 * straight back.
 *
 * Nothing in here calls libvpss. The main thread offers a slot and later takes
 * it back through reclaim(); the worker only ever reads the memory behind it.
 * That keeps every scale-engine call on one thread without needing to know
 * whether libvpss would have tolerated otherwise.
 *
 * The other half of that bargain: nothing nncase owns is built anywhere but
 * the worker. A channel is registered with a factory rather than a model, and
 * the worker calls it the first time that channel has a frame. So models,
 * tensors and dmabuf imports are all created, used and destroyed on the same
 * thread, which is how the vendor demos use the runtime and not something
 * worth testing the limits of.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AI_ENGINE_H
#define AI_ENGINE_H

#include <stdint.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ai_task.h"

/* Enough for the four the box is aimed at, with room to spare. */
#define AI_MAX_CHANNELS 8

struct AIStats {
	uint64_t done; /* frames inferred */
	uint64_t dropped; /* frames replaced in the mailbox */
	uint64_t boxes; /* detections in the most recent result */
	uint64_t boxes_total; /* detections since the start */
	double pre_ms, infer_ms, post_ms; /* totals */
	double pre_max, infer_max, post_max;
};

/* Builds the model. Called once, on the worker thread. Returning null or
 * throwing takes the channel out of inference and says so. */
typedef std::function<std::unique_ptr<AITask>()> AITaskFactory;

class AIEngine {
    public:
	AIEngine();
	~AIEngine();

	/* Whether frames reach the KPU without being copied. Only meaningful
	 * once inference has actually started; false means the dmabuf import
	 * failed and every frame costs one pass over it with the CPU. */
	bool zero_copy() const;

	/**
	 * Register channel @ch, to be fed @w x @h x @c planar frames.
	 *
	 * The size is given here rather than asked of the model because the
	 * caller has already configured the scale engine for it; the model is
	 * checked against it when it is built. Each channel brings its own
	 * factory, so two channels can run different models at different input
	 * sizes - which is the point of the interface.
	 */
	bool add_channel(unsigned ch, unsigned w, unsigned h, unsigned c,
			 AITaskFactory make);

	/**
	 * Tell the engine about one of the channel's scale-engine buffers.
	 *
	 * Called once per buffer at setup. @map is the CPU mapping - needed
	 * even on the zero-copy path, because nncase wants a host view to go
	 * with the physical address.
	 */
	bool add_buffer(unsigned ch, unsigned slot, int dmabuf_fd, void *map,
			size_t size);

	/**
	 * Take the channel out of service.
	 *
	 * Waits for any frame of that channel still in the worker, so once
	 * this returns the caller can hand its buffers back to the scale
	 * engine and free them. Slots the engine was holding are not released
	 * here - the caller's own bookkeeping still says they are held, and
	 * releasing them is its job.
	 */
	void drop_channel(unsigned ch);

	bool start();
	void stop();

	/**
	 * Offer slot @slot of channel @ch for inference.
	 *
	 * @pts rides along to the result and identifies the picture the frame
	 * came from. It is whatever the caller put into the pipeline - the
	 * access unit's own timestamp - and is not interpreted here.
	 *
	 * Never blocks and never fails: if the queue was already full the
	 * oldest frame in it is dropped in favour of this one and comes back
	 * through reclaim(), so the caller gets every slot back exactly once
	 * either way.
	 */
	void offer(unsigned ch, unsigned slot, int64_t pts);

	/**
	 * Take back one slot the engine has finished with.
	 *
	 * Call in a loop until it returns false. A slot comes back whether it
	 * was inferred or dropped.
	 */
	bool reclaim(unsigned ch, unsigned *slot);

	/**
	 * The most recent detections for a channel.
	 *
	 * @seq counts completed inferences, so a caller that only wants to act
	 * on new results can compare it with what it saw last time.
	 *
	 * @pts is the timestamp of the picture these boxes describe, as it was
	 * given to offer(). It is what lets a viewer put the boxes on the frame
	 * they belong to rather than on whatever is on screen when they arrive:
	 * inference runs behind the picture and skips frames, so the two are
	 * not the same. Zero before the first result.
	 */
	void latest(unsigned ch, std::vector<AIBox> *out, uint64_t *seq,
		    int64_t *pts);

	void get_stats(unsigned ch, AIStats *out);
	std::string task_name(unsigned ch);

    private:
	struct Buf {
		int fd = -1;
		void *map = nullptr;
		size_t size = 0;
		nncase::runtime::runtime_tensor tensor;
		bool ready = false; /* wrapped, no copy needed */
	};

	/* A frame waiting its turn, and which picture it is. */
	struct Queued {
		unsigned slot;
		int64_t pts;
	};

	struct Chan {
		AITaskFactory make;
		std::unique_ptr<AITask> task;
		std::string name = "pending";
		unsigned w = 0, h = 0, c = 0;
		bool task_failed = false;
		std::vector<Buf> bufs;
		std::deque<Queued> waiting; /* queued for the worker, oldest first */
		int inflight = -1; /* in the worker right now */
		std::vector<unsigned> done; /* finished, not yet reclaimed */
		std::vector<AIBox> result;
		int64_t result_pts = 0; /* the picture @result describes */
		uint64_t seq = 0;
		AIStats st = {};
		bool alive = false;
		/* Only used when the dmabuf import failed: one tensor the
		 * frame is copied into, reused for every frame. */
		nncase::runtime::runtime_tensor copy_tensor;
		bool copy_tensor_ready = false;
	};

	void worker();
	void unimport_all();
	bool build_task(unsigned ch, Chan &c);
	nncase::runtime::runtime_tensor *input_for(Chan &c, unsigned slot);
	bool run_one(unsigned ch, Chan &c, unsigned slot,
		     std::vector<AIBox> *out, double *pre_ms, double *infer_ms,
		     double *post_ms);

	Chan chans_[AI_MAX_CHANNELS];
	std::mutex lock_;
	std::condition_variable work_cv_; /* worker waits on this */
	std::condition_variable idle_cv_; /* drop_channel waits on this */
	std::thread thread_;
	bool running_ = false;
	unsigned rr_ = 0; /* round robin cursor, so no channel starves */
	/* Worker-thread only, no lock: opened on the first import. */
	int ai2d_fd_ = -1;
	bool zero_copy_ = true;
	bool zero_copy_said = false;
};

#endif /* AI_ENGINE_H */
