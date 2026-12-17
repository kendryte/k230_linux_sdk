/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "object_detection.h"

namespace {

/* COCO 80, in training order. */
const char *const kCocoNames[] = {
	"person",	 "bicycle",	"car",		 "motorcycle",
	"airplane",	 "bus",		"train",	 "truck",
	"boat",		 "traffic light", "fire hydrant", "stop sign",
	"parking meter", "bench",	"bird",		 "cat",
	"dog",		 "horse",	"sheep",	 "cow",
	"elephant",	 "bear",	"zebra",	 "giraffe",
	"backpack",	 "umbrella",	"handbag",	 "tie",
	"suitcase",	 "frisbee",	"skis",		 "snowboard",
	"sports ball",	 "kite",	"baseball bat",	 "baseball glove",
	"skateboard",	 "surfboard",	"tennis racket", "bottle",
	"wine glass",	 "cup",		"fork",		 "knife",
	"spoon",	 "bowl",	"banana",	 "apple",
	"sandwich",	 "orange",	"broccoli",	 "carrot",
	"hot dog",	 "pizza",	"donut",	 "cake",
	"chair",	 "couch",	"potted plant",	 "bed",
	"dining table",	 "toilet",	"tv",		 "laptop",
	"mouse",	 "remote",	"keyboard",	 "cell phone",
	"microwave",	 "oven",	"toaster",	 "sink",
	"refrigerator",	 "book",	"clock",	 "vase",
	"scissors",	 "teddy bear",	"hair drier",	 "toothbrush"
};

const int kCocoCount = (int)(sizeof(kCocoNames) / sizeof(kCocoNames[0]));

/* What "vehicle" means on a road: car, motorcycle, bus, truck. */
const int kVehicles[] = { 2, 3, 5, 7 };

/*
 * How many candidates survive the score threshold before suppression starts.
 * Suppression is quadratic, and a low threshold on all eighty classes can
 * leave thousands of boxes, which would cost more CPU than the inference did.
 * Keeping the highest scoring two hundred bounds that; a frame with more than
 * two hundred objects above threshold is not one this box is built for.
 */
const size_t kMaxCandidates = 200;

bool by_score(const ObjectDetectionInfo &a, const ObjectDetectionInfo &b)
{
	return a.score > b.score;
}

} /* namespace */

ObjectDetection::ObjectDetection(const char *kmodel_file, float obj_thresh,
				 float nms_thresh, FrameCHWSize isp_shape,
				 int debug_mode)
	: AIBase(kmodel_file, "ObjectDetection", debug_mode),
	  obj_thresh_(obj_thresh), nms_thresh_(nms_thresh)
{
	model_name_ = "ObjectDetection";

	/*
	 * Both numbers come from the model rather than from a constant, so a
	 * 320 model, a 640 model and a model trained on a class set of its
	 * own all read correctly. The fallback is the vendor's arithmetic:
	 * three detection strides, one candidate per cell.
	 */
	if (output_shapes_[0].size() == 3) {
		dims_ = output_shapes_[0][1];
		rows_ = output_shapes_[0][2];
	} else {
		const int w = input_shapes_[0][3], h = input_shapes_[0][2];

		rows_ = (w / 8) * (h / 8) + (w / 16) * (h / 16) +
			(w / 32) * (h / 32);
		dims_ = kCocoCount + 4;
	}

	isp_shape_ = isp_shape;
	ai2d_out_tensor_ = get_input_tensor(0);

	/*
	 * A stretch, not a letterbox - the frame fills the model input and
	 * post_process() scales the two axes back independently. This is what
	 * the vendor's video path does, and the model was trained to match.
	 */
	ai2d_build_resize(isp_shape, { (size_t)input_shapes_[0][3],
				       (size_t)input_shapes_[0][2] },
			  ai2d_builder_, ai2d_out_tensor_);

	keep_classes(std::vector<int>());
}

void ObjectDetection::keep_classes(const std::vector<int> &ids)
{
	const int n = class_count();

	look_.clear();
	for (size_t i = 0; i < ids.size(); i++) {
		if (ids[i] >= 0 && ids[i] < n) {
			look_.push_back(ids[i]);
			continue;
		}
		/* Asking for a class this model does not have is worth a word:
		 * the alternative is a channel that quietly never detects
		 * anything. */
		fprintf(stderr,
			"%s: class %d asked for, the model only has %d\n",
			model_name_.c_str(), ids[i], n);
	}

	if (look_.empty())
		for (int c = 0; c < n; c++)
			look_.push_back(c);
}

void ObjectDetection::pre_process(runtime_tensor &img_data)
{
	ScopedTiming st(model_name_ + " pre_process video", debug_mode_);

	/* RGB888P in, RGB in: this model needs no channel swap, unlike the
	 * plate detector. */
	ai2d_builder_->invoke(img_data, ai2d_out_tensor_)
		.expect("error occurred in ai2d running");
}

void ObjectDetection::inference()
{
	this->run();
	this->get_output();
}

float ObjectDetection::iou(const Bbox &a, const Bbox &b)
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

void ObjectDetection::post_process(FrameSize frame_size,
				   std::vector<ObjectDetectionInfo> &results)
{
	ScopedTiming st(model_name_ + " post_process", debug_mode_);

	const float *out = p_outputs_[0];
	const float fx = (float)frame_size.width / input_shapes_[0][3];
	const float fy = (float)frame_size.height / input_shapes_[0][2];

	/*
	 * The head writes a plane per number - every candidate's x, then
	 * every candidate's y, and so on - so one candidate's numbers sit
	 * rows_ apart. Reading down the planes is the same work as
	 * transposing the block first and then reading rows, minus the pass
	 * over the block.
	 */
	cand_.clear();
	for (int r = 0; r < rows_; r++) {
		int best = look_[0];
		float score = out[(4 + look_[0]) * rows_ + r];

		for (size_t i = 1; i < look_.size(); i++) {
			const float s = out[(4 + look_[i]) * rows_ + r];

			if (s > score) {
				score = s;
				best = look_[i];
			}
		}
		if (score <= obj_thresh_)
			continue;

		/* Centre and size, as the head produces them. */
		const float cx = out[r], cy = out[rows_ + r];
		const float w = out[2 * rows_ + r], h = out[3 * rows_ + r];
		ObjectDetectionInfo d;

		d.bbox.x = (cx - 0.5f * w) * fx;
		d.bbox.y = (cy - 0.5f * h) * fy;
		d.bbox.w = w * fx;
		d.bbox.h = h * fy;
		d.score = score;
		d.cls = best;
		cand_.push_back(d);
	}

	if (cand_.size() > kMaxCandidates) {
		std::partial_sort(cand_.begin(),
				  cand_.begin() + kMaxCandidates, cand_.end(),
				  by_score);
		cand_.resize(kMaxCandidates);
	} else {
		std::sort(cand_.begin(), cand_.end(), by_score);
	}

	/*
	 * Suppression ignores the class. Two boxes that overlap this much are
	 * one object, and a lorry scoring as both "truck" and "bus" should
	 * leave one box behind, not two.
	 */
	results.clear();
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

const char *ObjectDetection::class_name(int cls)
{
	if (cls < 0 || cls >= kCocoCount)
		return NULL;

	return kCocoNames[cls];
}

int ObjectDetection::class_id(const char *name)
{
	for (int i = 0; i < kCocoCount; i++)
		if (strcmp(name, kCocoNames[i]) == 0)
			return i;

	return -1;
}

const int *ObjectDetection::vehicle_classes(unsigned *count)
{
	*count = (unsigned)(sizeof(kVehicles) / sizeof(kVehicles[0]));

	return kVehicles;
}
