/* Copyright (c) 2026, Canaan Bright Sight Co., Ltd
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Bilingual facade over the two cores of libopen_kws.
 *
 *   kws::Engine eng(kws::Lang::EN, "/root/app/open_kws/");
 *   for (const kws::Event &e : eng.push(pcm, n))
 *       ...
 *
 * Chinese wake words run through okws_* (59 initial/final units) and English
 * ones through okws_en_* (42 ARPAbet units). The two models are trained on
 * different unit inventories, so their kmodels, frontend constants and enroll
 * files are NOT interchangeable and no attempt is made to unify them. What
 * this class unifies is only the surface: one object, one set of method
 * names, one event shape, so the application can switch language with a
 * parameter.
 *
 * Everything language specific is data, held in the profiles: asset paths,
 * the calibrated verification thresholds and sensitivity tiers, and the way a
 * unit sequence is rendered for display. Those numbers were calibrated per
 * language and must not be shared.
 *
 * Only one engine is alive at a time. Switching language means destroying
 * the old Engine and creating a new one; the kmodel of the old language is
 * released back to the KPU pool, so peak memory stays at a single model.
 *
 * Enroll records are JSON objects in the format the CanMV RTOS example
 * writes, so a keyword file can move between the two platforms.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "open_kws_config.h"

// Engines of the two cores (okws_bridge.h / okws_en_bridge.h).
struct okws_engine;
struct okws_en_engine;

namespace kws {

using Json = nlohmann::ordered_json;

enum class Lang { ZH, EN };

constexpr int SAMPLE_RATE = OKWS_SAMPLE_RATE;
constexpr int CHUNK = OKWS_CHUNK; // 2560 samples = 160 ms
constexpr int MAX_KEYWORDS = 8;

// Recording quality limits, identical for both languages. The native default
// clip ratio (1e-3) is too strict for the K230 microphone, which clips ~0.35%
// of samples on a normal take.
constexpr double CLIP_RATIO_MAX = 0.005;

// The SNR gate is a floor, not a quality bar. At 10 dB -- the native default
// -- a normal room with a fan or a street outside rejects most takes, and the
// user cannot enrol anything at all. Below 3 dB the loud frames carry barely
// twice the energy of the noise, so the decode is junk and accepting it would
// only produce a wake word that never fires; that case stays rejected.
// Between the two the take is accepted and the app warns.
constexpr double MIN_SNR_DB = 3.0;
constexpr double WARN_SNR_DB = 10.0;

// One sensitivity tier, fed to set_sensitivity() + set_verify(). A trigger
// needs
//   score > threshold + bias                                  (first stage)
//   max over n_hyps hypotheses of the weakest syllable
//       + alpha * (score - threshold) > verify_th + delta      (second stage)
struct Tier {
    const char *label;
    double bias;
    int n_hyps;
    double alpha, delta;
};

struct Profile {
    Lang lang;
    const char *code;  // "zh" / "en": enroll records and settings use it
    const char *label; // language button
    int n_units;
    const char *model;
    const char *assets;
    const char *units;
    const char *langpack; // nullptr: syllables follow from the unit ids
    const char *enroll_dir;
    double verify_threshold;
    std::vector<Tier> tiers;
    int default_tier;
};

const Profile &profile(Lang lang);

// Languages libopen_kws was built with, Chinese first.
std::vector<Lang> available();
bool is_available(Lang lang);
std::optional<Lang> lang_from_code(const std::string &code);

// Wake-up event, the same shape for both languages. The Chinese core reports
// no weakest syllable, so has_weak is always false there.
struct Event {
    std::string kw_id;
    float score, threshold, start_ms, end_ms;
    bool has_weak;
    float weak;
};

struct AudioMetrics {
    double dur, peak, clip_ratio, snr_db;
};

struct TakeResult {
    bool ok;
    std::string reason; // "ok", "too short", "clipped", ...
    AudioMetrics m;
};

struct KeywordStats {
    std::string kw_id;
    float last_score, chunk_max, best_score, threshold;
    bool verify;
    float last_weak;
    int n_rejected;
};

struct Stats {
    float audio_ms, fe_ms, kpu_ms, dec_ms;
    int n_infer, n_skip;
    float last_score, chunk_max, best_score, level;
    bool speech;
    std::vector<KeywordStats> keywords;
};

struct EnrollProgress {
    bool done;
    int progress, total;
};

// How a keyword scores on some audio. score: best verification score, absent
// when no hypothesis could be aligned; cut: verify threshold + delta, absent
// when the keyword has no second stage.
struct Confusion {
    std::string kw_id;
    double margin;
    std::optional<double> score, cut;
};

// Errors raised by the engine. ValueError marks bad input (a malformed record,
// an enrollment error such as "keyword too short"); the message of an
// enrollment error is the core's own string, which the UI translates.
struct ValueError : std::invalid_argument {
    using std::invalid_argument::invalid_argument;
};
struct RuntimeError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

class Engine {
public:
    // Loads the language's kmodel and frontend assets from root (a directory
    // path ending in '/'). Throws RuntimeError when they cannot be loaded.
    Engine(Lang lang, const std::string &root);
    ~Engine();
    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;

    // Releases the kmodel and its KPU tensors; the destructor does it too.
    void close();

    Lang lang() const { return lang_; }
    const Profile &prof() const { return profile(lang_); }
    const std::string &enroll_dir() const { return enroll_dir_; }
    const std::vector<std::string> &units() const { return units_; }
    const std::string &units_sha1() const { return units_sha1_; }

    // ---- streaming
    std::vector<Event> push(const int16_t *pcm, size_t n);
    std::vector<Event> flush();
    void reset();
    Stats stats();
    void set_vad(bool on);

    // ---- keywords; records are enroll JSON objects
    int add_keyword(const Json &rec);
    void set_keywords(const std::vector<Json> &recs);
    void clear_keywords();
    const std::vector<std::string> &keywords() const { return kw_ids_; }

    // Whether an enroll record belongs to this language's inventory. Without
    // this an English record loads into the Chinese engine without complaint
    // -- every English unit id is also a valid Chinese one -- and silently
    // scores nonsense.
    bool accepts(const Json &rec) const;
    // Tags a fresh record with the identity accepts() checks for.
    Json &stamp(Json &rec) const;

    // ---- tuning
    // Applies one of the profile's sensitivity tiers; returns its label.
    const char *set_tier(int idx);
    double tier_bias(int idx) const { return prof().tiers.at(idx).bias; }
    // Enrollment quality limits for the next enroll_begin().
    void set_quality(double clip_ratio, double min_snr);

    // ---- enrollment
    void enroll_begin(bool use_beam = true);
    // noise: ambient rms (DC removed, full scale 1) measured before the take,
    // used as the SNR reference; absent uses the clip's own quiet frames.
    TakeResult enroll_add(const int16_t *pcm, size_t n, std::optional<double> noise);
    int enroll_count();
    EnrollProgress enroll_step();
    // The record of the finished enrollment, stamped with the language
    // identity. Throws ValueError with the core's error string.
    Json enroll_result(const std::string &kw_id);
    // How every registered keyword scores on this session's clips.
    std::vector<Confusion> enroll_confusion();
    void enroll_end();
    // How an unregistered keyword scores on a recording.
    Confusion probe(const Json &rec, const int16_t *pcm, size_t n);

    // English only: unit count per syllable, absent without a vowel nucleus.
    std::optional<std::vector<int>> syllabify(const std::vector<int> &units);

    // ---- display
    // The main hypothesis as readable symbols. English groups them into
    // syllables with "|", using the grouping stored at enrollment.
    std::string unit_text(const Json &rec) const;

private:
    void apply_langpack(const std::string &path);

    Lang lang_;
    std::string root_;
    std::string enroll_dir_;
    std::vector<std::string> units_;
    std::string units_sha1_;
    ::okws_engine *zh_ = nullptr;
    ::okws_en_engine *en_ = nullptr;
    std::vector<std::string> kw_ids_; // event index -> kw_id
    int enroll_err_ = 0;
    bool enroll_done_ = false;
};

// (rms, peak) of an int16 chunk, both normalised to [0, 1]; rms has the DC
// offset removed, peak is raw: near 1.0 means the input saturates.
std::pair<double, double> level(const int16_t *pcm, size_t n);

// Sample span [begin, end) of the spoken part, or none. Language independent
// except for a slightly different duration clamp.
std::optional<std::pair<size_t, size_t>> trim(const int16_t *pcm, size_t n, Lang lang);

// Second-stage threshold of an enroll record, or none. Chinese records carry
// it flat, English ones inside "verify".
std::optional<double> verify_threshold(const Json &rec);
// Unit count per syllable of the main hypothesis, or none. Only English
// records store it; Chinese syllables are implied by the unit ids.
std::optional<std::vector<int>> syllables(const Json &rec);

// mkdir -p for a directory path.
void ensure_dir(const std::string &path);

} // namespace kws
