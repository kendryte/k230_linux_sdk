/* Copyright (c) 2022, Canaan Bright Sight Co., Ltd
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
#ifndef _PLATE_RECO_H
#define _PLATE_RECO_H

/*
 * The licence-plate reader from the SDK's ai_demo, adapted like the
 * detector was: no OpenCV, no cv::Mat. The perspective crop that the
 * vendor does with warpPerspective is a homography solved here and
 * applied as one bilinear pass straight into the model's input tensor,
 * which is also the resize the vendor did afterwards - one resampling
 * instead of two.
 */

#include <string>
#include <vector>

#include "ai_base.h"

class PlateReco : public AIBase {
    public:
	PlateReco(const char *kmodel_file, int dict_size, const int debug_mode);
	~PlateReco();

	/**
	 * Read one plate out of @src. @corners is the plate's four corners
	 * as (x, y) pairs in @src's pixel space; @src is a BGR, planar,
	 * w x h image in a tensor. Returns false when the crop is
	 * degenerate or the model found nothing; @out is the UTF-8 plate
	 * text.
	 */
	bool recognize(nncase::runtime::runtime_tensor &src, unsigned w,
		       unsigned h, const float corners[8], std::string &out);

    private:
	void post_process(std::string &results);
	void solve_homography(const double dst[8], const double src_pts[8],
			      double h[9]);

	runtime_tensor in_tensor_; /* the model's own input */
	std::vector<std::string> dict_;
	int dict_size_;
	unsigned in_w_, in_h_; /* the model's input size */
};

#endif /* _PLATE_RECO_H */
