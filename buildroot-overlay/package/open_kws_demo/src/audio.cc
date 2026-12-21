/* Copyright (c) 2026, Canaan Bright Sight Co., Ltd
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "audio.h"

#include <cmath>
#include <stdexcept>

namespace {

[[noreturn]] void fail(const char *what, const std::string &device, int err)
{
    throw std::runtime_error(std::string(what) + " " + device + ": " + snd_strerror(err));
}

// Interleaved S16_LE at rate, mono if the device allows it, else stereo.
// buffer_frames is a lower bound: the buffer must ride out a slow UI tick.
unsigned configure(snd_pcm_t *pcm, const std::string &device, unsigned rate,
                   snd_pcm_uframes_t period_frames, snd_pcm_uframes_t buffer_frames)
{
    snd_pcm_hw_params_t *hw;
    snd_pcm_hw_params_alloca(&hw);
    int err = snd_pcm_hw_params_any(pcm, hw);
    if (err < 0)
        fail("no hw params for", device, err);
    if ((err = snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0)
        fail("interleaved access refused by", device, err);
    if ((err = snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE)) < 0)
        fail("S16_LE refused by", device, err);
    unsigned channels = 1;
    if (snd_pcm_hw_params_set_channels(pcm, hw, 1) < 0) {
        channels = 2;
        if ((err = snd_pcm_hw_params_set_channels(pcm, hw, 2)) < 0)
            fail("neither mono nor stereo accepted by", device, err);
    }
    unsigned got = rate;
    if ((err = snd_pcm_hw_params_set_rate_near(pcm, hw, &got, nullptr)) < 0)
        fail("rate refused by", device, err);
    if (got != rate)
        throw std::runtime_error(device + ": " + std::to_string(rate) +
                                 " Hz not supported (nearest " + std::to_string(got) + ")");
    snd_pcm_uframes_t period = period_frames;
    snd_pcm_hw_params_set_period_size_near(pcm, hw, &period, nullptr);
    snd_pcm_uframes_t buffer = buffer_frames;
    snd_pcm_hw_params_set_buffer_size_near(pcm, hw, &buffer);
    if ((err = snd_pcm_hw_params(pcm, hw)) < 0)
        fail("cannot configure", device, err);
    return channels;
}

int16_t saturate(double v)
{
    if (v > 32767.0)
        return 32767;
    if (v < -32768.0)
        return -32768;
    return (int16_t)std::lrint(v);
}

} // namespace

// ---------------------------------------------------------------- microphone

void Microphone::open(const std::string &device, unsigned rate, size_t chunk)
{
    close();
    int err = snd_pcm_open(&pcm_, device.c_str(), SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK);
    if (err < 0) {
        pcm_ = nullptr;
        fail("cannot open capture device", device, err);
    }
    try {
        // 1 s of buffer: enrollment steps and redraws may hold the loop up,
        // and a chunk lost in detection is a wake word missed.
        channels_ = configure(pcm_, device, rate, chunk / 4, rate);
    } catch (...) {
        close();
        throw;
    }
    chunk_ = chunk;
    raw_.assign(chunk * channels_, 0);
    have_ = 0;
    if ((err = snd_pcm_start(pcm_)) < 0) {
        close();
        fail("cannot start capture on", device, err);
    }
}

void Microphone::close()
{
    if (pcm_) {
        snd_pcm_drop(pcm_);
        snd_pcm_close(pcm_);
        pcm_ = nullptr;
    }
}

bool Microphone::read(std::vector<int16_t> &out)
{
    if (!pcm_)
        return false;
    while (have_ < chunk_) {
        snd_pcm_sframes_t n = snd_pcm_readi(pcm_, &raw_[have_ * channels_], chunk_ - have_);
        if (n == -EAGAIN)
            return false;
        if (n < 0) {
            // Overrun (or suspend): the partial chunk no longer joins up with
            // what follows, so drop it and restart the stream.
            have_ = 0;
            if (snd_pcm_recover(pcm_, (int)n, 1) < 0 || snd_pcm_start(pcm_) < 0)
                return false;
            continue;
        }
        have_ += (size_t)n;
    }
    have_ = 0;
    out.resize(chunk_);
    for (size_t i = 0; i < chunk_; i++)
        out[i] = gain_ == 1.0 ? raw_[i * channels_] : saturate(raw_[i * channels_] * gain_);
    return true;
}

void Microphone::discard()
{
    std::vector<int16_t> sink;
    while (read(sink)) {
    }
}

// ---------------------------------------------------------------- speaker

void Speaker::open(const std::string &device, unsigned rate)
{
    close();
    int err = snd_pcm_open(&pcm_, device.c_str(), SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK);
    if (err < 0) {
        pcm_ = nullptr;
        fail("cannot open playback device", device, err);
    }
    try {
        // Room for a whole prompt, so play() can hand it over in one write.
        channels_ = configure(pcm_, device, rate, rate / 50, rate);
    } catch (...) {
        close();
        throw;
    }
}

void Speaker::close()
{
    if (pcm_) {
        snd_pcm_drop(pcm_);
        snd_pcm_close(pcm_);
        pcm_ = nullptr;
    }
}

void Speaker::play(const std::vector<int16_t> &pcm)
{
    if (!pcm_ || pcm.empty())
        return;
    std::vector<int16_t> frames(pcm.size() * channels_);
    for (size_t i = 0; i < pcm.size(); i++)
        for (unsigned c = 0; c < channels_; c++)
            frames[i * channels_ + c] = pcm[i];
    snd_pcm_drop(pcm_);
    snd_pcm_prepare(pcm_);
    size_t done = 0;
    // The buffer holds a second of audio, so a prompt goes in at once; the
    // loop only matters for a long user-supplied wav, and stops when full.
    while (done < pcm.size()) {
        snd_pcm_sframes_t n = snd_pcm_writei(pcm_, &frames[done * channels_], pcm.size() - done);
        if (n == -EAGAIN)
            break;
        if (n < 0) {
            if (snd_pcm_recover(pcm_, (int)n, 1) < 0)
                break;
            continue;
        }
        done += (size_t)n;
    }
}
