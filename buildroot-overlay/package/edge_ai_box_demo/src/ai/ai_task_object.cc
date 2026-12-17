/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cstdio>

#include "ai_task_object.h"

ObjectTask::ObjectTask(const char *kmodel, const std::vector<int> &classes,
		       const char *label, float obj_thresh, float nms_thresh,
		       unsigned src_w, unsigned src_h, int debug_mode)
	: label_(label), src_w_(src_w), src_h_(src_h)
{
	FrameCHWSize shape;

	shape.channel = 3;
	shape.height = src_h;
	shape.width = src_w;

	od_.reset(new ObjectDetection(kmodel, obj_thresh, nms_thresh, shape,
				      debug_mode));
	od_->keep_classes(classes);
}

void ObjectTask::pre(nncase::runtime::runtime_tensor &in)
{
	od_->pre_process(in);
}

void ObjectTask::infer()
{
	od_->inference();
}

void ObjectTask::post(std::vector<AIBox> &out)
{
	FrameSize size;

	size.width = src_w_;
	size.height = src_h_;

	raw_.clear();
	od_->post_process(size, raw_);

	out.clear();
	out.reserve(raw_.size());
	for (size_t i = 0; i < raw_.size(); i++) {
		const char *name = ObjectDetection::class_name(raw_[i].cls);
		AIBox b;

		b.x = raw_[i].bbox.x;
		b.y = raw_[i].bbox.y;
		b.w = raw_[i].bbox.w;
		b.h = raw_[i].bbox.h;
		b.score = raw_[i].score;
		b.cls = raw_[i].cls;
		b.nkps = 0;
		/* What the box is, drawn above it the way a plate number is. */
		if (name)
			snprintf(b.text, sizeof(b.text), "%s", name);
		else
			snprintf(b.text, sizeof(b.text), "class %d",
				 raw_[i].cls);
		out.push_back(b);
	}
}
