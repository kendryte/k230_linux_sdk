/* Copyright (c) 2026, Canaan Bright Sight Co., Ltd
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * UI text. Both languages have exactly the same entries and the whole set is
 * swapped on a language switch: Chinese wake words come with a Chinese UI,
 * English ones with an English UI. The format strings are printf formats.
 */
#pragma once

#include <string>

#include "kws_engine.h"

struct UiText {
    const char *title, *chart, *level, *kw_count, *no_kw;
    const char *new_word, *cancel, *rec_n, *recording, *rec;
    const char *detect, *stop, *clear, *clear_q, *del, *del_q;
    const char *verify, *th, *wake;
    const char *loaded, *bad_files, *start_hint, *lang_switched;
    const char *enroll_start, *enroll_full, *say_now, *recording_now;
    const char *take_ok, *take_ok_noisy, *take_bad, *take_noisy, *no_speech_take;
    const char *computing, *computing_n, *sim_check, *sim_check_n;
    const char *enrolled, *fail, *too_similar, *reverse_similar, *cancelled;
    const char *detecting, *det_stopped, *woke, *woke_weak;
    const char *deleted, *del_hint, *clear_hint, *cleared, *del_cancel, *clear_cancel;
    const char *sens, *timing, *det_err, *enroll_err;
};

const UiText &ui_text(kws::Lang lang);

// A take rejected by the enroller ("too short", "clipped", ...), explained.
std::string ui_reason(kws::Lang lang, const std::string &reason);
// An enrollment error ("keyword too short", ...), explained.
std::string ui_error(kws::Lang lang, const std::string &error);
