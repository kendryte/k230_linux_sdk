/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ai_task_person.h"

PersonTask::PersonTask(const char *kmodel, float obj_thresh, float nms_thresh,
		       unsigned src_w, unsigned src_h, int debug_mode)
	: src_w_(src_w), src_h_(src_h)
{
	FrameCHWSize shape;

	shape.channel = 3;
	shape.height = src_h;
	shape.width = src_w;

	pd_.reset(new PersonDetection(kmodel, obj_thresh, nms_thresh, shape,
				      debug_mode));
}

void PersonTask::pre(nncase::runtime::runtime_tensor &in)
{
	pd_->pre_process(in);
}

void PersonTask::infer()
{
	pd_->inference();
}

void PersonTask::post(std::vector<AIBox> &out)
{
	FrameSize size;

	size.width = src_w_;
	size.height = src_h_;

	raw_.clear();
	pd_->post_process(size, raw_);

	out.clear();
	out.reserve(raw_.size());
	for (size_t i = 0; i < raw_.size(); i++) {
		AIBox b;

		b.x = raw_[i].bbox.x;
		b.y = raw_[i].bbox.y;
		b.w = raw_[i].bbox.w;
		b.h = raw_[i].bbox.h;
		b.score = raw_[i].score;
		/* One class, so there is nothing for a class number to tell
		 * apart. The name is still written over the box: the object
		 * task labels the people it finds, and two channels side by
		 * side where only one of them captions its boxes reads as the
		 * other one having failed. */
		b.cls = -1;
		b.nkps = 0;
		snprintf(b.text, sizeof(b.text), "person");
		out.push_back(b);
	}
}
