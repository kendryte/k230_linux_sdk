/* Copyright (c) 2026, Canaan Bright Sight Co., Ltd
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "wav.h"

#include <cstdio>
#include <cstring>

namespace {

void put16(unsigned char *p, uint16_t v)
{
    p[0] = v & 0xff;
    p[1] = v >> 8;
}

void put32(unsigned char *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (v >> (8 * i)) & 0xff;
}

uint16_t get16(const unsigned char *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

uint32_t get32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

} // namespace

bool save_wav(const std::string &path, const std::vector<int16_t> &pcm, unsigned rate)
{
    FILE *f = fopen(path.c_str(), "wb");
    if (!f)
        return false;
    uint32_t data = (uint32_t)(pcm.size() * 2);
    unsigned char h[44];
    memcpy(h, "RIFF", 4);
    put32(h + 4, 36 + data);
    memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16);
    put16(h + 20, 1); // PCM
    put16(h + 22, 1); // mono
    put32(h + 24, rate);
    put32(h + 28, rate * 2);
    put16(h + 32, 2);
    put16(h + 34, 16);
    memcpy(h + 36, "data", 4);
    put32(h + 40, data);
    bool ok = fwrite(h, 1, sizeof(h), f) == sizeof(h) &&
              fwrite(pcm.data(), 2, pcm.size(), f) == pcm.size(); // little endian host
    return fclose(f) == 0 && ok;
}

bool read_wav(const std::string &path, std::vector<int16_t> &pcm, unsigned *rate)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    unsigned char h[12];
    bool ok = false;
    unsigned channels = 0, bits = 0;
    if (fread(h, 1, 12, f) == 12 && !memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVE", 4)) {
        unsigned char ck[8];
        while (fread(ck, 1, 8, f) == 8) {
            uint32_t size = get32(ck + 4);
            if (!memcmp(ck, "fmt ", 4) && size >= 16) {
                unsigned char fmt[16];
                if (fread(fmt, 1, 16, f) != 16)
                    break;
                if (get16(fmt) != 1) // PCM only
                    break;
                channels = get16(fmt + 2);
                if (rate)
                    *rate = get32(fmt + 4);
                bits = get16(fmt + 14);
                fseek(f, (long)(size - 16 + (size & 1)), SEEK_CUR);
            } else if (!memcmp(ck, "data", 4)) {
                if (bits != 16 || channels == 0)
                    break;
                std::vector<int16_t> all(size / 2);
                size_t got = fread(all.data(), 2, all.size(), f);
                all.resize(got - got % channels);
                pcm.resize(all.size() / channels);
                for (size_t i = 0; i < pcm.size(); i++)
                    pcm[i] = all[i * channels];
                ok = true;
                break;
            } else {
                fseek(f, (long)(size + (size & 1)), SEEK_CUR);
            }
        }
    }
    fclose(f);
    return ok;
}
