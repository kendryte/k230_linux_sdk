/* Copyright (c) 2026, Canaan Bright Sight Co., Ltd
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * The Open-KWS application: the LVGL screen, the enrollment / detection state
 * machine and the enroll files. All signal processing lives in libopen_kws,
 * reached through kws::Engine.
 */
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "lvgl/lvgl.h"

#include "audio.h"
#include "kws_engine.h"
#include "ui_text.h"

struct AppOptions {
    std::string root;      // install directory, ending in '/'
    std::string font;      // CJK TrueType font; Chinese UI text needs it
    std::string lang;      // start language, "" = last used or Chinese
    std::string wake_sound = "chime"; // "chime", a 16 kHz wav, or "none"
};

class App {
public:
    // root_obj: the area the UI is laid out in, w x h pixels.
    App(const AppOptions &opt, Microphone &mic, Speaker &speaker, lv_obj_t *root_obj, int w,
        int h);
    ~App();

    // One pass of the main loop: a pending UI action, at most one audio
    // chunk or one enrollment step, and the timeouts. Never throws; errors
    // stop detection or cancel the enrollment and show up on the status line.
    void tick();

private:
    enum State { IDLE, READY, RECORDING, COMPUTING, DETECTING };
    enum ActionKind { A_NONE, A_ENROLL, A_RECORD, A_DETECT, A_CLEAR, A_LANG, A_SENS, A_DELETE };
    struct Action {
        ActionKind kind = A_NONE;
        int arg = 0; // language / tier / keyword row
    };

    // ---- language
    void open_language(kws::Lang lang, bool first);
    void switch_language(kws::Lang lang);
    const UiText &t() const { return ui_text(lang_); }

    // ---- layout helpers
    int px(double v) const;
    const lv_font_t *font(int size);
    lv_obj_t *box(lv_obj_t *parent, int flow = -1, int64_t bg = -1, int radius = 0, int pad = 0,
                  int gap = 0);
    lv_obj_t *label(lv_obj_t *parent, const std::string &text, int size = 17,
                    uint32_t color = 0xE6EDF3);
    std::pair<lv_obj_t *, lv_obj_t *> button(lv_obj_t *parent, const std::string &text,
                                             ActionKind action, uint32_t color);
    void on_click(lv_obj_t *obj, Action action);
    void set_text(lv_obj_t *label, const std::string &text);

    // ---- UI
    void build_ui();
    void build_language(lv_obj_t *parent);
    void build_sensitivity(lv_obj_t *parent);
    void style_sensitivity();
    void rebuild_list();
    void apply_sensitivity();
    void set_status(const std::string &text);
    void enable(lv_obj_t *btn, bool on);
    void refresh();

    // ---- keyword files
    std::vector<std::string> list_enroll_dir() const;
    std::string next_kw_id() const;
    void load_keywords();
    void save_settings();
    void save_keyword(const kws::Json &rec);
    int remove_files(const std::vector<std::string> &names);
    void delete_keyword(const std::string &kw_id);
    void clear_all();

    // ---- actions
    void handle_action(Action action);
    void abort_enroll();
    void fail_enroll(const std::string &text);

    // ---- recording
    void track_noise(double rms);
    bool is_speech(double rms) const;
    void on_record_chunk(const std::vector<int16_t> &pcm, double rms);
    void finish_recording();

    // ---- enrollment
    void compute_step();
    bool finalize_step();

    // ---- detection
    void hide_wake();
    void show_level(double rms, double peak = 0.0);
    void on_wake(const std::vector<kws::Event> &events);
    void on_detect_chunk(const std::vector<int16_t> &pcm);
    void set_vad(bool on);

    void tick_inner();

    AppOptions opt_;
    Microphone &mic_;
    Speaker &speaker_;
    std::vector<int16_t> chime_;
    lv_obj_t *root_;
    int w_, h_;
    bool landscape_;
    double scale_;
    std::map<int, lv_font_t *> fonts_;

    std::vector<kws::Lang> langs_;
    kws::Lang lang_;
    std::unique_ptr<kws::Engine> eng_;
    State state_ = IDLE;
    std::vector<kws::Json> recs_; // registered records, same order as the engine
    std::vector<std::vector<int16_t>> clips_; // accepted takes of this enrollment
    std::vector<std::vector<int16_t>> rec_chunks_;
    int rec_n_ = 0;      // chunks read since the recording started
    bool rec_speech_ = false;
    int rec_silence_ = 0;
    int rec_onset_ = 0;  // consecutive chunks above the speech gate
    int rec_voiced_ = 0; // non-silent chunks since speech started
    std::optional<double> noise_; // noise floor (rms), frozen while recording
    std::vector<double> noise_hist_; // recent chunk levels while not recording
    Action pending_;
    int64_t clear_armed_ = 0; // deadline of the clear-all confirmation
    std::optional<std::pair<std::string, int64_t>> del_armed_; // (kw_id, deadline)
    int64_t wake_until_ = 0;
    int n_push_ = 0;
    int sens_idx_ = 0;
    std::map<lv_obj_t *, std::string> text_;

    // Finishing an enrollment, one unit of work per tick so the UI stays live.
    struct Finalizer {
        enum Stage { RESULT, CONFUSION, PROBE } stage = RESULT;
        std::string kw_id;
        kws::Json rec;
        std::vector<std::pair<std::string, std::string>> jobs; // (kw_id, clip file)
        size_t job = 0;
        bool announced = false;
    };
    std::optional<Finalizer> fin_;

    // widgets
    lv_obj_t *status_ = nullptr, *chart_ = nullptr, *level_ = nullptr, *vad_ = nullptr;
    lv_obj_t *timing_ = nullptr, *wake_ = nullptr, *list_title_ = nullptr, *kw_list_ = nullptr;
    lv_chart_series_t *ser_score_ = nullptr, *ser_th_ = nullptr;
    lv_obj_t *btn_enroll_ = nullptr, *btn_enroll_lbl_ = nullptr;
    lv_obj_t *btn_rec_ = nullptr, *btn_rec_lbl_ = nullptr;
    lv_obj_t *btn_det_ = nullptr, *btn_det_lbl_ = nullptr;
    lv_obj_t *btn_clear_ = nullptr, *btn_clear_lbl_ = nullptr;
    std::vector<std::pair<kws::Lang, std::pair<lv_obj_t *, lv_obj_t *>>> lang_btns_;
    std::vector<std::pair<lv_obj_t *, lv_obj_t *>> sens_btns_;
    std::optional<bool> level_clip_, vad_on_;
};
