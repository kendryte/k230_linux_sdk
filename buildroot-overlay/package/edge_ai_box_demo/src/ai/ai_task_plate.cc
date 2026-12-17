/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ai_task_plate.h"

namespace hrt = nncase::runtime::host_runtime_tensor;
using nncase::runtime::map_access_;

PlateTask::PlateTask(const char *kmodel, const char *reco_kmodel,
		     float obj_thresh, float nms_thresh, unsigned src_w,
		     unsigned src_h, int debug_mode)
	: src_w_(src_w), src_h_(src_h), debug_mode_(debug_mode)
{
	FrameCHWSize shape;

	shape.channel = 3;
	shape.height = src_h;
	shape.width = src_w;

	pd_.reset(new PlateDetection(kmodel, obj_thresh, nms_thresh, shape,
				     debug_mode));

	if (reco_kmodel && reco_kmodel[0])
		reco_.reset(new PlateReco(reco_kmodel, 74, debug_mode));
}

void PlateTask::pre(nncase::runtime::runtime_tensor &in)
{
	pd_->pre_process(in);
}

void PlateTask::infer()
{
	pd_->inference();
}

void PlateTask::post(std::vector<AIBox> &out)
{
	FrameSize size;

	size.width = src_w_;
	size.height = src_h_;

	raw_.clear();
	pd_->post_process(size, raw_);

	out.clear();
	out.resize(raw_.size());

	/* The recognition stage reads the plate out of the same BGR image
	 * the detector consumed, which is still sitting in its input
	 * tensor. Corners are in frame pixels; map them into tensor
	 * pixels, which the stretch resize makes a plain scale. The tensor
	 * is handed over whole - recognize() maps it itself, so that no
	 * mapping is alive while the model runs. */
	unsigned nw = 0, nh = 0;

	if (reco_ && !raw_.empty())
		pd_->net_size(&nw, &nh);

	for (size_t i = 0; i < raw_.size(); i++) {
		AIBox b;

		b.x = raw_[i].bbox.x;
		b.y = raw_[i].bbox.y;
		b.w = raw_[i].bbox.w;
		b.h = raw_[i].bbox.h;
		b.score = raw_[i].score;
		b.cls = -1;
		/* Four plate corners in the keypoint slots, for a recognition
		 * stage's perspective crop; the drawn box is the enclosing
		 * rectangle of these. */
		b.nkps = 4;
		for (unsigned k = 0; k < 8; k++)
			b.kps[k] = raw_[i].corners.points[k];

		if (reco_ && i < 4) { /* a frame full of plates is not worth it */
			float c[8];

			for (unsigned k = 0; k < 4; k++) {
				c[2 * k] = b.kps[2 * k] * ((float)nw / src_w_);
				c[2 * k + 1] = b.kps[2 * k + 1] *
					       ((float)nh / src_h_);
			}
			std::string s;
			ScopedTiming st("PlateReco", debug_mode_);

			if (reco_->recognize(pd_->net_input(), nw, nh, c, s))
				snprintf(b.text, sizeof(b.text), "%s",
					 s.c_str());
		}
		out[i] = b;
	}
}
