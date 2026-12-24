/*
 * YOLOv5-style person detection: three heads, anchors, one class.
 *
 * The SDK ships person_detect_yolov5n.kmodel with the common pack and five of
 * its demos read it - person_detect, person_attr, person_distance, bytetrack
 * and falldown_detect all carry the same decoder. This is that decoder,
 * without the OpenCV its version is written against.
 *
 * The layout is the YOLOv5 one and nothing like the YOLOv8 one next door in
 * object_detection.h: three output tensors, one per stride, each holding
 * grid_h * grid_w * 3 * (5 + 1) floats - three anchor boxes per cell, and per
 * anchor four box numbers, an objectness and one class score. A box is a
 * correction applied to an anchor rather than a size read straight out of the
 * tensor, which is why the anchor table below has to match the one the model
 * was trained with.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PERSON_DETECTION_H
#define PERSON_DETECTION_H

#include <cstddef>
#include <memory>
#include <vector>

#include "ai_types.h"
#include "ai2d_prep.h"
#include "ai_base.h"

struct PersonDetectionInfo {
	Bbox bbox; /* pixels of the frame post_process() was given */
	float score;
};

class PersonDetection : public AIBase {
    public:
	PersonDetection(const char *kmodel_file, float obj_thresh,
			float nms_thresh, FrameCHWSize isp_shape,
			int debug_mode);

	void pre_process(runtime_tensor &img_data);
	void inference();
	void post_process(FrameSize frame_size,
			  std::vector<PersonDetectionInfo> &results);

    private:
	/* One output tensor: which stride produced it, the grid that implies,
	 * and the three anchors it is decoded against. */
	struct Head {
		int out; /* index into p_outputs_ */
		int stride;
		int grid_w, grid_h;
		const float (*anchors)[2];
	};

	static float iou(const Bbox &a, const Bbox &b);

	std::unique_ptr<ai2d_builder> ai2d_builder_;
	runtime_tensor ai2d_out_tensor_;
	FrameCHWSize isp_shape_;

	float obj_thresh_;
	float nms_thresh_;

	int net_w_, net_h_; /* the model's input, in pixels */
	Head heads_[3];
	bool usable_; /* false when the model is not the three-head shape */

	std::vector<PersonDetectionInfo> cand_; /* scratch, reused per frame */
};

#endif /* PERSON_DETECTION_H */
