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
#ifndef _PLATE_DETECTION_H
#define _PLATE_DETECTION_H

/*
 * The licence-plate detector from the SDK's ai_demo, adapted the same way
 * face_detection was: video frames in, dmabuf-backed tensors, no OpenCV.
 *
 * Same RetinaNet-style head as the face detector, three differences that
 * matter:
 *   - the anchors are the plate set (kPlateAnchors*, generated from the
 *     ai_demo tables);
 *   - the AI2D step is a plain stretch resize, not a letterbox, so the
 *     post-processing scales x and y by width and height independently;
 *   - the model was trained on BGR, so pre_process reorders the RGB888P
 *     planes with one CPU pass over the model input.
 *
 * The landmark output is four plate corners, which is what a recognition
 * stage would want for its perspective crop; drawing just uses the
 * enclosing box.
 */

#include <vector>

#include "ai_types.h"
#include "ai2d_prep.h"
#include "ai_base.h"

/* NMSRoiObj and nms_comparator come with the face detector's header; the
 * two post-processings share them rather than grow a second copy. */
#include "face_detection.h"

using std::vector;

#define PLATE_LOC_SIZE 4
#define PLATE_CONF_SIZE 2
#define PLATE_LAND_SIZE 8 /* four corners, x then y each */

typedef struct SparseLandmarksPlate
{
    float points[8]; /* 车牌四角，依次为左上、右上、右下、左下的 (x,y) */
} SparseLandmarksPlate;

typedef struct PlateDetectionInfo
{
    Bbox bbox;                    /* 角点的外接矩形，原始帧坐标 */
    SparseLandmarksPlate corners; /* 车牌四角，原始帧坐标 */
    float score;
} PlateDetectionInfo;

class PlateDetection : public AIBase
{
public:
    PlateDetection(const char *kmodel_file, float obj_thresh, float nms_thresh,
		   FrameCHWSize isp_shape, const int debug_mode);
    ~PlateDetection();

    void pre_process(runtime_tensor &img_data);
    void inference();
    void post_process(FrameSize frame_size, vector<PlateDetectionInfo> &results);

    /* For the recognition stage: the BGR image the detector was shown,
     * in the tensor the model consumed, plus its size. The corners in
     * PlateDetectionInfo are in the caller's frame space; scale them by
     * net_w / frame.width and net_h / frame.height to land in this one. */
    runtime_tensor &net_input() { return ai2d_out_tensor_; }
    void net_size(unsigned *w, unsigned *h) {
	    *w = (unsigned)input_shapes_[0][3];
	    *h = (unsigned)input_shapes_[0][2];
    }

private:
    void local_softmax(float *x, float *dx, uint32_t len);
    void deal_conf(float *conf, NMSRoiObj *so, int size, int &obj_cnt);
    void deal_loc(float *loc, float *boxes, int size, int &obj_cnt);
    void deal_landms(float *landms, float *landmarks, int size, int &obj_cnt);
    Bbox get_box(float *boxes, int obj_index);
    SparseLandmarksPlate get_landmark(float *landmarks, int obj_index);
    float overlap(float x1, float w1, float x2, float w2);
    float box_intersection(Bbox a, Bbox b);
    float box_union(Bbox a, Bbox b);
    float box_iou(Bbox a, Bbox b);
    void get_final_box(FrameSize &frame_size, vector<PlateDetectionInfo> &results);

    std::unique_ptr<ai2d_builder> ai2d_builder_;
    runtime_tensor ai2d_in_tensor_;
    runtime_tensor ai2d_out_tensor_;
    FrameCHWSize isp_shape_;

    int min_size_;
    float obj_thresh_;
    float nms_thresh_;
    int objs_num_;

    NMSRoiObj *so_;
    float *boxes_;
    float *landmarks_;
    std::vector<uint8_t> bgr_; /* scratch for the per-frame channel swap */
};

#endif
