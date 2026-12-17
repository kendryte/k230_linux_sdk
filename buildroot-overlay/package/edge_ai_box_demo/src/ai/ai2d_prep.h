/*
 * The one piece of preprocessing a model needs before the KPU will take a
 * frame: fit a picture of one shape into a tensor of another, in hardware.
 *
 * AI2D sits in the same clock and power domain as the KPU but is a separate
 * engine, so this runs while the KPU is busy with the previous frame. Nothing
 * here touches the picture with the CPU.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AI2D_PREP_H
#define AI2D_PREP_H

#include <memory>

#include "ai2d_builder_once.h"

#include "ai_types.h"

/**
 * Build - but do not run - the schedule that letterboxes @in_shape into
 * @out_tensor.
 *
 * The picture is scaled by the smaller of the two ratios so that all of it
 * fits, and the slack is filled with @pad_rgb. The padding goes entirely on
 * the right and the bottom, never the top or the left: the picture is
 * anchored at (0,0) of the tensor. Models trained this way have
 * post-processing that assumes it, so the convention is not ours to pick -
 * it has to match what the kmodel expects, and for the SDK's detectors that
 * is top-left anchored.
 *
 * The schedule is fixed, so this is called once per model at startup and
 * @builder->invoke() is all that happens per frame.
 *
 * @pad_rgb is three channel values in the model's own channel order, which
 * for the SDK's face detector is the ImageNet mean (104, 117, 123).
 */
void ai2d_build_letterbox(FrameCHWSize in_shape, FrameSize out_shape,
			  std::unique_ptr<nncase::F::k230::ai2d_builder> &builder,
			  nncase::runtime::runtime_tensor &out_tensor,
			  const float pad_rgb[3]);

/**
 * Build the schedule that stretches @in_shape into @out_tensor, aspect ratio
 * be damned. For models trained on plainly resized frames - the licence
 * plate detector is one - whose post-processing scales the two axes
 * independently to undo exactly this.
 */
void ai2d_build_resize(FrameCHWSize in_shape, FrameSize out_shape,
		       std::unique_ptr<nncase::F::k230::ai2d_builder> &builder,
		       nncase::runtime::runtime_tensor &out_tensor);

#endif /* AI2D_PREP_H */
