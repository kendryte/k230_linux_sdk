/*
 * The SDK's yolov8n-style detector behind the AITask interface.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AI_TASK_OBJECT_H
#define AI_TASK_OBJECT_H

#include <memory>
#include <string>
#include <vector>

#include "ai_task.h"
#include "object_detection.h"

class ObjectTask : public AITask {
    public:
	/*
	 * @classes is what to look for, by class index; empty means all of
	 * them. @label is what this channel calls itself in the logs -
	 * "vehicle" when the list is the road ones, "object" when it is not.
	 */
	ObjectTask(const char *kmodel, const std::vector<int> &classes,
		   const char *label, float obj_thresh, float nms_thresh,
		   unsigned src_w, unsigned src_h, int debug_mode);

	const char *name() const override { return label_.c_str(); }
	unsigned want_width() const override { return src_w_; }
	unsigned want_height() const override { return src_h_; }
	unsigned want_channels() const override { return 3; }

	void pre(nncase::runtime::runtime_tensor &in) override;
	void infer() override;
	void post(std::vector<AIBox> &out) override;

    private:
	std::unique_ptr<ObjectDetection> od_;
	std::vector<ObjectDetectionInfo> raw_;
	std::string label_;
	unsigned src_w_, src_h_;
};

#endif /* AI_TASK_OBJECT_H */
