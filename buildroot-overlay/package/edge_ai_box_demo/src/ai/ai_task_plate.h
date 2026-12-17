/*
 * The SDK's licence-plate detector behind the AITask interface, with the
 * optional recognition stage on top: detect, then read the number off
 * each plate and carry it in AIBox.text.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AI_TASK_PLATE_H
#define AI_TASK_PLATE_H

#include <memory>
#include <string>

#include "ai_task.h"
#include "plate_detection.h"
#include "plate_reco.h"

class PlateTask : public AITask {
    public:
	/* @reco_kmodel NULL or empty leaves the task detection-only. */
	PlateTask(const char *kmodel, const char *reco_kmodel, float obj_thresh,
		  float nms_thresh, unsigned src_w, unsigned src_h, int debug_mode);

	const char *name() const override { return "plate"; }
	unsigned want_width() const override { return src_w_; }
	unsigned want_height() const override { return src_h_; }
	unsigned want_channels() const override { return 3; }

	void pre(nncase::runtime::runtime_tensor &in) override;
	void infer() override;
	void post(std::vector<AIBox> &out) override;

    private:
	std::unique_ptr<PlateDetection> pd_;
	std::unique_ptr<PlateReco> reco_;
	std::vector<PlateDetectionInfo> raw_;
	unsigned src_w_, src_h_;
	int debug_mode_;
};

#endif /* AI_TASK_PLATE_H */
