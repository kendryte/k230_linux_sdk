/* Copyright (c) 2026, Canaan Bright Sight Co., Ltd
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Microphone and speaker through ALSA, 16 kHz mono int16.
 *
 * Both devices are opened non-blocking: the UI loop polls the microphone for
 * one whole chunk at a time and runs LVGL in between, so a touch is sampled
 * every few milliseconds instead of once per 160 ms chunk. Frames wait in the
 * ALSA buffer meanwhile.
 *
 * The K230 codec has no hardware volume control under Linux (its only mixer
 * control is "Codec Route"), so the microphone gain is applied in software.
 */
#pragma once

#include <alsa/asoundlib.h>

#include <cstdint>
#include <string>
#include <vector>

class Microphone {
public:
    ~Microphone() { close(); }

    // Throws std::runtime_error when the device cannot be configured.
    void open(const std::string &device, unsigned rate, size_t chunk);
    void close();

    // One whole chunk of samples, or false when it has not arrived yet.
    // Never blocks; an overrun is recovered from silently.
    bool read(std::vector<int16_t> &out);
    // Throws away everything queued, e.g. while the UI is busy elsewhere.
    void discard();

    // Linear gain applied to every sample, saturating at full scale.
    void set_gain(double gain) { gain_ = gain; }

private:
    snd_pcm_t *pcm_ = nullptr;
    unsigned channels_ = 1; // the device may insist on stereo; we keep channel 0
    size_t chunk_ = 0;
    std::vector<int16_t> raw_;
    size_t have_ = 0; // frames of the current chunk already read
    double gain_ = 1.0;
};

class Speaker {
public:
    ~Speaker() { close(); }

    // Throws std::runtime_error when the device cannot be configured.
    void open(const std::string &device, unsigned rate);
    void close();
    bool is_open() const { return pcm_ != nullptr; }

    // Starts playing pcm and returns at once; a clip still playing is cut.
    void play(const std::vector<int16_t> &pcm);

private:
    snd_pcm_t *pcm_ = nullptr;
    unsigned channels_ = 1;
};
