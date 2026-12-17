/*
 * YOLOv8-style object detection: one head, no anchors.
 *
 * The SDK ships yolov8n, yolo11n and yolo26n kmodels with the yolo package,
 * all trained on the COCO 80 and all with the same output layout, so the same
 * post-processing reads any of them. That layout is a single tensor of
 * [1, 4 + classes, candidates]: a box is four numbers and one score per
 * class, and the best of those scores decides what the box is. Nothing is
 * decoded against an anchor table, which is why this detector needs no
 * generated anchors_*.cc the way the face and plate ones do.
 *
 * The vendor's version of this lives in ai_demo/object_detect_yolov8n and is
 * written against OpenCV for its boxes, its argmax and its NMS. This one is
 * the same arithmetic without the dependency.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef OBJECT_DETECTION_H
#define OBJECT_DETECTION_H

#include <cstdint>
#include <memory>
#include <vector>

#include "ai_types.h"
#include "ai2d_prep.h"
#include "ai_base.h"

struct ObjectDetectionInfo {
	Bbox bbox; /* pixels of the frame post_process() was given */
	float score;
	int cls; /* index into the model's class list */
};

class ObjectDetection : public AIBase {
    public:
	ObjectDetection(const char *kmodel_file, float obj_thresh,
			float nms_thresh, FrameCHWSize isp_shape,
			int debug_mode);

	void pre_process(runtime_tensor &img_data);
	void inference();
	void post_process(FrameSize frame_size,
			  std::vector<ObjectDetectionInfo> &results);

	/*
	 * Which classes to look for. The score of every other class is never
	 * read, so asking for the four vehicle ones is also four times less
	 * post-processing than asking for all eighty. An empty list keeps
	 * everything.
	 */
	void keep_classes(const std::vector<int> &ids);

	/* 4 + classes is the second dimension of the output. */
	int class_count() const { return dims_ - 4; }

	/*
	 * The COCO 80 the stock models were trained on. A model with a
	 * different class count is not COCO and its classes have no names
	 * here - the caller gets a null and should print the number.
	 */
	static const char *class_name(int cls);
	static int class_id(const char *name); /* -1 when there is no such name */
	static const int *vehicle_classes(unsigned *count);

    private:
	static float iou(const Bbox &a, const Bbox &b);

	std::unique_ptr<ai2d_builder> ai2d_builder_;
	runtime_tensor ai2d_out_tensor_;
	FrameCHWSize isp_shape_;

	float obj_thresh_;
	float nms_thresh_;

	int rows_; /* candidate boxes the head produces */
	int dims_; /* 4 box numbers plus one score per class */

	std::vector<int> look_; /* class indices to read, never empty */
	std::vector<ObjectDetectionInfo> cand_; /* scratch, reused per frame */
};

#endif /* OBJECT_DETECTION_H */
