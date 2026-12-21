/* Copyright (c) 2026, Canaan Bright Sight Co., Ltd
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Register your own wake words by voice and detect them continuously:
 *   注册新词 / New word -> 录第N段 / Record take N (x3, each recording stops by
 *   itself when you finish speaking) -> 开始检测 / Start detect. Up to 8 words
 *   per language. A chime plays on every wake-up.
 *
 * The language button in the header switches between Chinese and English wake
 * words. They are separate models with separate enroll directories and
 * separate calibration, so switching reloads the engine; only one model is
 * resident at a time.
 *
 * A trigger must pass two stages: the CTC-forward score over the word's
 * threshold, then the weakest syllable of the word (forced alignment), which
 * rejects words that differ in a single syllable ("你好小楠" vs "你好小智",
 * "Hey Ken" vs "Hey Kendryte").
 */
#include "app.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <tuple>

#include <dirent.h>
#include <unistd.h>

#include "wav.h"

// =============================================================================
// Configuration
// =============================================================================

namespace {

// ---- detection
constexpr int64_t WAKE_SHOW_MS = 1500;

// ---- enrollment and recording
constexpr int N_CLIPS = 3;           // takes per keyword
constexpr int REC_END_SILENCE = 5;   // trailing silent chunks that end a take (0.8 s)
constexpr int REC_ONSET_CHUNKS = 2;  // chunks above the gate that start speech (0.32 s)
constexpr int REC_MIN_VOICED = 4;    // speech chunks needed before a take may end (0.64 s)
constexpr int REC_MAX_CHUNKS = 25;   // longest take (4 s); enrollment wants <= 2.5 s trimmed
constexpr int REC_WAIT_CHUNKS = 44;  // waiting for speech times out (7 s)
constexpr int REC_PREROLL = 3;       // chunks kept from before speech starts
constexpr size_t NOISE_WINDOW = 19;  // noise floor window (~3 s)
constexpr double SPEECH_RATIO = 2.5, SPEECH_MIN = 0.004;
constexpr double SPEECH_ABS = 0.03;
constexpr double SILENCE_RATIO = 1.8, SILENCE_MIN = 0.003;
constexpr double LEVEL_CLIP_PEAK = 0.98;
constexpr bool SAVE_CLIPS = true;          // the reverse similarity check needs them
constexpr double CONFUSION_MARGIN = -0.15; // similarity check headroom; lower is stricter
constexpr double VERIFY_CONFUSION_MARGIN = -0.5;

// ---- chime
constexpr int CHIME_TONES[][2] = {{880, 90}, {1320, 150}}; // Hz, ms
constexpr double CHIME_AMPLITUDE = 9000;

// ---- UI
constexpr int64_t CONFIRM_MS = 5000; // long enough to aim at the button again
constexpr int CHART_POINTS = 100;    // ~16 s of score history
constexpr double CHART_MIN = -8.0, CHART_MAX = 2.0; // y axis: score - threshold
constexpr double LEVEL_DB_RANGE = 70.0;
constexpr int MIN_TOUCH_PX = 40;     // smallest button height
constexpr uint32_t C_BG = 0x0F1318, C_CARD = 0x1A2029, C_ROW = 0x232B36;
constexpr uint32_t C_LINE = 0x2C3644, C_TEXT = 0xE6EDF3, C_MUTED = 0x8B98A5;
constexpr uint32_t C_ACCENT = 0x2F81F7, C_DANGER = 0xD9534F, C_OK = 0x3FB950, C_WARN = 0xFFD60A;
constexpr uint32_t KW_COLORS[] = {0x4FC3F7, 0xFFB74D, 0x81C784, 0xF06292,
                                  0xBA68C8, 0xFFF176, 0x4DB6AC, 0xE57373};

// ---- paths, relative to the install directory
const char *SETTINGS_JSON = "settings.json"; // last used language

// =============================================================================

int64_t now_ms()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

std::string fmt(const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    char buf[512];
    vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

uint32_t kw_color(size_t idx)
{
    return KW_COLORS[idx % (sizeof(KW_COLORS) / sizeof(KW_COLORS[0]))];
}

// Both stages of a keyword would pass on some audio (with headroom).
bool would_wake(double margin, const std::optional<double> &score,
                const std::optional<double> &cut)
{
    if (margin <= CONFUSION_MARGIN)
        return false;
    return !cut || (score && *score > *cut + VERIFY_CONFUSION_MARGIN);
}

bool ends_with(const std::string &s, const std::string &tail)
{
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

bool starts_with(const std::string &s, const std::string &head)
{
    return s.compare(0, head.size(), head) == 0;
}

// "kw_3.json" -> 3, anything else -> none.
std::optional<int> kw_index(const std::string &name)
{
    if (!starts_with(name, "kw_") || !ends_with(name, ".json"))
        return std::nullopt;
    std::string num = name.substr(3, name.size() - 8);
    if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos)
        return std::nullopt;
    return std::stoi(num);
}

// Keyword files and clips, plus the clip_N.wav names of the first version.
bool is_enroll_file(const std::string &name)
{
    return kw_index(name) ||
           (ends_with(name, ".wav") && (starts_with(name, "kw_") || starts_with(name, "clip_")));
}

// Files of one keyword: kw_n.json and kw_n_clip_k.wav.
std::vector<std::string> kw_files(const std::string &kw_id, const std::vector<std::string> &names)
{
    std::vector<std::string> out;
    for (const std::string &n : names)
        if (n == kw_id + ".json" || (starts_with(n, kw_id + "_clip_") && ends_with(n, ".wav")))
            out.push_back(n);
    return out;
}

// Two short rising tones, zero-padded to whole chunks.
std::vector<int16_t> make_chime()
{
    std::vector<int16_t> buf;
    for (const auto &tone : CHIME_TONES) {
        int n = kws::SAMPLE_RATE * tone[1] / 1000;
        double k = 2.0 * M_PI * tone[0] / kws::SAMPLE_RATE;
        for (int i = 0; i < n; i++) {
            double env = std::min({1.0, i / 160.0, (n - i) / 480.0});
            buf.push_back((int16_t)(CHIME_AMPLITUDE * env * std::sin(k * i)));
        }
    }
    buf.resize((buf.size() + kws::CHUNK - 1) / kws::CHUNK * kws::CHUNK, 0);
    return buf;
}

kws::Json read_json(const std::string &path)
{
    std::ifstream f(path);
    if (!f)
        throw std::runtime_error("cannot open " + path);
    return kws::Json::parse(f);
}

} // namespace

// =============================================================================
// Construction and language
// =============================================================================

App::App(const AppOptions &opt, Microphone &mic, Speaker &speaker, lv_obj_t *root_obj, int w,
         int h)
    : opt_(opt), mic_(mic), speaker_(speaker), root_(root_obj), w_(w), h_(h)
{
    landscape_ = w_ >= h_;
    double bw = landscape_ ? 800 : 480, bh = landscape_ ? 480 : 800;
    scale_ = std::min(w_ / bw, h_ / bh);
    langs_ = kws::available();
    if (langs_.empty())
        throw std::runtime_error("no language in libopen_kws");

    if (opt_.wake_sound == "chime") {
        chime_ = make_chime();
    } else if (opt_.wake_sound != "none" && !read_wav(opt_.wake_sound, chime_)) {
        fprintf(stderr, "wake sound disabled: cannot read %s\n", opt_.wake_sound.c_str());
    }

    // Last used language if the library still has it, else the one asked
    // for, else whatever is available.
    std::optional<kws::Lang> want;
    if (!opt_.lang.empty()) {
        want = kws::lang_from_code(opt_.lang);
    } else {
        try {
            want = kws::lang_from_code(read_json(opt_.root + SETTINGS_JSON).value("lang", ""));
        } catch (const std::exception &) {
        }
    }
    kws::Lang start = langs_[0];
    if (want && kws::is_available(*want))
        start = *want;
    printf("languages available:");
    for (kws::Lang l : langs_)
        printf(" %s", kws::profile(l).code);
    printf(" -> starting in %s\n", kws::profile(start).code);
    lang_ = start;
    open_language(start, true);
}

App::~App()
{
    eng_.reset();
    for (auto &f : fonts_)
        if (f.second)
            lv_freetype_font_delete(f.second);
}

// Loads one language's engine and rebuilds the UI around it. The old engine
// is closed first so only a single kmodel is ever resident.
void App::open_language(kws::Lang lang, bool first)
{
    eng_.reset();
    lang_ = lang;
    eng_ = std::make_unique<kws::Engine>(lang, opt_.root);
    sens_idx_ = eng_->prof().default_tier;
    recs_.clear();
    state_ = IDLE;
    clips_.clear();
    rec_chunks_.clear();
    fin_.reset();
    del_armed_.reset();
    clear_armed_ = 0;
    text_.clear();
    build_ui();
    apply_sensitivity();
    load_keywords();
    if (!first)
        set_status(t().lang_switched);
    rebuild_list();
    refresh();
}

void App::switch_language(kws::Lang lang)
{
    if (lang == lang_ || !kws::is_available(lang))
        return;
    abort_enroll();
    hide_wake();
    lang_ = lang;
    save_settings();
    open_language(lang, false);
}

// =============================================================================
// Layout helpers
// =============================================================================

int App::px(double v) const
{
    return std::max(1, (int)(v * scale_ + 0.5));
}

// A FreeType font at this size, or nullptr to keep the LVGL built-in one.
// Chinese needs the CJK face; English falls back readably without it.
const lv_font_t *App::font(int size)
{
    size = std::max(11, px(size));
    auto it = fonts_.find(size);
    if (it != fonts_.end())
        return it->second;
    lv_font_t *f = lv_freetype_font_create(opt_.font.c_str(), LV_FREETYPE_FONT_RENDER_MODE_BITMAP,
                                           size, LV_FREETYPE_FONT_STYLE_NORMAL);
    if (!f)
        fprintf(stderr, "font load failed: %s\n", opt_.font.c_str());
    fonts_[size] = f;
    return f;
}

lv_obj_t *App::box(lv_obj_t *parent, int flow, int64_t bg, int radius, int pad, int gap)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_radius(o, px(radius), 0);
    lv_obj_set_style_pad_all(o, pad ? px(pad) : 0, 0);
    lv_obj_set_style_pad_gap(o, gap ? px(gap) : 0, 0);
    if (bg < 0) {
        lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    } else {
        lv_obj_set_style_bg_color(o, lv_color_hex((uint32_t)bg), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }
    if (flow >= 0)
        lv_obj_set_flex_flow(o, (lv_flex_flow_t)flow);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

lv_obj_t *App::label(lv_obj_t *parent, const std::string &text, int size, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text.c_str());
    if (const lv_font_t *f = font(size))
        lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    return l;
}

// The action travels in the widget's user data; clicks only queue it, and the
// main loop runs it, so no engine call ever happens inside an LVGL callback.
void App::on_click(lv_obj_t *obj, Action action)
{
    lv_obj_set_user_data(obj, (void *)(intptr_t)(action.kind << 16 | action.arg));
    lv_obj_add_event_cb(
        obj,
        [](lv_event_t *e) {
            App *app = (App *)lv_event_get_user_data(e);
            intptr_t code = (intptr_t)lv_obj_get_user_data((lv_obj_t *)lv_event_get_current_target(e));
            app->pending_ = {(ActionKind)(code >> 16), (int)(code & 0xffff)};
        },
        LV_EVENT_CLICKED, this);
}

std::pair<lv_obj_t *, lv_obj_t *> App::button(lv_obj_t *parent, const std::string &text,
                                              ActionKind action, uint32_t color)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_height(b, std::max(MIN_TOUCH_PX, px(48)));
    lv_obj_set_flex_grow(b, 1);
    lv_obj_set_style_min_width(b, px(90), 0);
    lv_obj_set_style_radius(b, px(10), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x3A4250), LV_STATE_DISABLED);
    on_click(b, {action, 0});
    lv_obj_t *l = label(b, text, 17, 0xFFFFFF);
    lv_obj_center(l);
    return {b, l};
}

// Only touches LVGL (and triggers a redraw) when the text changes.
void App::set_text(lv_obj_t *l, const std::string &text)
{
    auto it = text_.find(l);
    if (it != text_.end() && it->second == text)
        return;
    text_[l] = text;
    lv_label_set_text(l, text.c_str());
}

// =============================================================================
// UI
// =============================================================================

// (Re)builds the whole screen. Called again on a language switch, which is the
// simplest way to retranslate every static label.
void App::build_ui()
{
    lv_obj_t *scr = root_;
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_style_radius(scr, 0, 0);
    lv_obj_set_style_pad_all(scr, px(10), 0);
    lv_obj_set_style_pad_gap(scr, px(8), 0);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    // header: title + language + sensitivity, status line below
    lv_obj_t *head = box(scr, LV_FLEX_FLOW_ROW_WRAP, -1, 0, 0, 10);
    lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_t *title = label(head, t().title, 22);
    lv_obj_set_flex_grow(title, 1);
    build_language(head);
    build_sensitivity(head);

    status_ = label(scr, "", 16, 0x9FD3FF);
    lv_obj_set_width(status_, lv_pct(100));
    lv_label_set_long_mode(status_, LV_LABEL_LONG_MODE_DOTS);

    // body: score card + keyword card, side by side or stacked
    lv_obj_t *body = box(scr, landscape_ ? LV_FLEX_FLOW_ROW : LV_FLEX_FLOW_COLUMN, -1, 0, 0, 8);
    lv_obj_set_width(body, lv_pct(100));
    lv_obj_set_flex_grow(body, 1);

    lv_obj_t *left = box(body, LV_FLEX_FLOW_COLUMN, C_CARD, 12, 10, 6);
    lv_obj_t *right = box(body, LV_FLEX_FLOW_COLUMN, C_CARD, 12, 10, 6);
    if (landscape_) {
        lv_obj_set_height(left, lv_pct(100));
        lv_obj_set_height(right, lv_pct(100));
        lv_obj_set_flex_grow(left, 3);
        lv_obj_set_flex_grow(right, 2);
    } else {
        lv_obj_set_width(left, lv_pct(100));
        lv_obj_set_width(right, lv_pct(100));
        lv_obj_set_flex_grow(left, 1);
        lv_obj_set_flex_grow(right, 1);
    }

    label(left, t().chart, 14, C_MUTED);
    chart_ = lv_chart_create(left);
    lv_obj_set_width(chart_, lv_pct(100));
    lv_obj_set_flex_grow(chart_, 1);
    lv_chart_set_type(chart_, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(chart_, CHART_POINTS);
    lv_chart_set_update_mode(chart_, LV_CHART_UPDATE_MODE_SHIFT);
    lv_chart_set_axis_range(chart_, LV_CHART_AXIS_PRIMARY_Y, (int32_t)(CHART_MIN * 100),
                            (int32_t)(CHART_MAX * 100));
    lv_chart_set_div_line_count(chart_, 5, 0);
    lv_obj_set_style_bg_color(chart_, lv_color_hex(C_BG), 0);
    lv_obj_set_style_border_width(chart_, 0, 0);
    lv_obj_set_style_radius(chart_, px(8), 0);
    lv_obj_set_style_line_color(chart_, lv_color_hex(C_LINE), LV_PART_MAIN);
    lv_obj_set_style_line_width(chart_, px(2), LV_PART_ITEMS);
    lv_obj_set_style_size(chart_, 0, 0, LV_PART_INDICATOR);
    ser_score_ = lv_chart_add_series(chart_, lv_color_hex(0x39C5E8), LV_CHART_AXIS_PRIMARY_Y);
    ser_th_ = lv_chart_add_series(chart_, lv_color_hex(C_DANGER), LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_set_all_values(chart_, ser_score_, (int32_t)(CHART_MIN * 100));

    lv_obj_t *meter = box(left, LV_FLEX_FLOW_ROW, -1, 0, 0, 8);
    lv_obj_set_size(meter, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(meter, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    label(meter, t().level, 14, C_MUTED);
    level_ = lv_bar_create(meter);
    lv_obj_set_height(level_, px(10));
    lv_obj_set_flex_grow(level_, 1);
    lv_bar_set_range(level_, 0, 100);
    lv_obj_set_style_bg_color(level_, lv_color_hex(C_ROW), LV_PART_MAIN);
    lv_obj_set_style_bg_color(level_, lv_color_hex(C_OK), LV_PART_INDICATOR);
    vad_ = box(meter, -1, C_ROW, 6);
    lv_obj_set_size(vad_, px(12), px(12));
    timing_ = label(left, "", 13, C_MUTED);
    level_clip_.reset();
    vad_on_.reset();

    wake_ = label(left, "", 40, C_WARN);
    lv_obj_add_flag(wake_, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_style_bg_color(wake_, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(wake_, 200, 0);
    lv_obj_set_style_radius(wake_, px(12), 0);
    lv_obj_set_style_pad_all(wake_, px(14), 0);
    lv_obj_align(wake_, LV_ALIGN_CENTER, 0, -px(10));
    lv_obj_add_flag(wake_, LV_OBJ_FLAG_HIDDEN);

    list_title_ = label(right, "", 15, C_MUTED);
    kw_list_ = box(right, LV_FLEX_FLOW_COLUMN, -1, 0, 0, 6);
    lv_obj_set_width(kw_list_, lv_pct(100));
    lv_obj_set_flex_grow(kw_list_, 1);
    lv_obj_add_flag(kw_list_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(kw_list_, LV_DIR_VER);

    // footer buttons
    lv_obj_t *foot = box(scr, LV_FLEX_FLOW_ROW_WRAP, -1, 0, 0, 8);
    lv_obj_set_size(foot, lv_pct(100), LV_SIZE_CONTENT);
    std::tie(btn_enroll_, btn_enroll_lbl_) = button(foot, t().new_word, A_ENROLL, C_ACCENT);
    std::tie(btn_rec_, btn_rec_lbl_) = button(foot, t().rec, A_RECORD, C_OK);
    std::tie(btn_det_, btn_det_lbl_) = button(foot, t().detect, A_DETECT, 0x8957E5);
    std::tie(btn_clear_, btn_clear_lbl_) = button(foot, t().clear, A_CLEAR, C_DANGER);
}

// 中文 | English segmented control; only the languages libopen_kws has.
void App::build_language(lv_obj_t *parent)
{
    lv_obj_t *bar = box(parent, LV_FLEX_FLOW_ROW, C_CARD, 10, 0, 4);
    lv_obj_set_size(bar, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lang_btns_.clear();
    for (size_t i = 0; i < langs_.size(); i++) {
        kws::Lang lang = langs_[i];
        lv_obj_t *b = lv_button_create(bar);
        lv_obj_set_size(b, std::max(74, px(80)), std::max(MIN_TOUCH_PX, px(40)));
        lv_obj_set_style_radius(b, px(8), 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        on_click(b, {A_LANG, (int)i});
        lv_obj_t *l = label(b, kws::profile(lang).label, 15);
        lv_obj_center(l);
        bool on = lang == lang_;
        lv_obj_set_style_bg_color(b, lv_color_hex(on ? C_OK : C_CARD), 0);
        lv_obj_set_style_text_color(l, lv_color_hex(on ? 0xFFFFFF : C_MUTED), 0);
        lang_btns_.push_back({lang, {b, l}});
    }
}

// Sensitivity segmented control; its labels come from the profile.
void App::build_sensitivity(lv_obj_t *parent)
{
    lv_obj_t *bar = box(parent, LV_FLEX_FLOW_ROW, C_CARD, 10, 0, 4);
    lv_obj_set_size(bar, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    sens_btns_.clear();
    const auto &tiers = eng_->prof().tiers;
    bool wide = lang_ == kws::Lang::EN;
    for (size_t i = 0; i < tiers.size(); i++) {
        lv_obj_t *b = lv_button_create(bar);
        lv_obj_set_size(b, std::max(wide ? 84 : 52, px(wide ? 92 : 56)),
                        std::max(MIN_TOUCH_PX, px(40)));
        lv_obj_set_style_radius(b, px(8), 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        on_click(b, {A_SENS, (int)i});
        lv_obj_t *l = label(b, tiers[i].label, wide ? 14 : 16);
        lv_obj_center(l);
        sens_btns_.push_back({b, l});
    }
    style_sensitivity();
}

void App::style_sensitivity()
{
    for (size_t i = 0; i < sens_btns_.size(); i++) {
        bool on = (int)i == sens_idx_;
        lv_obj_set_style_bg_color(sens_btns_[i].first, lv_color_hex(on ? C_ACCENT : C_CARD), 0);
        lv_obj_set_style_text_color(sens_btns_[i].second, lv_color_hex(on ? 0xFFFFFF : C_MUTED),
                                    0);
    }
}

// Keyword rows: colour dot, id + threshold, units, delete button.
//
// lv_obj_clean() drops the scroll offset back to zero, and arming a delete
// confirmation rebuilds the list. With the list full the lower rows only
// exist below the fold, so the first tap on a row's "delete" would scroll
// that row's own "confirm" button off the screen. Remember where the user
// was and put them back.
void App::rebuild_list()
{
    int32_t scroll_y = lv_obj_get_scroll_y(kw_list_);
    lv_obj_clean(kw_list_);
    std::string armed = del_armed_ ? del_armed_->first : "";
    lv_obj_t *armed_row = nullptr;
    bool busy = state_ == RECORDING || state_ == COMPUTING;
    for (size_t i = 0; i < recs_.size(); i++) {
        const kws::Json &rec = recs_[i];
        std::string kw_id = rec.value("kw_id", "");
        lv_obj_t *row = box(kw_list_, LV_FLEX_FLOW_ROW, C_ROW, 8, 8, 8);
        lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_t *dot = box(row, -1, kw_color(i), 6);
        lv_obj_set_size(dot, px(12), px(12));
        lv_obj_t *col = box(row, LV_FLEX_FLOW_COLUMN, -1, 0, 0, 2);
        lv_obj_set_height(col, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(col, 1);
        const char *verify = kws::verify_threshold(rec) ? t().verify : "";
        label(col, fmt(t().th, kw_id.c_str(), rec.value("threshold", 0.0), verify), 15);
        lv_obj_t *ph = label(col, eng_->unit_text(rec), 13, C_MUTED);
        lv_obj_set_width(ph, lv_pct(100));
        lv_label_set_long_mode(ph, LV_LABEL_LONG_MODE_DOTS);
        bool confirm = kw_id == armed;
        if (confirm)
            armed_row = row;
        lv_obj_t *b = lv_button_create(row);
        lv_obj_set_size(b, LV_SIZE_CONTENT, std::max(MIN_TOUCH_PX - 6, px(34)));
        lv_obj_set_ext_click_area(b, px(8));
        lv_obj_set_style_radius(b, px(8), 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(confirm ? C_DANGER : 0x3A4250), 0);
        on_click(b, {A_DELETE, (int)i});
        lv_obj_t *bl = label(b, confirm ? t().del_q : t().del, 14, 0xFFFFFF);
        lv_obj_center(bl);
        if (busy)
            lv_obj_add_state(b, LV_STATE_DISABLED);
    }
    if (recs_.empty()) {
        lv_obj_t *hint = label(kw_list_, t().no_kw, 15, C_MUTED);
        lv_obj_set_width(hint, lv_pct(100));
    }
    set_text(list_title_, fmt(t().kw_count, (int)recs_.size(), kws::MAX_KEYWORDS));
    // The rows were just created, so their geometry is still stale; both calls
    // below need it. lv_obj_scroll_to_y() is bounded, so a stale offset after
    // a deletion shortened the list simply lands at the new bottom.
    lv_obj_update_layout(kw_list_);
    lv_obj_scroll_to_y(kw_list_, scroll_y, LV_ANIM_OFF);
    if (armed_row)
        lv_obj_scroll_to_view(armed_row, LV_ANIM_OFF); // also covers a half-row
}

void App::apply_sensitivity()
{
    eng_->set_tier(sens_idx_);
    double bias = eng_->tier_bias(sens_idx_);
    int32_t th = (int32_t)(std::max(CHART_MIN, std::min(CHART_MAX, bias)) * 100);
    lv_chart_set_all_values(chart_, ser_th_, th);
}

void App::set_status(const std::string &text)
{
    set_text(status_, text);
    printf("[open_kws:%s] %s\n", kws::profile(lang_).code, text.c_str());
    fflush(stdout);
}

void App::enable(lv_obj_t *btn, bool on)
{
    if (on)
        lv_obj_remove_state(btn, LV_STATE_DISABLED);
    else
        lv_obj_add_state(btn, LV_STATE_DISABLED);
}

void App::refresh()
{
    State s = state_;
    bool enrolling = s == READY || s == RECORDING || s == COMPUTING;
    set_text(btn_enroll_lbl_, enrolling ? t().cancel : t().new_word);
    enable(btn_enroll_, enrolling || (s == IDLE && (int)recs_.size() < kws::MAX_KEYWORDS));
    enable(btn_rec_, s == READY);
    if (s == RECORDING)
        set_text(btn_rec_lbl_, t().recording);
    else if (s == READY)
        set_text(btn_rec_lbl_, fmt(t().rec_n, (int)clips_.size() + 1));
    else
        set_text(btn_rec_lbl_, t().rec);
    enable(btn_det_, (s == IDLE || s == DETECTING) && !recs_.empty());
    set_text(btn_det_lbl_, s == DETECTING ? t().stop : t().detect);
    enable(btn_clear_, s != RECORDING && s != COMPUTING);
    set_text(btn_clear_lbl_, clear_armed_ ? t().clear_q : t().clear);
    // the language buttons must not change the engine mid-enrollment
    for (auto &lb : lang_btns_)
        enable(lb.second.first, !enrolling || lb.first == lang_);
}

// =============================================================================
// Keyword files
// =============================================================================

std::vector<std::string> App::list_enroll_dir() const
{
    std::vector<std::string> names;
    DIR *d = opendir(eng_->enroll_dir().c_str());
    if (!d)
        return names;
    while (struct dirent *e = readdir(d))
        if (e->d_name[0] != '.')
            names.push_back(e->d_name);
    closedir(d);
    return names;
}

std::string App::next_kw_id() const
{
    int next = 0;
    for (const kws::Json &r : recs_)
        if (auto i = kw_index(r.value("kw_id", "") + ".json"))
            next = std::max(next, *i + 1);
    return "kw_" + std::to_string(next);
}

void App::load_keywords()
{
    std::vector<std::pair<int, std::string>> files;
    for (const std::string &n : list_enroll_dir())
        if (auto i = kw_index(n))
            files.push_back({*i, n});
    std::sort(files.begin(), files.end());
    if ((int)files.size() > kws::MAX_KEYWORDS)
        files.resize(kws::MAX_KEYWORDS);
    int bad = 0;
    for (const auto &f : files) {
        try {
            kws::Json rec = read_json(eng_->enroll_dir() + f.second);
            // A record made for the other language decodes to nonsense: all of
            // the English unit ids are valid Chinese ones too, so the engine
            // would accept it silently.
            if (!eng_->accepts(rec))
                throw std::runtime_error(std::string("record is not for ") +
                                         kws::profile(lang_).code);
            rec["kw_id"] = f.second.substr(0, f.second.size() - 5); // the file name is the identity
            if (!kws::verify_threshold(rec))
                rec["verify_threshold"] = eng_->prof().verify_threshold;
            eng_->add_keyword(rec);
            recs_.push_back(rec);
        } catch (const std::exception &e) {
            bad++;
            printf("skip %s: %s\n", f.second.c_str(), e.what());
        }
    }
    if (!recs_.empty())
        set_status(fmt(t().loaded, (int)recs_.size(),
                       bad ? fmt(t().bad_files, bad).c_str() : ""));
    else
        set_status(t().start_hint);
}

void App::save_settings()
{
    std::ofstream f(opt_.root + SETTINGS_JSON);
    if (!(f << kws::Json{{"lang", kws::profile(lang_).code}}.dump()))
        fprintf(stderr, "save settings failed: %s\n", (opt_.root + SETTINGS_JSON).c_str());
}

void App::save_keyword(const kws::Json &rec)
{
    kws::ensure_dir(eng_->enroll_dir()); // enroll/<lang>/, parent included
    std::string path = eng_->enroll_dir() + rec.value("kw_id", "") + ".json";
    std::ofstream f(path);
    if (!(f << rec.dump()))
        throw std::runtime_error("cannot write " + path);
}

int App::remove_files(const std::vector<std::string> &names)
{
    int removed = 0;
    for (const std::string &n : names) {
        if (unlink((eng_->enroll_dir() + n).c_str()) == 0)
            removed++;
        else
            perror(("remove " + n).c_str());
    }
    return removed;
}

void App::delete_keyword(const std::string &kw_id)
{
    recs_.erase(std::remove_if(recs_.begin(), recs_.end(),
                               [&](const kws::Json &r) { return r.value("kw_id", "") == kw_id; }),
                recs_.end());
    if (!recs_.empty())
        eng_->set_keywords(recs_);
    else
        eng_->clear_keywords();
    int removed = remove_files(kw_files(kw_id, list_enroll_dir()));
    if (state_ == DETECTING && recs_.empty()) {
        state_ = IDLE;
        hide_wake();
    }
    set_status(fmt(t().deleted, kw_id.c_str(), removed, (int)recs_.size()));
}

// One-key clear: engine keywords, enroll files and recordings of the current
// language only; the other language's words are untouched.
void App::clear_all()
{
    abort_enroll();
    state_ = IDLE;
    eng_->clear_keywords();
    recs_.clear();
    std::vector<std::string> names;
    for (const std::string &n : list_enroll_dir())
        if (is_enroll_file(n))
            names.push_back(n);
    int removed = remove_files(names);
    hide_wake();
    lv_chart_set_all_values(chart_, ser_score_, (int32_t)(CHART_MIN * 100));
    set_status(fmt(t().cleared, removed));
}

// =============================================================================
// Actions
// =============================================================================

void App::handle_action(Action action)
{
    ActionKind kind = action.kind;
    if (kind != A_CLEAR)
        clear_armed_ = 0;
    if (kind != A_DELETE)
        del_armed_.reset();
    bool list_dirty = kind == A_DELETE || kind == A_CLEAR;
    bool busy = state_ == RECORDING || state_ == COMPUTING;

    if (kind == A_LANG) {
        if (action.arg >= 0 && action.arg < (int)langs_.size() && langs_[action.arg] != lang_ &&
            !busy) {
            switch_language(langs_[action.arg]);
            return; // open_language() already refreshed
        }
    } else if (kind == A_SENS) {
        if (action.arg != sens_idx_) {
            sens_idx_ = action.arg;
            style_sensitivity();
            apply_sensitivity();
            set_status(fmt(t().sens, eng_->prof().tiers[sens_idx_].label));
        }
    } else if (kind == A_DELETE && !busy) {
        if (action.arg >= 0 && action.arg < (int)recs_.size()) {
            std::string kw_id = recs_[action.arg].value("kw_id", "");
            if (del_armed_ && del_armed_->first == kw_id) {
                del_armed_.reset();
                delete_keyword(kw_id);
            } else {
                del_armed_ = std::make_pair(kw_id, now_ms() + CONFIRM_MS);
                set_status(fmt(t().del_hint, kw_id.c_str()));
            }
        }
    } else if (kind == A_CLEAR && !busy) {
        if (clear_armed_) {
            clear_armed_ = 0;
            clear_all();
        } else {
            clear_armed_ = now_ms() + CONFIRM_MS;
            set_status(t().clear_hint);
        }
    } else if (kind == A_ENROLL) {
        if (state_ == READY || state_ == RECORDING || state_ == COMPUTING) {
            abort_enroll();
            state_ = IDLE;
            set_status(t().cancelled);
            list_dirty = true;
        } else if (state_ == IDLE) {
            if ((int)recs_.size() >= kws::MAX_KEYWORDS) {
                set_status(fmt(t().enroll_full, kws::MAX_KEYWORDS));
            } else {
                eng_->enroll_begin();
                clips_.clear();
                state_ = READY;
                set_status(fmt(t().enroll_start, next_kw_id().c_str()));
            }
        }
    } else if (kind == A_RECORD && state_ == READY) {
        rec_chunks_.clear();
        rec_n_ = 0;
        rec_speech_ = false;
        rec_silence_ = 0;
        rec_onset_ = 0;
        rec_voiced_ = 0;
        state_ = RECORDING;
        set_status(t().say_now);
        list_dirty = true;
    } else if (kind == A_DETECT && !recs_.empty()) {
        if (state_ == DETECTING) {
            state_ = IDLE;
            hide_wake();
            set_status(t().det_stopped);
        } else if (state_ == IDLE) {
            eng_->reset();
            n_push_ = 0;
            state_ = DETECTING;
            set_status(fmt(t().detecting, (int)recs_.size()));
        }
    }
    if (list_dirty)
        rebuild_list();
    refresh();
}

void App::abort_enroll()
{
    if (state_ == READY || state_ == RECORDING || state_ == COMPUTING) {
        try {
            eng_->enroll_end();
        } catch (const std::exception &e) {
            fprintf(stderr, "enroll_end failed: %s\n", e.what());
        }
    }
    clips_.clear();
    rec_chunks_.clear();
    fin_.reset();
}

void App::fail_enroll(const std::string &text)
{
    set_status(text);
    abort_enroll();
    state_ = IDLE;
    rebuild_list();
}

// =============================================================================
// Recording
// =============================================================================

// Noise floor = lowest chunk level of the last ~3 s (speech has gaps, so a
// short burst of talking does not raise it).
void App::track_noise(double rms)
{
    noise_hist_.push_back(std::max(rms, 1e-4));
    if (noise_hist_.size() > NOISE_WINDOW)
        noise_hist_.erase(noise_hist_.begin());
    noise_ = *std::min_element(noise_hist_.begin(), noise_hist_.end());
}

bool App::is_speech(double rms) const
{
    double noise = noise_ ? *noise_ : SILENCE_MIN;
    return rms > std::max(noise * SPEECH_RATIO, SPEECH_MIN) || rms > SPEECH_ABS;
}

// Endpointing: wait for speech, stop after trailing silence. The noise floor
// stays frozen at its pre-recording value.
void App::on_record_chunk(const std::vector<int16_t> &pcm, double rms)
{
    double noise = noise_ ? *noise_ : SILENCE_MIN;
    bool quiet = rms < std::max(noise * SILENCE_RATIO, SILENCE_MIN);
    rec_n_++;
    rec_chunks_.push_back(pcm);
    if (!rec_speech_) {
        if (is_speech(rms)) {
            // One loud chunk is a door, a chair or a keystroke. Require the
            // level to hold, or the take starts on a transient and the
            // trailing-silence counter ends it before the user has said
            // anything -- which is what "recording too short" really was.
            rec_onset_++;
            if (rec_onset_ < REC_ONSET_CHUNKS)
                return;
            rec_speech_ = true;
            rec_voiced_ = rec_onset_ - 1; // this chunk counts below
            set_status(t().recording_now);
        } else {
            rec_onset_ = 0;
            // while, not if: an onset that failed to hold left its chunks
            // behind, so a single pop per quiet chunk lets the preroll creep
            // up until it alone reaches REC_MAX_CHUNKS and ends the take the
            // moment the user finally speaks.
            while ((int)rec_chunks_.size() > REC_PREROLL)
                rec_chunks_.erase(rec_chunks_.begin());
            if (rec_n_ >= REC_WAIT_CHUNKS) {
                state_ = READY;
                rec_chunks_.clear();
                set_status(fmt(t().no_speech_take, (int)clips_.size() + 1));
                rebuild_list();
                refresh();
            }
            return;
        }
    }
    if (quiet) {
        rec_silence_++;
    } else {
        rec_silence_ = 0;
        rec_voiced_++;
    }
    // Trailing silence may only end the take once enough speech is actually in
    // it. A transient long enough to pass the onset guard -- a truck going by,
    // a cough -- would otherwise yield a take of two chunks, far below the
    // 0.5-0.6 s the enroller needs; instead the recorder keeps listening.
    bool done = rec_silence_ >= REC_END_SILENCE && rec_voiced_ >= REC_MIN_VOICED;
    if (done || (int)rec_chunks_.size() >= REC_MAX_CHUNKS) {
        finish_recording();
        rebuild_list();
        refresh();
    }
}

void App::finish_recording()
{
    std::vector<int16_t> pcm;
    for (const auto &c : rec_chunks_)
        pcm.insert(pcm.end(), c.begin(), c.end());
    rec_chunks_.clear();
    state_ = READY;
    int n = (int)clips_.size() + 1;
    auto span = kws::trim(pcm.data(), pcm.size(), lang_);
    // the endpointer already heard speech: keep its segment if trimming fails
    std::vector<int16_t> seg =
        span ? std::vector<int16_t>(pcm.begin() + span->first, pcm.begin() + span->second) : pcm;
    // SNR reference: the ambient level measured while idle (DC removed)
    kws::TakeResult r = eng_->enroll_add(seg.data(), seg.size(), noise_);
    printf("take %d: %s dur %.2fs peak %.3f clip %.2f%% snr %.1fdB ambient %.4f voiced %d/%d\n",
           n, r.reason.c_str(), r.m.dur, r.m.peak, r.m.clip_ratio * 100, r.m.snr_db,
           noise_ ? *noise_ : 0.0, rec_voiced_, rec_n_);
    if (!r.ok) {
        // The K230 codec has no gain control under Linux, so unlike the RTOS
        // example a clipped take cannot lower the microphone gain by itself;
        // it is reported like any other rejected take.
        if (r.reason == "too noisy")
            set_status(fmt(t().take_noisy, n, r.m.snr_db, kws::MIN_SNR_DB));
        else
            set_status(fmt(t().take_bad, n, ui_reason(lang_, r.reason).c_str(), r.m.dur,
                           r.m.peak, r.m.clip_ratio * 100, r.m.snr_db));
        return;
    }
    clips_.push_back(seg);
    if ((int)clips_.size() < N_CLIPS) {
        // Accepted above MIN_SNR_DB but below the comfortable level: say so
        // rather than reject, so the user can still enrol in a noisy room and
        // knows why the word may wake less reliably.
        const char *f = r.m.snr_db >= kws::WARN_SNR_DB ? t().take_ok : t().take_ok_noisy;
        set_status(fmt(f, (int)clips_.size(), r.m.dur, r.m.snr_db, (int)clips_.size() + 1));
    } else {
        state_ = COMPUTING;
        set_status(t().computing);
    }
}

// =============================================================================
// Enrollment
// =============================================================================

void App::compute_step()
{
    if (fin_) {
        if (finalize_step()) {
            fin_.reset();
            rebuild_list();
            refresh();
        }
        return;
    }
    kws::EnrollProgress p = eng_->enroll_step();
    set_status(fmt(t().computing_n, p.progress, p.total));
    if (p.done)
        fin_.emplace();
}

// Result + similarity checks, one unit of work per main-loop tick. Returns
// true when the enrollment is over, either way.
bool App::finalize_step()
{
    Finalizer &f = *fin_;
    switch (f.stage) {
    case Finalizer::RESULT:
        f.kw_id = next_kw_id();
        try {
            f.rec = eng_->enroll_result(f.kw_id);
        } catch (const kws::ValueError &e) {
            fail_enroll(fmt(t().fail, ui_error(lang_, e.what()).c_str()));
            return true;
        }
        set_status(t().sim_check);
        f.stage = Finalizer::CONFUSION;
        return false;

    case Finalizer::CONFUSION: {
        // a registered word must not wake on the new word (both stages) ...
        std::optional<std::pair<std::string, double>> worst;
        for (const kws::Confusion &c : eng_->enroll_confusion()) {
            printf("confusion %s on new clips: margin %.2f score %s cut %s\n", c.kw_id.c_str(),
                   c.margin, c.score ? fmt("%.2f", *c.score).c_str() : "None",
                   c.cut ? fmt("%.2f", *c.cut).c_str() : "None");
            if (would_wake(c.margin, c.score, c.cut) && (!worst || c.margin > worst->second))
                worst = std::make_pair(c.kw_id, c.margin);
        }
        if (worst) {
            fail_enroll(fmt(t().too_similar, worst->first.c_str(), worst->second));
            return true;
        }
        // ... nor the new word on a registered one: replay its saved clips
        // (catches e.g. a new word that is the tail of a registered one)
        std::vector<std::string> names = list_enroll_dir();
        std::sort(names.begin(), names.end());
        for (const kws::Json &old : recs_) {
            std::string id = old.value("kw_id", "");
            for (const std::string &n : kw_files(id, names))
                if (ends_with(n, ".wav"))
                    f.jobs.push_back({id, n});
        }
        f.stage = Finalizer::PROBE;
    }
        [[fallthrough]];

    case Finalizer::PROBE:
        while (f.job < f.jobs.size()) {
            if (!f.announced) {
                set_status(fmt(t().sim_check_n, (int)f.job + 1, (int)f.jobs.size()));
                f.announced = true;
                return false;
            }
            const auto &job = f.jobs[f.job++];
            f.announced = false;
            std::vector<int16_t> pcm;
            if (!read_wav(eng_->enroll_dir() + job.second, pcm))
                continue;
            kws::Confusion c = eng_->probe(f.rec, pcm.data(), pcm.size());
            printf("probe new word on %s: margin %.2f score %s cut %s\n", job.second.c_str(),
                   c.margin, c.score ? fmt("%.2f", *c.score).c_str() : "None",
                   c.cut ? fmt("%.2f", *c.cut).c_str() : "None");
            if (would_wake(c.margin, c.score, c.cut)) {
                fail_enroll(fmt(t().reverse_similar, job.first.c_str(), c.margin));
                return true;
            }
        }
        break;
    }

    eng_->enroll_end();
    time_t now = time(nullptr);
    struct tm tm;
    localtime_r(&now, &tm);
    f.rec["created"] = fmt("%04d-%02d-%02dT%02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1,
                           tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    save_keyword(f.rec);
    if (SAVE_CLIPS)
        for (size_t i = 0; i < clips_.size(); i++) {
            std::string path = eng_->enroll_dir() + fmt("%s_clip_%d.wav", f.kw_id.c_str(), (int)i + 1);
            if (!save_wav(path, clips_[i], kws::SAMPLE_RATE))
                fprintf(stderr, "save clip failed: %s\n", path.c_str());
        }
    eng_->add_keyword(f.rec);
    recs_.push_back(f.rec);
    clips_.clear();
    state_ = IDLE;
    set_status(fmt(t().enrolled, f.kw_id.c_str(), eng_->unit_text(f.rec).c_str(),
                   f.rec.value("threshold", 0.0), (int)recs_.size()));
    printf("%s\n", f.rec.dump().c_str());
    return true;
}

// =============================================================================
// Detection
// =============================================================================

void App::hide_wake()
{
    lv_obj_add_flag(wake_, LV_OBJ_FLAG_HIDDEN);
    wake_until_ = 0;
}

void App::show_level(double rms, double peak)
{
    bool clip = peak >= LEVEL_CLIP_PEAK;
    if (level_clip_ != clip) {
        level_clip_ = clip;
        lv_obj_set_style_bg_color(level_, lv_color_hex(clip ? C_DANGER : C_OK), LV_PART_INDICATOR);
    }
    double db = rms > 1e-9 ? 20.0 * std::log10(rms) : -100.0;
    lv_bar_set_value(level_,
                     (int32_t)std::max(0.0, std::min(100.0, (db + LEVEL_DB_RANGE) * 100.0 /
                                                                LEVEL_DB_RANGE)),
                     LV_ANIM_OFF);
}

void App::on_wake(const std::vector<kws::Event> &events)
{
    // several words may fire in the same chunk: report the clearest one
    const kws::Event *best = nullptr;
    for (const kws::Event &e : events) {
        printf(">>> WAKE %s score=%.3f th=%.3f weakest=%s @%.2fs\n", e.kw_id.c_str(), e.score,
               e.threshold, e.has_weak ? fmt("%.2f", e.weak).c_str() : "n/a", e.end_ms / 1000);
        if (!best || e.score - e.threshold > best->score - best->threshold)
            best = &e;
    }
    size_t idx = 0;
    for (size_t i = 0; i < recs_.size(); i++)
        if (recs_[i].value("kw_id", "") == best->kw_id)
            idx = i;
    lv_label_set_text(wake_, fmt(t().wake, best->kw_id.c_str()).c_str());
    lv_obj_set_style_text_color(wake_, lv_color_hex(kw_color(idx)), 0);
    lv_obj_remove_flag(wake_, LV_OBJ_FLAG_HIDDEN);
    wake_until_ = now_ms() + WAKE_SHOW_MS;
    set_status(fmt(t().woke, best->kw_id.c_str(), eng_->unit_text(recs_[idx]).c_str(),
                   best->score, best->threshold,
                   best->has_weak ? fmt(t().woke_weak, best->weak).c_str() : ""));
    speaker_.play(chime_);
}

void App::on_detect_chunk(const std::vector<int16_t> &pcm)
{
    std::vector<kws::Event> events = eng_->push(pcm.data(), pcm.size());
    kws::Stats st = eng_->stats();
    n_push_++;
    double margin = CHART_MIN;
    for (const auto &k : st.keywords)
        margin = std::max(margin, (double)(k.chunk_max - k.threshold));
    lv_chart_set_next_value(chart_, ser_score_, (int32_t)(std::min(CHART_MAX, margin) * 100));
    show_level(st.level);
    set_vad(st.speech);
    if (n_push_ % 6 == 0) {
        double n = n_push_;
        int vetoed = 0;
        for (const auto &k : st.keywords)
            vetoed += k.n_rejected;
        set_text(timing_, fmt(t().timing, (st.fe_ms + st.kpu_ms + st.dec_ms) / n, st.fe_ms / n,
                              st.kpu_ms / n, st.dec_ms / n, vetoed));
    }
    if (!events.empty())
        on_wake(events);
}

void App::set_vad(bool on)
{
    if (vad_on_ != on) {
        vad_on_ = on;
        lv_obj_set_style_bg_color(vad_, lv_color_hex(on ? C_OK : C_ROW), 0);
    }
}

// =============================================================================
// Main loop
// =============================================================================

void App::tick()
{
    try {
        tick_inner();
    } catch (const std::exception &e) {
        // model / file errors: recover instead of exiting
        fprintf(stderr, "error: %s\n", e.what());
        if (state_ == DETECTING) {
            state_ = IDLE;
            hide_wake();
            set_status(fmt(t().det_err, e.what()));
        } else if (state_ == READY || state_ == RECORDING || state_ == COMPUTING) {
            fail_enroll(fmt(t().enroll_err, e.what()));
        }
        refresh();
    }
}

void App::tick_inner()
{
    if (pending_.kind != A_NONE) {
        Action a = pending_;
        pending_ = {};
        handle_action(a);
    }
    if (state_ == COMPUTING) {
        mic_.discard(); // keep the capture buffer drained
        compute_step();
        if (state_ != COMPUTING)
            refresh();
    } else {
        // At most one chunk per pass: LVGL runs between chunks, so touch is
        // sampled every few ms instead of once per 160 ms chunk; frames wait
        // in the ALSA buffer meanwhile.
        std::vector<int16_t> pcm;
        if (mic_.read(pcm)) {
            if (state_ == DETECTING) {
                on_detect_chunk(pcm);
            } else {
                auto [rms, peak] = kws::level(pcm.data(), pcm.size());
                show_level(rms, peak);
                if (state_ == RECORDING)
                    on_record_chunk(pcm, rms);
                else
                    track_noise(rms);
            }
        }
    }
    int64_t now = now_ms();
    if (wake_until_ && now > wake_until_)
        hide_wake();
    if (clear_armed_ && now > clear_armed_) {
        clear_armed_ = 0;
        set_status(t().clear_cancel);
        refresh();
    }
    if (del_armed_ && now > del_armed_->second) {
        del_armed_.reset();
        set_status(t().del_cancel);
        rebuild_list();
    }
}
