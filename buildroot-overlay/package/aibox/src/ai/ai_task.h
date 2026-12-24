/*
 * What the inference thread knows about a model: four calls and two sizes.
 *
 * The box is meant to end up running a different model on every channel -
 * faces on one, vehicles on another - so the thread that drives the KPU must
 * not know which model it is driving. Everything model-shaped lives behind
 * this interface, and adding an algorithm means adding one implementation of
 * it and naming it on the command line.
 *
 * The three steps are kept apart rather than rolled into one detect() call
 * because they run on three different pieces of hardware - AI2D, the KPU, and
 * the CPU - and the only way to see which one a channel is waiting on is to
 * time them separately.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AI_TASK_H
#define AI_TASK_H

#include <vector>

#include <nncase/runtime/runtime_tensor.h>

/*
 * One detection, in the pixels of the frame the scale engine produced for
 * this channel - not screen pixels and not model pixels. Turning these into
 * screen coordinates needs the channel's layout and is the caller's job.
 */
/*
 * Every member has a default: a task fills in what its model produces and
 * leaves the rest alone, so a detector with no keypoints and no text does not
 * have to say so. Without them @text would be whatever was on the stack, and
 * the OSD draws @text whenever its first byte is not zero.
 */
struct AIBox {
	float x = 0, y = 0, w = 0, h = 0;
	float score = 0;
	int cls = -1; /* -1 when the model has no classes */
	/* Up to five keypoints, @nkps of them filled. The face detector
	 * produces left eye, right eye, nose, left mouth corner, right mouth
	 * corner, in that order; a model with no keypoints leaves this 0. */
	float kps[10] = {};
	unsigned nkps = 0;
	/* UTF-8, what the box reads as when a recognition stage ran on it -
	 * the plate number for a plate. Empty otherwise. */
	char text[32] = { 0 };
};

class AITask {
    public:
	virtual ~AITask() {}

	virtual const char *name() const = 0;

	/*
	 * What this model wants the scale engine to produce for it. Each
	 * channel's AI leg is configured from its own task, so a 320 model and
	 * a 640 model on two channels each get the source they want rather
	 * than sharing one compromise.
	 */
	virtual unsigned want_width() const = 0;
	virtual unsigned want_height() const = 0;
	virtual unsigned want_channels() const = 0;

	/* AI2D. Fits @in into the model's input tensor. No CPU, and it can
	 * run while the KPU is still on the previous frame. */
	virtual void pre(nncase::runtime::runtime_tensor &in) = 0;

	/* The KPU. This is the part that is exclusive: one core, one model at
	 * a time, for every channel in the process. */
	virtual void infer() = 0;

	/* The CPU. Anchors, softmax, NMS. Measured at about three quarters of
	 * the inference time for the face detector, so not a rounding error. */
	virtual void post(std::vector<AIBox> &out) = 0;
};

#endif /* AI_TASK_H */
