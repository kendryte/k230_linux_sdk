/* Copyright (c) 2024, Canaan Bright Sight Co., Ltd
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 * 1. Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 * notice, this list of conditions and the following disclaimer in the
 * documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND
 * CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING,
 * BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND
 * FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
 * COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
 * OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR
 * TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */
#include "plate_detection.h"

/* Shared with face_detection.cc. */
int nms_comparator(const void *pa, const void *pb);

extern float kPlateAnchors320[4200][4];
extern float kPlateAnchors640[16800][4];
static float (*g_anchors)[4];

namespace hrt = nncase::runtime::host_runtime_tensor;
using nncase::runtime::sync_op_t;
using nncase::runtime::map_access_;

PlateDetection::PlateDetection(const char *kmodel_file, float obj_thresh,
			       float nms_thresh, FrameCHWSize isp_shape,
			       const int debug_mode)
	: obj_thresh_(obj_thresh), AIBase(kmodel_file, "PlateDetection", debug_mode)
{
	model_name_ = "PlateDetection";
	nms_thresh_ = nms_thresh;
	const int net_len = input_shapes_[0][2]; /* == input_shapes_[0][3] */
	min_size_ = (net_len == 320 ? 200 : 800);
	g_anchors = (net_len == 320 ? kPlateAnchors320 : kPlateAnchors640);
	objs_num_ = min_size_ * (1 + 4 + 16);

	so_ = new NMSRoiObj[objs_num_];
	boxes_ = new float[objs_num_ * PLATE_LOC_SIZE];
	landmarks_ = new float[objs_num_ * PLATE_LAND_SIZE];

	isp_shape_ = isp_shape;
	dims_t in_shape{1, isp_shape.channel, isp_shape.height, isp_shape.width};

	ai2d_out_tensor_ = get_input_tensor(0);

	/* A stretch, not a letterbox: this model was trained on resized frames
	 * with the aspect ratio left alone by nobody, and its post-processing
	 * scales the two axes independently to match. */
	ai2d_build_resize(isp_shape, {input_shapes_[0][3], input_shapes_[0][2]},
			  ai2d_builder_, ai2d_out_tensor_);
}

void PlateDetection::pre_process(runtime_tensor &img_data)
{
	ScopedTiming st(model_name_ + " pre_process video", debug_mode_);
	ai2d_builder_->invoke(img_data, ai2d_out_tensor_).expect("error occurred in ai2d running");

	/* The model wants BGR and the scale engine hands out RGB888P, so the
	 * three planes are walked past each other. One pass over the model
	 * input, reusing the same scratch every frame. */
	const size_t plane = (size_t)input_shapes_[0][3] * input_shapes_[0][2];

	bgr_.resize(3 * plane);
	auto buf = ai2d_out_tensor_.impl()->to_host().unwrap()->buffer().as_host().unwrap().map(map_access_::map_read).unwrap().buffer();
	const unsigned char *rgb = reinterpret_cast<const unsigned char *>(buf.data());

	memcpy(&bgr_[0], rgb + 2 * plane, plane); /* R plane last */
	memcpy(&bgr_[plane], rgb + plane, plane); /* G stays in the middle */
	memcpy(&bgr_[2 * plane], rgb, plane);	   /* B plane first */

	auto out = ai2d_out_tensor_.impl()->to_host().unwrap()->buffer().as_host().unwrap().map(map_access_::map_write).unwrap().buffer();
	memcpy(reinterpret_cast<char *>(out.data()), bgr_.data(), 3 * plane);
	hrt::sync(ai2d_out_tensor_, sync_op_t::sync_write_back, true).expect("sync write_back failed");
}

void PlateDetection::inference()
{
	this->run();
	this->get_output();
}

void PlateDetection::post_process(FrameSize frame_size, vector<PlateDetectionInfo> &results)
{
	ScopedTiming st(model_name_ + " post_process", debug_mode_);
	int obj_cnt = 0;
	deal_conf(p_outputs_[3], so_, 16 * min_size_ / 2, obj_cnt);
	deal_conf(p_outputs_[4], so_, 4 * min_size_ / 2, obj_cnt);
	deal_conf(p_outputs_[5], so_, 1 * min_size_ / 2, obj_cnt);
	obj_cnt = 0;
	deal_loc(p_outputs_[0], boxes_, 16 * min_size_ / 2, obj_cnt);
	deal_loc(p_outputs_[1], boxes_, 4 * min_size_ / 2, obj_cnt);
	deal_loc(p_outputs_[2], boxes_, 1 * min_size_ / 2, obj_cnt);
	obj_cnt = 0;
	deal_landms(p_outputs_[6], landmarks_, 16 * min_size_ / 2, obj_cnt);
	deal_landms(p_outputs_[7], landmarks_, 4 * min_size_ / 2, obj_cnt);
	deal_landms(p_outputs_[8], landmarks_, 1 * min_size_ / 2, obj_cnt);
	qsort(so_, objs_num_, sizeof(NMSRoiObj), nms_comparator);

	get_final_box(frame_size, results);
}

void PlateDetection::get_final_box(FrameSize &frame_size, vector<PlateDetectionInfo> &results)
{
	for (int i = 0; i < objs_num_; ++i)
	{
		const int obj_index = so_[i].index;

		if (so_[i].confidence < obj_thresh_)
			continue;

		PlateDetectionInfo obj;

		obj.bbox = get_box(boxes_, obj_index);
		obj.corners = get_landmark(landmarks_, obj_index);
		obj.score = so_[i].confidence;

		for (int j = i + 1; j < objs_num_; ++j)
		{
			const int other = so_[j].index;

			if (so_[j].confidence < obj_thresh_)
				continue;
			if (box_iou(obj.bbox, get_box(boxes_, other)) >= nms_thresh_)
				so_[j].confidence = 0;
		}
		results.push_back(obj);
	}

	/* The corners are normalized against the model input, which was a
	 * stretch of this frame, so each axis scales by its own factor. */
	for (size_t i = 0; i < results.size(); ++i)
	{
		auto &c = results[i].corners;

		for (uint32_t ll = 0; ll < 4; ll++)
		{
			c.points[2 * ll + 0] = c.points[2 * ll + 0] * frame_size.width;
			c.points[2 * ll + 1] = c.points[2 * ll + 1] * frame_size.height;
		}

		/* The enclosing box of the corners, clamped to the frame. */
		float x0 = c.points[0], x1 = c.points[0];
		float y0 = c.points[1], y1 = c.points[1];

		for (uint32_t ll = 1; ll < 4; ll++)
		{
			x0 = std::min(x0, c.points[2 * ll + 0]);
			x1 = std::max(x1, c.points[2 * ll + 0]);
			y0 = std::min(y0, c.points[2 * ll + 1]);
			y1 = std::max(y1, c.points[2 * ll + 1]);
		}
		x0 = std::max(float(0), std::min(x0, float(frame_size.width)));
		x1 = std::max(float(0), std::min(x1, float(frame_size.width)));
		y0 = std::max(float(0), std::min(y0, float(frame_size.height)));
		y1 = std::max(float(0), std::min(y1, float(frame_size.height)));

		auto &b = results[i].bbox;

		b.x = x0;
		b.y = y0;
		b.w = x1 - x0;
		b.h = y1 - y0;
	}
}

void PlateDetection::local_softmax(float *x, float *dx, uint32_t len)
{
	float max_value = x[0];
	for (uint32_t i = 0; i < len; i++)
	{
		if (max_value < x[i])
		{
			max_value = x[i];
		}
	}
	for (uint32_t i = 0; i < len; i++)
	{
		x[i] -= max_value;
		x[i] = expf(x[i]);
	}
	float sum_value = 0.0f;
	for (uint32_t i = 0; i < len; i++)
	{
		sum_value += x[i];
	}
	for (uint32_t i = 0; i < len; i++)
	{
		dx[i] = x[i] / sum_value;
	}
}

void PlateDetection::deal_conf(float *conf, NMSRoiObj *so, int size, int &obj_cnt)
{
	float confidence[PLATE_CONF_SIZE] = {0.0};
	for (uint32_t ww = 0; ww < (uint32_t)size; ww++)
	{
		for (uint32_t hh = 0; hh < 2; hh++)
		{
			for (uint32_t cc = 0; cc < PLATE_CONF_SIZE; cc++)
			{
				confidence[cc] = conf[(hh * PLATE_CONF_SIZE + cc) * size + ww];
			}
			local_softmax(confidence, confidence, 2);
			so_[obj_cnt].index = obj_cnt;
			so_[obj_cnt].confidence = confidence[1];
			obj_cnt += 1;
		}
	}
}

void PlateDetection::deal_loc(float *loc, float *boxes, int size, int &obj_cnt)
{
	for (uint32_t ww = 0; ww < (uint32_t)size; ww++)
	{
		for (uint32_t hh = 0; hh < 2; hh++)
		{
			for (uint32_t cc = 0; cc < PLATE_LOC_SIZE; cc++)
			{
				boxes_[obj_cnt * PLATE_LOC_SIZE + cc] = loc[(hh * PLATE_LOC_SIZE + cc) * size + ww];
			}
			obj_cnt += 1;
		}
	}
}

void PlateDetection::deal_landms(float *landms, float *landmarks, int size, int &obj_cnt)
{
	// chw->hwc
	for (uint32_t ww = 0; ww < (uint32_t)size; ww++)
	{
		for (uint32_t hh = 0; hh < 2; hh++)
		{
			for (uint32_t cc = 0; cc < PLATE_LAND_SIZE; cc++)
			{
				landmarks_[obj_cnt * PLATE_LAND_SIZE + cc] = landms[(hh * PLATE_LAND_SIZE + cc) * size + ww];
			}
			obj_cnt += 1;
		}
	}
}

Bbox PlateDetection::get_box(float *boxes, int obj_index)
{
	float cx, cy, w, h;
	cx = boxes_[obj_index * PLATE_LOC_SIZE + 0];
	cy = boxes_[obj_index * PLATE_LOC_SIZE + 1];
	w = boxes_[obj_index * PLATE_LOC_SIZE + 2];
	h = boxes_[obj_index * PLATE_LOC_SIZE + 3];
	cx = g_anchors[obj_index][0] + cx * 0.1 * g_anchors[obj_index][2];
	cy = g_anchors[obj_index][1] + cy * 0.1 * g_anchors[obj_index][3];
	w = g_anchors[obj_index][2] * expf(w * 0.2);
	h = g_anchors[obj_index][3] * expf(h * 0.2);
	Bbox box;
	box.x = cx;
	box.y = cy;
	box.w = w;
	box.h = h;
	return box;
}

SparseLandmarksPlate PlateDetection::get_landmark(float *landmarks, int obj_index)
{
	SparseLandmarksPlate landmark;
	for (uint32_t ll = 0; ll < 4; ll++)
	{
		landmark.points[2 * ll + 0] = g_anchors[obj_index][0] + landmarks_[obj_index * PLATE_LAND_SIZE + 2 * ll + 0] * 0.1 * g_anchors[obj_index][2];
		landmark.points[2 * ll + 1] = g_anchors[obj_index][1] + landmarks_[obj_index * PLATE_LAND_SIZE + 2 * ll + 1] * 0.1 * g_anchors[obj_index][3];
	}
	return landmark;
}

float PlateDetection::overlap(float x1, float w1, float x2, float w2)
{
	float l1 = x1 - w1 / 2;
	float l2 = x2 - w2 / 2;
	float left = l1 > l2 ? l1 : l2;
	float r1 = x1 + w1 / 2;
	float r2 = x2 + w2 / 2;
	float right = r1 < r2 ? r1 : r2;
	return right - left;
}

float PlateDetection::box_intersection(Bbox a, Bbox b)
{
	float w = overlap(a.x, a.w, b.x, b.w);
	float h = overlap(a.y, a.h, b.y, b.h);

	if (w < 0 || h < 0)
		return 0;
	return w * h;
}

float PlateDetection::box_union(Bbox a, Bbox b)
{
	float i = box_intersection(a, b);
	float u = a.w * a.h + b.w * b.h - i;

	return u;
}

float PlateDetection::box_iou(Bbox a, Bbox b)
{
	return box_intersection(a, b) / box_union(a, b);
}

PlateDetection::~PlateDetection()
{
	ScopedTiming st(model_name_ + " ~PlateDetection", debug_mode_);
	delete[] so_;
	delete[] boxes_;
	delete[] landmarks_;
}
