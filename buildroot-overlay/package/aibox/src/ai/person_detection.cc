/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include <algorithm>
#include <cstdio>

#include "person_detection.h"

namespace {

/*
 * The YOLOv5 anchor table, in model input pixels. These belong to the kmodel,
 * not to this file: a model trained with a different table decodes to boxes of
 * the wrong size here, and nothing about the output tensors says so.
 */
const float kAnchors8[3][2] = { { 10, 13 }, { 16, 30 }, { 33, 23 } };
const float kAnchors16[3][2] = { { 30, 61 }, { 62, 45 }, { 59, 119 } };
const float kAnchors32[3][2] = { { 116, 90 }, { 156, 198 }, { 373, 326 } };

const int kStrides[3] = { 8, 16, 32 };
const float (*const kAnchors[3])[2] = { kAnchors8, kAnchors16, kAnchors32 };

const int kAnchorsPerCell = 3;
/* Four box numbers, an objectness, and one class score. */
const int kNumbersPerAnchor = 6;

/* As in object_detection.cc: suppression is quadratic, and a low threshold
 * over twenty-five thousand anchors can leave far more boxes than a frame this
 * box is built for would ever hold. */
const size_t kMaxCandidates = 200;

/* YOLOv5 was trained on grey padding, not on the ImageNet mean the face
 * detector uses. */
const float kPadRGB[3] = { 114, 114, 114 };

bool by_score(const PersonDetectionInfo &a, const PersonDetectionInfo &b)
{
	return a.score > b.score;
}

int elements(const std::vector<int> &shape)
{
	int n = 1;

	for (size_t i = 0; i < shape.size(); i++)
		n *= shape[i];

	return n;
}

} /* namespace */

PersonDetection::PersonDetection(const char *kmodel_file, float obj_thresh,
				 float nms_thresh, FrameCHWSize isp_shape,
				 int debug_mode)
	: AIBase(kmodel_file, "PersonDetection", debug_mode),
	  obj_thresh_(obj_thresh), nms_thresh_(nms_thresh), usable_(true)
{
	model_name_ = "PersonDetection";

	net_w_ = input_shapes_[0][3];
	net_h_ = input_shapes_[0][2];

	/*
	 * Which output carries which stride is matched by size rather than
	 * assumed to be tensor order. The three differ by a factor of four in
	 * length, so the match is unambiguous, and getting it wrong the other
	 * way would decode every box against the wrong anchors - boxes of
	 * plausible shape in the wrong places, with nothing logged.
	 */
	for (int i = 0; i < 3; i++) {
		const int gw = net_w_ / kStrides[i];
		const int gh = net_h_ / kStrides[i];
		const int want = gw * gh * kAnchorsPerCell * kNumbersPerAnchor;
		int found = -1;

		for (size_t o = 0; o < output_shapes_.size(); o++) {
			if (elements(output_shapes_[o]) == want) {
				found = (int)o;
				break;
			}
		}

		heads_[i].out = found;
		heads_[i].stride = kStrides[i];
		heads_[i].grid_w = gw;
		heads_[i].grid_h = gh;
		heads_[i].anchors = kAnchors[i];

		if (found < 0)
			usable_ = false;
	}

	if (!usable_)
		fprintf(stderr,
			"%s: %s is not a three-head YOLOv5 model for a %dx%d "
			"input - this channel will detect nothing\n",
			model_name_.c_str(), kmodel_file, net_w_, net_h_);

	isp_shape_ = isp_shape;
	ai2d_out_tensor_ = get_input_tensor(0);

	/*
	 * Letterbox, anchored at the top left. The vendor's copy centres the
	 * padding and subtracts half the slack back off every box in
	 * post_process(); doing neither lands in the same place with one less
	 * thing to keep in step, and is what the face detector here already
	 * does.
	 */
	ai2d_build_letterbox(isp_shape,
			     { (size_t)net_w_, (size_t)net_h_ },
			     ai2d_builder_, ai2d_out_tensor_, kPadRGB);
}

void PersonDetection::pre_process(runtime_tensor &img_data)
{
	ScopedTiming st(model_name_ + " pre_process video", debug_mode_);

	ai2d_builder_->invoke(img_data, ai2d_out_tensor_)
		.expect("error occurred in ai2d running");
}

void PersonDetection::inference()
{
	this->run();
	this->get_output();
}

float PersonDetection::iou(const Bbox &a, const Bbox &b)
{
	const float x1 = std::max(a.x, b.x);
	const float y1 = std::max(a.y, b.y);
	const float x2 = std::min(a.x + a.w, b.x + b.w);
	const float y2 = std::min(a.y + a.h, b.y + b.h);
	const float iw = x2 - x1, ih = y2 - y1;

	if (iw <= 0.0f || ih <= 0.0f)
		return 0.0f;

	const float inter = iw * ih;
	const float uni = a.w * a.h + b.w * b.h - inter;

	return uni > 0.0f ? inter / uni : 0.0f;
}

void PersonDetection::post_process(FrameSize frame_size,
				   std::vector<PersonDetectionInfo> &results)
{
	ScopedTiming st(model_name_ + " post_process", debug_mode_);

	results.clear();
	if (!usable_)
		return;

	/*
	 * The letterbox scaled the frame by the smaller of the two ratios, so
	 * dividing by that ratio is all it takes to get back to frame pixels.
	 * There is no offset to undo: the picture sits at (0,0) of the tensor.
	 */
	const float rw = (float)net_w_ / frame_size.width;
	const float rh = (float)net_h_ / frame_size.height;
	const float gain = rw < rh ? rw : rh;
	const float fw = (float)frame_size.width;
	const float fh = (float)frame_size.height;

	cand_.clear();
	for (int i = 0; i < 3; i++) {
		const Head &hd = heads_[i];
		const float *data = p_outputs_[hd.out];

		for (int gy = 0; gy < hd.grid_h; gy++) {
			for (int gx = 0; gx < hd.grid_w; gx++) {
				const int loc = gx + gy * hd.grid_w;

				for (int a = 0; a < kAnchorsPerCell; a++) {
					const float *rec =
						data + (size_t)(loc * kAnchorsPerCell + a) *
							       kNumbersPerAnchor;
					/*
					 * No sigmoid: this kmodel has it
					 * folded into the graph, so the
					 * numbers arrive already squashed.
					 * The vendor's file keeps the sigmoid
					 * calls next to these lines, commented
					 * out, for the same reason.
					 */
					const float score = rec[5] * rec[4];

					if (score <= obj_thresh_)
						continue;

					float cx = (rec[0] * 2.0f - 0.5f + gx) *
						   hd.stride;
					float cy = (rec[1] * 2.0f - 0.5f + gy) *
						   hd.stride;
					const float tw = rec[2] * 2.0f;
					const float th = rec[3] * 2.0f;
					float w = tw * tw * hd.anchors[a][0];
					float h = th * th * hd.anchors[a][1];
					PersonDetectionInfo d;
					float x0, y0, x1, y1;

					cx /= gain;
					cy /= gain;
					w /= gain;
					h /= gain;

					x0 = std::max(0.0f, cx - w / 2.0f);
					y0 = std::max(0.0f, cy - h / 2.0f);
					x1 = std::min(fw, cx + w / 2.0f);
					y1 = std::min(fh, cy + h / 2.0f);
					if (x1 <= x0 || y1 <= y0)
						continue;

					d.bbox.x = x0;
					d.bbox.y = y0;
					d.bbox.w = x1 - x0;
					d.bbox.h = y1 - y0;
					d.score = score;
					cand_.push_back(d);
				}
			}
		}
	}

	if (cand_.size() > kMaxCandidates) {
		std::partial_sort(cand_.begin(), cand_.begin() + kMaxCandidates,
				  cand_.end(), by_score);
		cand_.resize(kMaxCandidates);
	} else {
		std::sort(cand_.begin(), cand_.end(), by_score);
	}

	for (size_t i = 0; i < cand_.size(); i++) {
		bool covered = false;

		for (size_t j = 0; j < results.size(); j++) {
			if (iou(cand_[i].bbox, results[j].bbox) > nms_thresh_) {
				covered = true;
				break;
			}
		}
		if (!covered)
			results.push_back(cand_[i]);
	}
}
