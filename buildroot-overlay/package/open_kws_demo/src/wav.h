/* Copyright (c) 2026, Canaan Bright Sight Co., Ltd
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * 16-bit PCM WAV files: the enrollment clips and an optional wake-up prompt.
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Writes mono 16-bit PCM. Returns false on an I/O error.
bool save_wav(const std::string &path, const std::vector<int16_t> &pcm, unsigned rate);

// Reads 16-bit PCM; of a multi-channel file only the first channel is kept.
// Returns false when the file is missing or not 16-bit PCM.
bool read_wav(const std::string &path, std::vector<int16_t> &pcm, unsigned *rate = nullptr);
