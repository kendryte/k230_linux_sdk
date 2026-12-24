/*
 * The SDK's YOLOv5-style person detector behind the AITask interface.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AI_TASK_PERSON_H
#define AI_TASK_PERSON_H

#include <memory>
#include <vector>

#include "ai_task.h"
#include "person_detection.h"

class PersonTask : public AITask {
    public:
	/*
	 * @src_w x @src_h is what the scale engine will put in front of this
	 * task. The AI2D schedule is built from it once here, so it has to be
	 * the size the channel is really configured for.
	 */
	PersonTask(const char *kmodel, float obj_thresh, float nms_thresh,
		   unsigned src_w, unsigned src_h, int debug_mode);

	const char *name() const override { return "person"; }
	unsigned want_width() const override { return src_w_; }
	unsigned want_height() const override { return src_h_; }
	unsigned want_channels() const override { return 3; }

	void pre(nncase::runtime::runtime_tensor &in) override;
	void infer() override;
	void post(std::vector<AIBox> &out) override;

    private:
	std::unique_ptr<PersonDetection> pd_;
	std::vector<PersonDetectionInfo> raw_;
	unsigned src_w_, src_h_;
};

#endif /* AI_TASK_PERSON_H */
