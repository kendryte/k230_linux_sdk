/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ai_task_face.h"

FaceTask::FaceTask(const char *kmodel, float obj_thresh, float nms_thresh,
		   unsigned src_w, unsigned src_h, int debug_mode)
	: src_w_(src_w), src_h_(src_h)
{
	FrameCHWSize shape;

	shape.channel = 3;
	shape.height = src_h;
	shape.width = src_w;

	fd_.reset(new FaceDetection(kmodel, obj_thresh, nms_thresh, shape,
				    debug_mode));
}

void FaceTask::pre(nncase::runtime::runtime_tensor &in)
{
	fd_->pre_process(in);
}

void FaceTask::infer()
{
	fd_->inference();
}

void FaceTask::post(std::vector<AIBox> &out)
{
	FrameSize size;

	size.width = src_w_;
	size.height = src_h_;

	raw_.clear();
	fd_->post_process(size, raw_);

	out.clear();
	out.reserve(raw_.size());
	for (size_t i = 0; i < raw_.size(); i++) {
		AIBox b;

		b.x = raw_[i].bbox.x;
		b.y = raw_[i].bbox.y;
		b.w = raw_[i].bbox.w;
		b.h = raw_[i].bbox.h;
		b.score = raw_[i].score;
		b.cls = -1;
		b.nkps = 5;
		for (unsigned k = 0; k < 10; k++)
			b.kps[k] = raw_[i].sparse_kps.points[k];
		out.push_back(b);
	}
}
