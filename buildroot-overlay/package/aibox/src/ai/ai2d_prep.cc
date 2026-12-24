/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cmath>

#include "ai2d_prep.h"

using namespace nncase;
using namespace nncase::runtime;
using namespace nncase::runtime::k230;
using namespace nncase::F::k230;

void ai2d_build_letterbox(FrameCHWSize in_shape, FrameSize out_shape,
			  std::unique_ptr<ai2d_builder> &builder,
			  runtime_tensor &out_tensor, const float pad_rgb[3])
{
	const int ori_w = (int)in_shape.width;
	const int ori_h = (int)in_shape.height;
	const int width = (int)out_shape.width;
	const int height = (int)out_shape.height;

	const float ratiow = (float)width / ori_w;
	const float ratioh = (float)height / ori_h;
	const float ratio = ratiow < ratioh ? ratiow : ratioh;
	const int new_w = (int)(ratio * ori_w);
	const int new_h = (int)(ratio * ori_h);
	const float dw = (float)(width - new_w) / 2;
	const float dh = (float)(height - new_h) / 2;

	/*
	 * All of the padding on the far side. The halves are computed and then
	 * both given to the bottom and the right, which is what makes this the
	 * "one side" variant - see the header for why that is not a free
	 * choice. The 0.1 nudges are the SDK's, kept so that this rounds the
	 * same way its version does on the same inputs.
	 */
	const int top = 0;
	const int left = 0;
	const int bottom = (int)roundf(dh * 2 + 0.1f);
	const int right = (int)roundf(dw * 2 - 0.1f);

	const ai2d_datatype_t dtype{ ai2d_format::NCHW_FMT, ai2d_format::NCHW_FMT,
				     typecode_t::dt_uint8, out_tensor.datatype() };
	const ai2d_crop_param_t crop{ false, 0, 0, 0, 0 };
	const ai2d_shift_param_t shift{ false, 0 };
	const ai2d_pad_param_t pad{ true,
				    { { 0, 0 }, { 0, 0 }, { top, bottom }, { left, right } },
				    ai2d_pad_mode::constant,
				    { (int)pad_rgb[0], (int)pad_rgb[1], (int)pad_rgb[2] } };
	const ai2d_resize_param_t resize{ true, ai2d_interp_method::tf_bilinear,
					  ai2d_interp_mode::half_pixel };
	const ai2d_affine_param_t affine{ false,
					  ai2d_interp_method::cv2_bilinear,
					  0,
					  0,
					  127,
					  1,
					  { 0.5, 0.1, 0.0, 0.1, 0.5, 0.0 } };

	/* Not const: the builder takes its shapes by non-const reference. */
	dims_t in_dims{ 1, in_shape.channel, in_shape.height, in_shape.width };
	dims_t out_dims = out_tensor.shape();

	builder.reset(new ai2d_builder(in_dims, out_dims, dtype, crop, shift, pad,
				       resize, affine));
	builder->build_schedule();
}

void ai2d_build_resize(FrameCHWSize in_shape, FrameSize out_shape,
		       std::unique_ptr<ai2d_builder> &builder,
		       runtime_tensor &out_tensor)
{
	const ai2d_datatype_t dtype{ ai2d_format::NCHW_FMT, ai2d_format::NCHW_FMT,
				     typecode_t::dt_uint8, out_tensor.datatype() };
	const ai2d_crop_param_t crop{ false, 0, 0, 0, 0 };
	const ai2d_shift_param_t shift{ false, 0 };
	const ai2d_pad_param_t pad{ false, { { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 } },
				    ai2d_pad_mode::constant,
				    { 0, 0, 0 } };
	const ai2d_resize_param_t resize{ true, ai2d_interp_method::tf_bilinear,
					  ai2d_interp_mode::half_pixel };
	const ai2d_affine_param_t affine{ false,
					  ai2d_interp_method::cv2_bilinear,
					  0,
					  0,
					  127,
					  1,
					  { 0.5, 0.1, 0.0, 0.1, 0.5, 0.0 } };

	dims_t in_dims{ 1, in_shape.channel, in_shape.height, in_shape.width };
	dims_t out_dims = out_tensor.shape();

	builder.reset(new ai2d_builder(in_dims, out_dims, dtype, crop, shift, pad,
				       resize, affine));
	builder->build_schedule();
}
