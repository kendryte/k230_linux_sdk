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
#include "plate_reco.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace hrt = nncase::runtime::host_runtime_tensor;
using nncase::runtime::sync_op_t;
using nncase::runtime::map_access_;

PlateReco::PlateReco(const char *kmodel_file, int dict_size,
		     const int debug_mode)
	: AIBase(kmodel_file, "PlateReco", debug_mode), dict_size_(dict_size)
{
	model_name_ = "PlateReco";

	/* The same 74-entry dictionary the vendor demo decodes with: index 0
	 * is the CTC blank, entries 1.. come back as dict[index - 1]. */
	const char *d[] = {
		"挂", "使", "领", "澳", "港", "皖", "沪", "津", "渝", "冀",
		"晋", "蒙", "辽", "吉", "黑", "苏", "浙", "京", "闽", "赣",
		"鲁", "豫", "鄂", "湘", "粤", "桂", "琼", "川", "贵", "云",
		"藏", "陕", "甘", "青", "宁", "新", "警", "学",
		"0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
		"A", "B", "C", "D", "E", "F", "G", "H", "J", "K", "L", "M",
		"N", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z",
		"_", "-",
	};
	dict_.assign(d, d + sizeof(d) / sizeof(d[0]));

	in_w_ = input_shapes_[0][3];
	in_h_ = input_shapes_[0][2];
	in_tensor_ = get_input_tensor(0);
}

PlateReco::~PlateReco()
{
}

/*
 * The four corners arrive in no particular order. Sort by x, then y
 * within each half: the left pair gives top-left / bottom-left, the
 * right pair top-right / bottom-right.
 */
static void order_corners(const float c[8], double o[8])
{
	int idx[4] = { 0, 1, 2, 3 };

	for (int i = 0; i < 4; i++)
		for (int j = i + 1; j < 4; j++)
			if (c[2 * idx[j]] < c[2 * idx[i]]) {
				int t = idx[i];
				idx[i] = idx[j];
				idx[j] = t;
			}
	if (c[2 * idx[0] + 1] > c[2 * idx[1] + 1]) {
		int t = idx[0];
		idx[0] = idx[1];
		idx[1] = t;
	}
	if (c[2 * idx[2] + 1] > c[2 * idx[3] + 1]) {
		int t = idx[2];
		idx[2] = idx[3];
		idx[3] = t;
	}
	/* tl, tr, br, bl - clockwise, the order the rectangle below is
	 * given in. Getting this wrong crosses the mapping and the middle
	 * of the crop lands outside the source. */
	const int ord[4] = { idx[0], idx[2], idx[3], idx[1] };

	for (int i = 0; i < 4; i++) {
		o[2 * i] = c[2 * ord[i]];
		o[2 * i + 1] = c[2 * ord[i] + 1];
	}
}

/* Solve the 3x3 homography (up to scale) mapping dst -> src, four point
 * pairs each given as x, y. Gaussian elimination on the 8x8 system. */
void PlateReco::solve_homography(const double dst[8], const double sp[8],
				 double hm[9])
{
	double a[8][9] = {};

	for (int i = 0; i < 4; i++) {
		const double dx = dst[2 * i], dy = dst[2 * i + 1];
		const double sx = sp[2 * i], sy = sp[2 * i + 1];

		a[2 * i][0] = dx;  a[2 * i][1] = dy;  a[2 * i][2] = 1;
		a[2 * i][6] = -dx * sx; a[2 * i][7] = -dy * sx;
		a[2 * i][8] = sx;
		a[2 * i + 1][3] = dx; a[2 * i + 1][4] = dy; a[2 * i + 1][5] = 1;
		a[2 * i + 1][6] = -dx * sy; a[2 * i + 1][7] = -dy * sy;
		a[2 * i + 1][8] = sy;
	}

	for (int col = 0; col < 8; col++) {
		int pivot = col;
		for (int r = col + 1; r < 8; r++)
			if (std::fabs(a[r][col]) > std::fabs(a[pivot][col]))
				pivot = r;
		if (pivot != col)
			for (int c2 = col; c2 < 9; c2++)
				std::swap(a[col][c2], a[pivot][c2]);
		if (std::fabs(a[col][col]) < 1e-12) {
			for (int i = 0; i < 9; i++)
				hm[i] = 0;
			hm[8] = 1;
			return;
		}
		for (int r = 0; r < 8; r++) {
			if (r == col)
				continue;
			const double f = a[r][col] / a[col][col];
			for (int c2 = col; c2 < 9; c2++)
				a[r][c2] -= f * a[col][c2];
		}
	}

	hm[0] = a[0][8] / a[0][0]; hm[1] = a[1][8] / a[1][1];
	hm[2] = a[2][8] / a[2][2];
	hm[3] = a[3][8] / a[3][3]; hm[4] = a[4][8] / a[4][4];
	hm[5] = a[5][8] / a[5][5];
	hm[6] = a[6][8] / a[6][6]; hm[7] = a[7][8] / a[7][7];
	hm[8] = 1.0;
}

bool PlateReco::recognize(nncase::runtime::runtime_tensor &src_t,
			  unsigned w, unsigned h, const float corners[8],
			  std::string &out)
{
	double q[8];

	order_corners(corners, q);

	/* The crop's size comes from the quad's edges, the longer pair the
	 * width - the same choice the vendor makes for rotated plates. */
	const double ew = std::hypot(q[2] - q[0], q[3] - q[1]);
	const double eh = std::hypot(q[4] - q[2], q[5] - q[3]);
	const double cw = std::max(ew, eh), ch = std::min(ew, eh);

	if (cw < 12 || ch < 4)
		return false; /* too small to read anything off */

	/* Map the model's input rectangle straight onto the quad: the
	 * homography covers both the perspective and the resize. */
	const double dst[8] = { 0, 0, cw, 0, cw, ch, 0, ch };
	double hm[9];

	solve_homography(dst, q, hm);

	/* Both mappings have to be gone before run(): the KPU sets up its
	 * own view of the inputs, and a live host mapping at that moment
	 * kills the process. The sampling therefore lives in its own
	 * scope. */
	{
		auto src_buf = src_t.impl()
				       ->to_host()
				       .unwrap()
				       ->buffer()
				       .as_host()
				       .unwrap()
				       .map(map_access_::map_read)
				       .unwrap()
				       .buffer();
		const uint8_t *src =
			reinterpret_cast<const uint8_t *>(src_buf.data());
		auto in_buf = in_tensor_
				      .impl()
				      ->to_host()
				      .unwrap()
				      ->buffer()
				      .as_host()
				      .unwrap()
				      .map(map_access_::map_write)
				      .unwrap()
				      .buffer();
		uint8_t *dst_px = reinterpret_cast<uint8_t *>(in_buf.data());
		const uint64_t plane = (uint64_t)w * h;

	for (unsigned v = 0; v < in_h_; v++) {
		const double gy = (v + 0.5) * ch / in_h_ - 0.5;
		for (unsigned u = 0; u < in_w_; u++) {
			const double gx = (u + 0.5) * cw / in_w_ - 0.5;

			const double den = hm[6] * gx + hm[7] * gy + 1.0;
			double fx = -1, fy = -1;

			if (std::fabs(den) > 1e-9) {
				fx = (hm[0] * gx + hm[1] * gy + hm[2]) / den;
				fy = (hm[3] * gx + hm[4] * gy + hm[5]) / den;
			}
			if (fx < 0 || fy < 0 || fx > (double)(w - 1) ||
			    fy > (double)(h - 1)) {
				dst_px[(size_t)v * in_w_ + u] = 0;
				continue;
			}

			const unsigned x0 = (unsigned)fx, y0 = (unsigned)fy;
			const unsigned x1 = x0 + 1 < w ? x0 + 1 : x0;
			const unsigned y1 = y0 + 1 < h ? y0 + 1 : y0;
			const double rx = fx - x0, ry = fy - y0;

			/* The model reads grayscale, one plane; the luminance
			 * is taken off the BGR source as it is sampled. */
			double val = 0;

			for (int c = 0; c < 3; c++) {
				const uint8_t *p0 = src + (size_t)c * plane +
						    (size_t)y0 * w;
				const uint8_t *p1 = src + (size_t)c * plane +
						    (size_t)y1 * w;
				const double ch =
					p0[x0] * (1 - rx) * (1 - ry) +
					p0[x1] * rx * (1 - ry) +
					p1[x1] * rx * ry +
					p1[x0] * (1 - rx) * ry;
				const double k = c == 0 ? 0.114 :
						 c == 1 ? 0.587 : 0.299;

				val += ch * k;
			}

			dst_px[(size_t)v * in_w_ + u] = (uint8_t)(val + 0.5);
		}
		}
	}

	hrt::sync(in_tensor_, sync_op_t::sync_write_back, true)
		.expect("sync write_back failed");

	this->run();
	this->get_output();

	out.clear();
	post_process(out);
	return !out.empty();
}

void PlateReco::post_process(std::string &results)
{
	const float *output = p_outputs_[0];
	const int steps = (int)(in_w_ / 4);

	std::vector<int> result;
	for (int i = 0; i < steps; i++) {
		float maxs = -10.f;
		int index = -1;
		for (int j = 0; j < dict_size_; j++) {
			if (maxs < output[i * dict_size_ + j]) {
				index = j;
				maxs = output[i * dict_size_ + j];
			}
		}
		result.push_back(index);
	}

	for (int i = 0; i < steps; i++) {
		if (result[i] >= 0 && result[i] != 0 &&
		    !(i > 0 && result[i - 1] == result[i]))
			results += dict_[result[i] - 1];
	}
}
