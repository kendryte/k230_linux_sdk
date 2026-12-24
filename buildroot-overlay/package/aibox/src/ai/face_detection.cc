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
 * CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
 * INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 * NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */
#include "face_detection.h"

#include <cfloat>

extern float kAnchors320[4200][4];
extern float kAnchors640[16800][4];
static float (*g_anchors)[4];

/* The ImageNet channel means, which is what this model was trained to see
 * where the letterbox padding is. */
static const float kPadRGB[3] = { 104, 117, 123 };

int nms_comparator(const void *pa, const void *pb)
{
    NMSRoiObj a = *(NMSRoiObj *)pa;
    NMSRoiObj b = *(NMSRoiObj *)pb;
    float diff = a.confidence - b.confidence;

    if (diff < 0)
        return 1;
    else if (diff > 0)
        return -1;
    return 0;
}

// for video
FaceDetection::FaceDetection(const char *kmodel_file, float obj_thresh,float nms_thresh, FrameCHWSize isp_shape, const int debug_mode) : obj_thresh_(obj_thresh), AIBase(kmodel_file,"FaceDetection", debug_mode)
{
    model_name_ = "FaceDetection";
    nms_thresh_ = nms_thresh;
    int net_len = input_shapes_[0][2]; // input_shapes_[0][2]==input_shapes_[0][3]
    min_size_ = (net_len == 320 ? 200 : 800);
    g_anchors = (net_len == 320 ? kAnchors320 : kAnchors640);
    objs_num_ = min_size_ * (1 + 4 + 16);

    heads_[0] = { 0, 16 * min_size_ / 2 };
    heads_[1] = { heads_[0].base + 2 * heads_[0].size, 4 * min_size_ / 2 };
    heads_[2] = { heads_[1].base + 2 * heads_[1].size, 1 * min_size_ / 2 };

    /* The two-class softmax that turns the confidence head into a score is
     * sigmoid(x1 - x0), which is monotonic, so an anchor can be accepted or
     * rejected by comparing that difference against the threshold in logit
     * space. A hair of slack keeps the exact decision in get_final_box. */
    if (obj_thresh_ <= 0.0f)
        screen_ = -FLT_MAX;
    else if (obj_thresh_ >= 1.0f)
        screen_ = FLT_MAX;
    else
        screen_ = logf(obj_thresh_ / (1.0f - obj_thresh_)) - 1e-3f;

    cand_cnt_ = 0;
    so_ = new NMSRoiObj[objs_num_];
    cand_box_ = new Bbox[objs_num_];

    // ai2d_in_tensor to isp
    isp_shape_ = isp_shape;
    dims_t in_shape{1, isp_shape.channel, isp_shape.height, isp_shape.width};

    ai2d_out_tensor_ = get_input_tensor(0);

    // fixed padding resize param
    ai2d_build_letterbox(isp_shape, {input_shapes_[0][3], input_shapes_[0][2]}, ai2d_builder_, ai2d_out_tensor_, kPadRGB);
}

// ai2d for video
void FaceDetection::pre_process(runtime_tensor& img_data)
{
    ScopedTiming st(model_name_ + " pre_process video", debug_mode_);
    ai2d_builder_->invoke(img_data, ai2d_out_tensor_).expect("error occurred in ai2d running");
}

void FaceDetection::inference()
{
    this->run();
    this->get_output();
}

void FaceDetection::post_process(FrameSize frame_size, vector<FaceDetectionInfo> &results)
{
    ScopedTiming st(model_name_ + " post_process", debug_mode_);

    /* Only the anchors that can clear obj_thresh_ are scored, decoded and
     * sorted; the rest never leave the raw output tensors. */
    cand_cnt_ = 0;
    screen_conf(p_outputs_[3], 0, heads_[0].size);
    screen_conf(p_outputs_[4], 1, heads_[1].size);
    screen_conf(p_outputs_[5], 2, heads_[2].size);
    qsort(so_, cand_cnt_, sizeof(NMSRoiObj), nms_comparator);

    get_final_box(frame_size, results);
}

void FaceDetection::get_final_box(FrameSize &frame_size, vector<FaceDetectionInfo> &results)
{
    int i, j;

    /* Decode once per candidate rather than once per IoU test. */
    for (i = 0; i < cand_cnt_; ++i)
        cand_box_[i] = decode_box(so_[i].index);

    for (i = 0; i < cand_cnt_; ++i)
    {
        if (so_[i].confidence < obj_thresh_)
            continue;
        FaceDetectionInfo obj;
        obj.bbox = cand_box_[i];
        obj.sparse_kps = decode_landmark(so_[i].index);

        for (j = i + 1; j < cand_cnt_; ++j)
        {
            if (so_[j].confidence < obj_thresh_)
                continue;
            if (box_iou(obj.bbox, cand_box_[j]) >= nms_thresh_) // thres
                so_[j].confidence = 0;
        }
        obj.score = so_[i].confidence;
        results.push_back(obj);
    }

    // for src img
    int max_src_size = std::max(frame_size.width, frame_size.height);
    for (int i = 0; i < results.size(); ++i)
    {
        auto &l = results[i].sparse_kps;
        for (uint32_t ll = 0; ll < 5; ll++)
        {
            l.points[2 * ll + 0] = l.points[2 * ll + 0] * max_src_size;
            l.points[2 * ll + 1] = l.points[2 * ll + 1] * max_src_size;
        }

        auto &b = results[i].bbox;
        float x1 = (b.x + b.w / 2) * max_src_size;
        float x0 = (b.x - b.w / 2) * max_src_size;
        float y0 = (b.y - b.h / 2) * max_src_size;
        float y1 = (b.y + b.h / 2) * max_src_size;
        x1 = std::max(float(0), std::min(x1, float(frame_size.width)));
        x0 = std::max(float(0), std::min(x0, float(frame_size.width)));
        y0 = std::max(float(0), std::min(y0, float(frame_size.height)));
        y1 = std::max(float(0), std::min(y1, float(frame_size.height)));
        b.x = x0;
        b.y = y0;
        b.w = x1 - x0;
        b.h = y1 - y0;
    }
}

void FaceDetection::local_softmax(float *x, float *dx, uint32_t len)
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

void FaceDetection::screen_conf(const float *conf, int head, int size)
{
    /* The anchor at column ww of row hh is at (hh * CONF_SIZE + cc) * size + ww,
     * so each (hh, cc) plane is contiguous and can be walked in order. */
    for (int hh = 0; hh < 2; hh++)
    {
        const float *x0 = conf + (hh * CONF_SIZE + 0) * size;
        const float *x1 = conf + (hh * CONF_SIZE + 1) * size;
        for (int ww = 0; ww < size; ww++)
        {
            if (x1[ww] - x0[ww] < screen_)
                continue;
            float confidence[CONF_SIZE] = { x0[ww], x1[ww] };
            local_softmax(confidence, confidence, CONF_SIZE);
            so_[cand_cnt_].index = heads_[head].base + ww * 2 + hh;
            so_[cand_cnt_].confidence = confidence[1];
            cand_cnt_ += 1;
        }
    }
}

int FaceDetection::split_index(int obj_index, int &ww, int &hh) const
{
    int h = (obj_index >= heads_[2].base) ? 2 : (obj_index >= heads_[1].base ? 1 : 0);
    int local = obj_index - heads_[h].base;
    ww = local / 2;
    hh = local % 2;
    return h;
}

Bbox FaceDetection::decode_box(int obj_index)
{
    int ww, hh;
    int h = split_index(obj_index, ww, hh);
    const float *loc = p_outputs_[0 + h];
    int size = heads_[h].size;

    float cx, cy, w, hgt;
    cx = loc[(hh * LOC_SIZE + 0) * size + ww];
    cy = loc[(hh * LOC_SIZE + 1) * size + ww];
    w = loc[(hh * LOC_SIZE + 2) * size + ww];
    hgt = loc[(hh * LOC_SIZE + 3) * size + ww];
    cx = g_anchors[obj_index][0] + cx * 0.1 * g_anchors[obj_index][2];
    cy = g_anchors[obj_index][1] + cy * 0.1 * g_anchors[obj_index][3];
    w = g_anchors[obj_index][2] * expf(w * 0.2);
    hgt = g_anchors[obj_index][3] * expf(hgt * 0.2);
    Bbox box;
    box.x = cx;
    box.y = cy;
    box.w = w;
    box.h = hgt;
    return box;
}

SparseLandmarks FaceDetection::decode_landmark(int obj_index)
{
    int ww, hh;
    int h = split_index(obj_index, ww, hh);
    const float *landms = p_outputs_[6 + h];
    int size = heads_[h].size;

    SparseLandmarks landmark;
    for (uint32_t ll = 0; ll < 5; ll++)
    {
        landmark.points[2 * ll + 0] = g_anchors[obj_index][0] + landms[(hh * LAND_SIZE + 2 * ll + 0) * size + ww] * 0.1 * g_anchors[obj_index][2];
        landmark.points[2 * ll + 1] = g_anchors[obj_index][1] + landms[(hh * LAND_SIZE + 2 * ll + 1) * size + ww] * 0.1 * g_anchors[obj_index][3];
    }
    return landmark;
}

float FaceDetection::overlap(float x1, float w1, float x2, float w2)
{
    float l1 = x1 - w1 / 2;
    float l2 = x2 - w2 / 2;
    float left = l1 > l2 ? l1 : l2;
    float r1 = x1 + w1 / 2;
    float r2 = x2 + w2 / 2;
    float right = r1 < r2 ? r1 : r2;
    return right - left;
}

float FaceDetection::box_intersection(Bbox a, Bbox b)
{
    float w = overlap(a.x, a.w, b.x, b.w);
    float h = overlap(a.y, a.h, b.y, b.h);

    if (w < 0 || h < 0)
        return 0;
    return w * h;
}

float FaceDetection::box_union(Bbox a, Bbox b)
{
    float i = box_intersection(a, b);
    float u = a.w * a.h + b.w * b.h - i;

    return u;
}

float FaceDetection::box_iou(Bbox a, Bbox b)
{
    return box_intersection(a, b) / box_union(a, b);
}

FaceDetection::~FaceDetection()
{
    ScopedTiming st(model_name_ + " ~FaceDetection", debug_mode_);
    delete[] so_;
    delete[] cand_box_;
}
