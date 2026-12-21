/* Copyright (c) 2026, Canaan Bright Sight Co., Ltd
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "kws_engine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <unordered_map>

#include <sys/stat.h>

#if OPEN_KWS_ZH
#include "okws_bridge.h"
#endif
#if OPEN_KWS_EN
#include "okws_en_bridge.h"
#endif

namespace kws {

// ---------------------------------------------------------------- profiles

namespace {

// Calibrated per language; the numbers must not be shared between the two.
const Profile kZh = {
    Lang::ZH, "zh", "中文", 59,
    "zh/model/kws.kmodel", "zh/assets", "zh/units.txt",
    nullptr, // syllables follow from the unit ids
    "enroll/zh/",
    // -3.0 is the Chinese model's weakest-syllable cut.
    -3.0,
    {{"灵敏", -0.15, 8, 0.0, 0.0},
     {"正常", 0.0, 8, 2.0, 1.25},
     {"保守", 0.15, 3, 2.0, 1.25}},
    1,
};

const Profile kEn = {
    Lang::EN, "en", "English", 42,
    "en/model/kws_en.kmodel", "en/assets", "en/units_en.txt",
    "en/assets/langpack_en.json",
    "enroll/en/",
    // MUST stay -6.0, not the Chinese -3.0: English weak forms put true
    // wake-ups as low as -4.33, so -3.0 rejects about 5% of them. The figure
    // comes from the English model's calibration, not from taste.
    -6.0,
    // Only "Normal" is the measured configuration: 64/64 on the K230
    // positives, 1/64 on "Hey Ken-" prefixes. The other two tiers are
    // reasoned from the same data, not independently evaluated.
    {{"Sensitive", -0.15, 8, 0.0, 0.0},
     {"Normal", 0.0, 1, 0.0, 0.0},
     {"Conservative", 0.15, 1, 0.0, 1.4}},
    1,
};

constexpr int kMaxEvents = 8;
constexpr int kMaxHyps = 8;
constexpr int kMaxUnits = 64;

double round_to(double x, double scale)
{
    return std::round(x * scale) / scale;
}

// ---------------------------------------------------------------- SHA-1

// The unit table fingerprint stored in every enroll file. Only a few hundred
// bytes are hashed, once per engine, so a plain implementation is enough.
std::string sha1_hex(const std::string &data)
{
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    std::string msg = data;
    uint64_t bits = (uint64_t)data.size() * 8;
    msg.push_back((char)0x80);
    while (msg.size() % 64 != 56)
        msg.push_back(0);
    for (int i = 7; i >= 0; i--)
        msg.push_back((char)(bits >> (i * 8)));
    auto rol = [](uint32_t v, int s) { return (v << s) | (v >> (32 - s)); };
    for (size_t off = 0; off < msg.size(); off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++) {
            const unsigned char *p = (const unsigned char *)&msg[off + i * 4];
            w[i] = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
        }
        for (int i = 16; i < 80; i++)
            w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) {
                f = (b & c) | (~b & d);
                k = 0x5A827999;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDC;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6;
            }
            uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rol(b, 30);
            b = a;
            a = t;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
    }
    char out[41];
    for (int i = 0; i < 5; i++)
        snprintf(out + i * 8, 9, "%08x", h[i]);
    return std::string(out, 40);
}

bool read_file(const std::string &path, std::string &out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

std::vector<std::string> read_units(const std::string &path)
{
    std::vector<std::string> units;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        std::istringstream ls(line);
        std::string sym;
        if (ls >> sym)
            units.push_back(sym);
    }
    return units;
}

// ---------------------------------------------------------------- records

// A truthy JSON value, the way the RTOS binding read record flags.
bool truthy(const Json &v)
{
    if (v.is_boolean())
        return v.get<bool>();
    if (v.is_number())
        return v.get<double>() != 0.0;
    if (v.is_string() || v.is_array() || v.is_object())
        return !v.empty();
    return false;
}

const Json &field(const Json &obj, const char *key)
{
    static const Json null_value;
    if (!obj.is_object())
        throw ValueError("enroll record entries must be dicts");
    auto it = obj.find(key);
    return it == obj.end() ? null_value : *it;
}

double number(const Json &v, const char *what)
{
    if (!v.is_number())
        throw ValueError(std::string(what) + " must be a number");
    return v.get<double>();
}

int integer(const Json &v, const char *what)
{
    if (!v.is_number())
        throw ValueError(std::string(what) + " must be an integer");
    return (int)v.get<double>();
}

// Hypotheses, threshold and verification rule of one enroll record.
struct KwArrays {
    int units[kMaxHyps * kMaxUnits];
    int lens[kMaxHyps];
    double weights[kMaxHyps];
    int n_hyps;
    double threshold;
    double verify_threshold; // NAN: no second stage
    // English only: syllable grouping per hypothesis and the tail check.
    int syls[kMaxHyps * kMaxUnits];
    int n_syls[kMaxHyps];
    bool tail;
};

void parse_keyword(const Json &rec, Lang lang, KwArrays &k)
{
    if (!rec.is_object())
        throw ValueError("keyword must be an enroll dict");
    const Json &hyps = field(rec, "hypotheses");
    const Json &th = field(rec, "threshold");
    if (hyps.is_null() || th.is_null())
        throw ValueError("enroll dict needs 'hypotheses' and 'threshold'");
    if (!hyps.is_array())
        throw ValueError("'hypotheses' must be a list");
    if (hyps.empty() || hyps.size() > kMaxHyps)
        throw ValueError("1..8 hypotheses required");
    size_t pos = 0;
    for (size_t i = 0; i < hyps.size(); i++) {
        const Json &u = field(hyps[i], "units");
        if (u.is_null())
            throw ValueError("hypothesis without 'units'");
        if (!u.is_array())
            throw ValueError("'units' must be a list");
        if (u.empty() || u.size() > kMaxUnits)
            throw ValueError("bad hypothesis length");
        for (const Json &x : u)
            k.units[pos++] = integer(x, "unit");
        k.lens[i] = (int)u.size();
        const Json &w = field(hyps[i], "weight");
        k.weights[i] = w.is_null() ? 1.0 : number(w, "weight");
        k.n_syls[i] = 0;
    }
    k.n_hyps = (int)hyps.size();
    k.threshold = number(th, "threshold");
    memset(k.syls, 0, sizeof(k.syls));
    k.tail = false;

    // Chinese records carry a flat verify_threshold. English records carry
    // verify = {units, syllables, threshold, aggregate}; the flat field is
    // also accepted there. Absent or null disables the second stage.
    const Json *vth = &field(rec, "verify_threshold");
    if (lang == Lang::EN) {
        const Json &v = field(rec, "verify");
        if (!v.is_null()) {
            const Json &t = field(v, "threshold");
            if (!t.is_null())
                vth = &t;
            const Json &s = field(v, "syllables");
            if (!s.is_null()) {
                if (!s.is_array())
                    throw ValueError("'syllables' must be a list");
                size_t ns = s.size();
                int sum = 0;
                for (size_t j = 0; j < ns && j < kMaxUnits; j++) {
                    k.syls[j] = integer(s[j], "syllable length");
                    sum += k.syls[j] > 0 ? k.syls[j] : 0;
                }
                // The record's grouping belongs to the main hypothesis; keep
                // it only when it covers exactly that hypothesis, else let the
                // core re-derive every grouping from the language pack.
                if (ns > 0 && ns <= kMaxUnits && sum == k.lens[0])
                    k.n_syls[0] = (int)ns;
            }
        }
        const Json &tail = field(rec, "tail");
        k.tail = !tail.is_null() && truthy(field(tail, "enabled"));
    }
    k.verify_threshold = vth->is_null() ? NAN : number(*vth, "verify threshold");
}

Json metrics_json(double dur, double peak, double clip_ratio, double snr_db)
{
    Json m;
    m["dur"] = round_to(dur, 1e3);
    m["peak"] = round_to(peak, 1e4);
    m["clip_ratio"] = round_to(clip_ratio, 1e5);
    m["snr_db"] = round_to(snr_db, 1e2);
    return m;
}

template <typename M> AudioMetrics to_metrics(const M &m)
{
    return {round_to(m.dur, 1e3), round_to(m.peak, 1e4), round_to(m.clip_ratio, 1e5),
            round_to(m.snr_db, 1e2)};
}

// Both cores are null only after close().
[[noreturn]] void language_missing()
{
    throw RuntimeError("open_kws engine is closed");
}

} // namespace

const Profile &profile(Lang lang)
{
    return lang == Lang::ZH ? kZh : kEn;
}

std::vector<Lang> available()
{
    std::vector<Lang> langs;
#if OPEN_KWS_ZH
    langs.push_back(Lang::ZH);
#endif
#if OPEN_KWS_EN
    langs.push_back(Lang::EN);
#endif
    return langs;
}

bool is_available(Lang lang)
{
    for (Lang l : available())
        if (l == lang)
            return true;
    return false;
}

std::optional<Lang> lang_from_code(const std::string &code)
{
    if (code == "zh")
        return Lang::ZH;
    if (code == "en")
        return Lang::EN;
    return std::nullopt;
}

// ---------------------------------------------------------------- engine

Engine::Engine(Lang lang, const std::string &root) : lang_(lang), root_(root)
{
    if (!is_available(lang))
        throw ValueError(std::string("language ") + profile(lang).code +
                         " is not in this build of libopen_kws");
    const Profile &p = prof();
    enroll_dir_ = root + p.enroll_dir;
    units_ = read_units(root + p.units);
    std::string table;
    if (read_file(root + p.units, table))
        units_sha1_ = sha1_hex(table).substr(0, 12);
    else
        fprintf(stderr, "open_kws: units_sha1 unavailable (%s)\n", (root + p.units).c_str());

    std::string model = root + p.model, assets = root + p.assets;
    const char *err = nullptr;
#if OPEN_KWS_ZH
    if (lang == Lang::ZH)
        zh_ = okws_engine_create(model.c_str(), assets.c_str(), &err);
#endif
#if OPEN_KWS_EN
    if (lang == Lang::EN)
        en_ = okws_en_engine_create(model.c_str(), assets.c_str(), &err);
#endif
    if (!zh_ && !en_)
        throw RuntimeError(std::string("open_kws: ") + (err ? err : "engine create failed"));
    if (p.langpack)
        apply_langpack(root + p.langpack);
    set_quality(CLIP_RATIO_MAX, MIN_SNR_DB);
}

Engine::~Engine()
{
    close();
}

void Engine::close()
{
#if OPEN_KWS_ZH
    if (zh_)
        okws_engine_destroy(zh_);
#endif
#if OPEN_KWS_EN
    if (en_)
        okws_en_engine_destroy(en_);
#endif
    zh_ = nullptr;
    en_ = nullptr;
}

// The English enroller's language rules, taken from assets/langpack_en.json so
// that the asset stays authoritative. The core carries the same table built
// in, so a missing or unreadable file is not fatal.
void Engine::apply_langpack(const std::string &path)
{
#if OPEN_KWS_EN
    if (!en_ || units_.empty())
        return;
    try {
        std::ifstream f(path);
        if (!f)
            throw std::runtime_error("cannot open " + path);
        Json lp = Json::parse(f);
        std::unordered_map<std::string, int> u2i;
        for (size_t i = 0; i < units_.size(); i++)
            u2i[units_[i]] = (int)i;
        std::vector<int> nuclei;
        for (const Json &s : lp.at("nuclei")) {
            auto it = u2i.find(s.get<std::string>());
            if (it != u2i.end())
                nuclei.push_back(it->second);
        }
        // Each onset is a space separated cluster; "" is the empty onset.
        std::vector<int> flat, lens;
        for (const Json &o : lp.at("onsets")) {
            std::istringstream ss(o.get<std::string>());
            std::vector<int> ids;
            std::string sym;
            bool all = true;
            while (ss >> sym) {
                auto it = u2i.find(sym);
                if (it == u2i.end())
                    all = false;
                else
                    ids.push_back(it->second);
            }
            if (all) {
                flat.insert(flat.end(), ids.begin(), ids.end());
                lens.push_back((int)ids.size());
            }
        }
        if (nuclei.empty())
            return;
        Json gate = lp.value("gate", Json::object());
        int min_nuclei = gate.value("min_nuclei", 3);
        int min_units = gate.value("min_units", 6);
        if (okws_en_engine_set_langpack(en_, nuclei.data(), (int)nuclei.size(), flat.data(),
                                        lens.data(), (int)lens.size(), min_nuclei,
                                        min_units) != 0) {
            fprintf(stderr, "open_kws: set_langpack failed (unit ids out of range), "
                            "using the built-in table\n");
            return;
        }
        printf("open_kws[en]: langpack %zu nuclei / %zu onsets, gate %d syllables / %d units\n",
               nuclei.size(), lens.size(), min_nuclei, min_units);
    } catch (const std::exception &e) {
        fprintf(stderr, "open_kws: langpack unreadable (%s), using the built-in table\n", e.what());
    }
#else
    (void)path;
#endif
}

// ---- streaming

std::vector<Event> Engine::push(const int16_t *pcm, size_t n)
{
    std::vector<Event> out;
#if OPEN_KWS_ZH
    if (zh_) {
        okws_event_t ev[kMaxEvents];
        int k = okws_engine_push(zh_, pcm, n, ev, kMaxEvents);
        if (k < 0)
            throw RuntimeError("open_kws: inference failed");
        for (int i = 0; i < k; i++)
            out.push_back({(size_t)ev[i].kw < kw_ids_.size() ? kw_ids_[ev[i].kw]
                                                              : std::to_string(ev[i].kw),
                           ev[i].score, ev[i].threshold, ev[i].start_ms, ev[i].end_ms, false,
                           0.0f});
        return out;
    }
#endif
#if OPEN_KWS_EN
    if (en_) {
        okws_en_event_t ev[kMaxEvents];
        int k = okws_en_engine_push(en_, pcm, n, ev, kMaxEvents);
        if (k < 0)
            throw RuntimeError("open_kws_en: inference failed");
        for (int i = 0; i < k; i++)
            out.push_back({(size_t)ev[i].kw < kw_ids_.size() ? kw_ids_[ev[i].kw]
                                                              : std::to_string(ev[i].kw),
                           ev[i].score, ev[i].threshold, ev[i].start_ms, ev[i].end_ms,
                           ev[i].has_weak != 0, ev[i].weak});
        return out;
    }
#endif
    language_missing();
}

std::vector<Event> Engine::flush()
{
    std::vector<Event> out;
#if OPEN_KWS_ZH
    if (zh_) {
        okws_event_t ev[kMaxEvents];
        int k = okws_engine_flush(zh_, ev, kMaxEvents);
        if (k < 0)
            throw RuntimeError("open_kws: inference failed");
        for (int i = 0; i < k; i++)
            out.push_back({(size_t)ev[i].kw < kw_ids_.size() ? kw_ids_[ev[i].kw]
                                                              : std::to_string(ev[i].kw),
                           ev[i].score, ev[i].threshold, ev[i].start_ms, ev[i].end_ms, false,
                           0.0f});
        return out;
    }
#endif
#if OPEN_KWS_EN
    if (en_) {
        okws_en_event_t ev[kMaxEvents];
        int k = okws_en_engine_flush(en_, ev, kMaxEvents);
        if (k < 0)
            throw RuntimeError("open_kws_en: inference failed");
        for (int i = 0; i < k; i++)
            out.push_back({(size_t)ev[i].kw < kw_ids_.size() ? kw_ids_[ev[i].kw]
                                                              : std::to_string(ev[i].kw),
                           ev[i].score, ev[i].threshold, ev[i].start_ms, ev[i].end_ms,
                           ev[i].has_weak != 0, ev[i].weak});
        return out;
    }
#endif
    language_missing();
}

void Engine::reset()
{
#if OPEN_KWS_ZH
    if (zh_)
        return okws_engine_reset(zh_);
#endif
#if OPEN_KWS_EN
    if (en_)
        return okws_en_engine_reset(en_);
#endif
    language_missing();
}

Stats Engine::stats()
{
    Stats s{};
#if OPEN_KWS_ZH
    if (zh_) {
        okws_stats_t t;
        okws_engine_stats(zh_, &t);
        s = {t.audio_ms, t.fe_ms, t.kpu_ms, t.dec_ms, t.n_infer, t.n_skip,
             t.last_score, t.chunk_max, t.best_score, t.level_rms, t.speech != 0, {}};
        int n = okws_engine_keyword_count(zh_);
        for (int i = 0; i < n; i++) {
            okws_kw_stats_t k;
            okws_engine_keyword_stats(zh_, i, &k);
            s.keywords.push_back({(size_t)i < kw_ids_.size() ? kw_ids_[i] : std::to_string(i),
                                  k.last_score, k.chunk_max, k.best_score, k.threshold,
                                  k.verify != 0, k.last_weak, k.n_rejected});
        }
        return s;
    }
#endif
#if OPEN_KWS_EN
    if (en_) {
        okws_en_stats_t t;
        okws_en_engine_stats(en_, &t);
        s = {t.audio_ms, t.fe_ms, t.kpu_ms, t.dec_ms, t.n_infer, t.n_skip,
             t.last_score, t.chunk_max, t.best_score, t.level_rms, t.speech != 0, {}};
        int n = okws_en_engine_keyword_count(en_);
        for (int i = 0; i < n; i++) {
            okws_en_kw_stats_t k;
            okws_en_engine_keyword_stats(en_, i, &k);
            s.keywords.push_back({(size_t)i < kw_ids_.size() ? kw_ids_[i] : std::to_string(i),
                                  k.last_score, k.chunk_max, k.best_score, k.threshold,
                                  k.verify != 0, k.last_weak, k.n_rejected});
        }
        return s;
    }
#endif
    language_missing();
}

void Engine::set_vad(bool on)
{
#if OPEN_KWS_ZH
    if (zh_)
        return okws_engine_set_vad(zh_, on);
#endif
#if OPEN_KWS_EN
    if (en_)
        return okws_en_engine_set_vad(en_, on);
#endif
    language_missing();
}

// ---- keywords

int Engine::add_keyword(const Json &rec)
{
    if ((int)kw_ids_.size() >= MAX_KEYWORDS)
        throw ValueError("too many keywords (max 8)");
    auto k = std::make_unique<KwArrays>();
    parse_keyword(rec, lang_, *k);
    const Json &cd = field(rec, "cooldown_ms");
    const Json &cf = field(rec, "confirm_frames");
    int cooldown = cd.is_null() ? 1500 : integer(cd, "cooldown_ms");
    int confirm = cf.is_null() ? 2 : integer(cf, "confirm_frames");
    int idx = -1;
#if OPEN_KWS_ZH
    if (zh_)
        idx = okws_engine_add_keyword(zh_, k->units, k->lens, k->weights, k->n_hyps, k->threshold,
                                      cooldown, confirm, k->verify_threshold);
#endif
#if OPEN_KWS_EN
    if (en_)
        idx = okws_en_engine_add_keyword(en_, k->units, k->lens, k->weights, k->n_hyps, k->syls,
                                         k->n_syls, k->threshold, cooldown, confirm,
                                         k->verify_threshold, k->tail);
#endif
    if (idx < 0)
        throw ValueError(lang_ == Lang::EN ? "invalid keyword units or syllables"
                                           : "invalid keyword units");
    const Json &id = field(rec, "kw_id");
    if (id.is_string())
        kw_ids_.push_back(id.get<std::string>());
    else if (id.is_null())
        kw_ids_.push_back("kw_" + std::to_string(idx));
    else
        kw_ids_.push_back(id.dump());
    return idx;
}

void Engine::set_keywords(const std::vector<Json> &recs)
{
    clear_keywords();
    for (const Json &r : recs)
        add_keyword(r);
    reset();
}

void Engine::clear_keywords()
{
#if OPEN_KWS_ZH
    if (zh_)
        okws_engine_clear_keywords(zh_);
#endif
#if OPEN_KWS_EN
    if (en_)
        okws_en_engine_clear_keywords(en_);
#endif
    kw_ids_.clear();
}

bool Engine::accepts(const Json &rec) const
{
    if (!rec.is_object())
        return false;
    auto sha = rec.find("units_sha1");
    if (!units_sha1_.empty() && sha != rec.end() && sha->is_string() &&
        !sha->get<std::string>().empty() && sha->get<std::string>() != units_sha1_)
        return false;
    auto n = rec.find("n_units");
    if (n != rec.end() && !n->is_null() && !(n->is_number() && n->get<int>() == prof().n_units))
        return false;
    auto lang = rec.find("lang");
    return lang == rec.end() || lang->is_null() ||
           (lang->is_string() && lang->get<std::string>() == prof().code);
}

Json &Engine::stamp(Json &rec) const
{
    rec["lang"] = prof().code;
    if (!units_sha1_.empty())
        rec["units_sha1"] = units_sha1_;
    rec["n_units"] = prof().n_units;
    return rec;
}

// ---- tuning

const char *Engine::set_tier(int idx)
{
    const Tier &t = prof().tiers.at(idx);
#if OPEN_KWS_ZH
    if (zh_) {
        okws_engine_set_bias(zh_, t.bias);
        okws_engine_set_verify(zh_, t.n_hyps, t.alpha, t.delta);
    }
#endif
#if OPEN_KWS_EN
    if (en_) {
        okws_en_engine_set_bias(en_, t.bias);
        okws_en_engine_set_verify(en_, t.n_hyps, t.alpha, t.delta);
    }
#endif
    return t.label;
}

void Engine::set_quality(double clip_ratio, double min_snr)
{
    if (clip_ratio < 0.0 || clip_ratio > 1.0)
        throw ValueError("clip_ratio must be in [0, 1]");
#if OPEN_KWS_ZH
    if (zh_)
        okws_engine_set_quality(zh_, clip_ratio, min_snr);
#endif
#if OPEN_KWS_EN
    if (en_)
        okws_en_engine_set_quality(en_, clip_ratio, min_snr);
#endif
}

// ---- enrollment

void Engine::enroll_begin(bool use_beam)
{
    int r = -1;
#if OPEN_KWS_ZH
    if (zh_)
        r = okws_engine_enroll_begin(zh_, use_beam);
#endif
#if OPEN_KWS_EN
    if (en_)
        r = okws_en_engine_enroll_begin(en_, use_beam);
#endif
    if (r != 0)
        throw RuntimeError("open_kws: cannot start enrollment");
    enroll_err_ = 0;
    enroll_done_ = false;
}

TakeResult Engine::enroll_add(const int16_t *pcm, size_t n, std::optional<double> noise)
{
    double nr = noise ? *noise : -1.0;
    int r = -1;
    const char *reason = "";
    TakeResult out{};
#if OPEN_KWS_ZH
    if (zh_) {
        okws_audio_metrics_t m{};
        r = okws_engine_enroll_add(zh_, pcm, n, &m, nr);
        reason = r >= 0 ? okws_audio_reason_str(r) : "";
        out.m = to_metrics(m);
    }
#endif
#if OPEN_KWS_EN
    if (en_) {
        okws_en_audio_metrics_t m{};
        r = okws_en_engine_enroll_add(en_, pcm, n, &m, nr);
        reason = r >= 0 ? okws_en_audio_reason_str(r) : "";
        out.m = to_metrics(m);
    }
#endif
    enroll_done_ = false;
    if (r < 0)
        throw RuntimeError("open_kws: enrollment not started or inference failed");
    out.ok = r == 0;
    out.reason = reason;
    return out;
}

int Engine::enroll_count()
{
#if OPEN_KWS_ZH
    if (zh_)
        return okws_engine_enroll_count(zh_);
#endif
#if OPEN_KWS_EN
    if (en_)
        return okws_en_engine_enroll_count(en_);
#endif
    language_missing();
}

EnrollProgress Engine::enroll_step()
{
    int done = 0, progress = 0, total = 1;
#if OPEN_KWS_ZH
    if (zh_)
        enroll_err_ = okws_engine_enroll_step(zh_, &done, &progress, &total);
#endif
#if OPEN_KWS_EN
    if (en_)
        enroll_err_ = okws_en_engine_enroll_step(en_, &done, &progress, &total);
#endif
    enroll_done_ = done != 0;
    return {done != 0, progress, total};
}

Json Engine::enroll_result(const std::string &kw_id)
{
    if (!enroll_done_)
        throw ValueError("enrollment not finished");
    Json d;
#if OPEN_KWS_ZH
    if (zh_) {
        if (enroll_err_ != 0)
            throw ValueError(okws_enroll_error_str(enroll_err_));
        auto r = std::make_unique<okws_enroll_result_t>();
        if (okws_engine_enroll_result(zh_, r.get()) != 0 || r->n_hyps == 0)
            throw ValueError("enrollment not finished");
        Json hyps = Json::array();
        for (int i = 0; i < r->n_hyps; i++)
            hyps.push_back({{"units", std::vector<int>(r->units[i], r->units[i] + r->lens[i])},
                            {"weight", round_to(r->weights[i], 1e6)}});
        Json pos = Json::array();
        for (int i = 0; i < r->n_pos; i++)
            pos.push_back(round_to(r->pos[i], 1e4));
        Json audio = Json::array();
        for (int i = 0; i < r->n_audio; i++) {
            const okws_audio_metrics_t &m = r->audio[i];
            Json a = metrics_json(m.dur, m.peak, m.clip_ratio, m.snr_db);
            a["idx"] = i;
            a["ok"] = true;
            audio.push_back(a);
        }
        d["kw_id"] = kw_id;
        d["n_units"] = 59;
        d["hypotheses"] = hyps;
        d["threshold"] = round_to(r->threshold, 1e4);
        d["verify_threshold"] = r->verify_threshold;
        d["cooldown_ms"] = 1500;
        d["confirm_frames"] = 2;
        d["calib"] = {{"gamma", 0.38},
                      {"pos_scores", pos},
                      {"neg_mean", round_to(r->neg_mean, 1e4)},
                      {"margin", round_to(r->margin, 1e4)},
                      {"bg", nullptr}};
        d["quality"] = {{"gate", {{"min_syllables", 4}, {"n_syllables", r->n_syllables}}},
                        {"audio", audio}};
    }
#endif
#if OPEN_KWS_EN
    if (en_) {
        if (enroll_err_ != 0)
            throw ValueError(okws_en_enroll_error_str(enroll_err_));
        auto r = std::make_unique<okws_en_enroll_result_t>();
        if (okws_en_engine_enroll_result(en_, r.get()) != 0 || r->n_hyps == 0)
            throw ValueError("enrollment not finished");
        Json hyps = Json::array();
        for (int i = 0; i < r->n_hyps; i++)
            hyps.push_back({{"units", std::vector<int>(r->units[i], r->units[i] + r->lens[i])},
                            {"weight", round_to(r->weights[i], 1e6)}});
        // verify: the main hypothesis plus its syllable grouping, so detection
        // needs no language rule
        Json verify = {{"units", std::vector<int>(r->units[0], r->units[0] + r->lens[0])},
                       {"syllables", std::vector<int>(r->syls[0], r->syls[0] + r->n_syls[0])},
                       {"aggregate", "min"},
                       {"threshold", r->verify_threshold}};
        Json pos = Json::array();
        for (int i = 0; i < r->n_pos; i++)
            pos.push_back(round_to(r->pos[i], 1e4));
        Json audio = Json::array();
        for (int i = 0; i < r->n_audio; i++) {
            const okws_en_audio_metrics_t &m = r->audio[i];
            Json a = metrics_json(m.dur, m.peak, m.clip_ratio, m.snr_db);
            a["idx"] = i;
            a["ok"] = true;
            audio.push_back(a);
        }
        d["kw_id"] = kw_id;
        d["lang"] = "en";
        d["n_units"] = 42;
        d["hypotheses"] = hyps;
        d["threshold"] = round_to(r->threshold, 1e4);
        d["cooldown_ms"] = 1500;
        d["confirm_frames"] = 2;
        d["verify"] = verify;
        d["tail"] = {{"enabled", false}, {"w", 4}, {"theta_spike", 0.5}};
        d["calib"] = {{"gamma", 0.38},
                      {"pos_scores", pos},
                      {"neg_mean", round_to(r->neg_mean, 1e4)},
                      {"margin", round_to(r->margin, 1e4)},
                      {"bg", nullptr}};
        d["quality"] = {{"gate", {{"n_nuclei", r->n_nuclei}, {"n_units", r->n_main_units}}},
                        {"audio", audio}};
    }
#endif
    if (d.is_null())
        language_missing();
    if (!verify_threshold(d))
        d["verify_threshold"] = prof().verify_threshold;
    return stamp(d);
}

std::vector<Confusion> Engine::enroll_confusion()
{
    std::vector<Confusion> out;
    auto id = [this](int i) {
        return (size_t)i < kw_ids_.size() ? kw_ids_[i] : std::to_string(i);
    };
#if OPEN_KWS_ZH
    if (zh_) {
        okws_confusion_t c[MAX_KEYWORDS];
        int n = okws_engine_enroll_confusion(zh_, c, MAX_KEYWORDS);
        if (n < 0)
            throw RuntimeError("open_kws: enrollment not started");
        for (int i = 0; i < n; i++)
            out.push_back({id(i), c[i].margin,
                           c[i].has_weak ? std::optional<double>(c[i].weak) : std::nullopt,
                           c[i].verify ? std::optional<double>(c[i].verify_threshold)
                                       : std::nullopt});
        return out;
    }
#endif
#if OPEN_KWS_EN
    if (en_) {
        okws_en_confusion_t c[MAX_KEYWORDS];
        int n = okws_en_engine_enroll_confusion(en_, c, MAX_KEYWORDS);
        if (n < 0)
            throw RuntimeError("open_kws_en: enrollment not started");
        for (int i = 0; i < n; i++)
            out.push_back({id(i), c[i].margin,
                           c[i].has_weak ? std::optional<double>(c[i].weak) : std::nullopt,
                           c[i].verify ? std::optional<double>(c[i].verify_threshold)
                                       : std::nullopt});
        return out;
    }
#endif
    language_missing();
}

void Engine::enroll_end()
{
#if OPEN_KWS_ZH
    if (zh_)
        okws_engine_enroll_end(zh_);
#endif
#if OPEN_KWS_EN
    if (en_)
        okws_en_engine_enroll_end(en_);
#endif
}

Confusion Engine::probe(const Json &rec, const int16_t *pcm, size_t n)
{
    auto k = std::make_unique<KwArrays>();
    parse_keyword(rec, lang_, *k);
    double margin = 0, score = 0, cut = 0;
    int has_score = 0, r = -1;
#if OPEN_KWS_ZH
    if (zh_)
        r = okws_engine_probe(zh_, k->units, k->lens, k->weights, k->n_hyps, k->threshold,
                              k->verify_threshold, pcm, n, &margin, &score, &has_score, &cut);
#endif
#if OPEN_KWS_EN
    if (en_)
        r = okws_en_engine_probe(en_, k->units, k->lens, k->weights, k->n_hyps, k->syls,
                                 k->n_syls, k->threshold, k->verify_threshold, pcm, n, &margin,
                                 &score, &has_score, &cut);
#endif
    if (r != 0)
        throw RuntimeError("open_kws: probe failed");
    const Json &id = field(rec, "kw_id");
    return {id.is_string() ? id.get<std::string>() : std::string(), margin,
            has_score ? std::optional<double>(score) : std::nullopt,
            std::isnan(cut) ? std::nullopt : std::optional<double>(cut)};
}

std::optional<std::vector<int>> Engine::syllabify(const std::vector<int> &units)
{
#if OPEN_KWS_EN
    if (en_) {
        if (units.empty() || units.size() > kMaxUnits)
            throw ValueError("1..64 units required");
        int out[kMaxUnits];
        int k = okws_en_engine_syllabify(en_, units.data(), (int)units.size(), out, kMaxUnits);
        if (k < 0)
            return std::nullopt;
        return std::vector<int>(out, out + std::min(k, kMaxUnits));
    }
#endif
    (void)units;
    throw RuntimeError("syllabify is English only");
}

// ---- display

std::string Engine::unit_text(const Json &rec) const
{
    std::vector<std::string> names;
    for (const Json &u : rec.at("hypotheses").at(0).at("units")) {
        int id = u.get<int>();
        names.push_back(id >= 0 && (size_t)id < units_.size() ? units_[id] : std::to_string(id));
    }
    auto join = [](const std::vector<std::string> &v, size_t a, size_t b) {
        std::string s;
        for (size_t i = a; i < b; i++)
            s += (i > a ? " " : "") + v[i];
        return s;
    };
    auto syls = syllables(rec);
    if (!syls || syls->empty())
        return join(names, 0, names.size());
    std::string out;
    size_t k = 0;
    for (int n : *syls) {
        if (k >= names.size())
            break;
        size_t e = std::min(names.size(), k + (size_t)std::max(n, 0));
        out += (out.empty() ? "" : " | ") + join(names, k, e);
        k = e;
    }
    if (k < names.size())
        out += (out.empty() ? "" : " | ") + join(names, k, names.size());
    return out;
}

// ---------------------------------------------------------------- helpers

std::pair<double, double> level(const int16_t *pcm, size_t n)
{
    double s = 0.0, e = 0.0;
    int peak = 0;
    for (size_t i = 0; i < n; i++) {
        int v = pcm[i] < 0 ? -(int)pcm[i] : pcm[i];
        if (v > peak)
            peak = v;
        s += pcm[i];
        e += (double)pcm[i] * (double)pcm[i];
    }
    double var = n ? e / (double)n - (s / (double)n) * (s / (double)n) : 0.0; // DC removed
    return {std::sqrt(var > 0.0 ? var : 0.0) / 32768.0, peak / 32768.0};
}

std::optional<std::pair<size_t, size_t>> trim(const int16_t *pcm, size_t n, Lang lang)
{
    size_t beg = 0, end = 0;
    int r = -1;
    if (!is_available(lang))
        lang = available().at(0);
#if OPEN_KWS_ZH
    if (lang == Lang::ZH)
        r = okws_trim(pcm, n, &beg, &end);
#endif
#if OPEN_KWS_EN
    if (lang == Lang::EN)
        r = okws_en_trim(pcm, n, &beg, &end);
#endif
    if (r != 0)
        return std::nullopt;
    return std::make_pair(beg, end);
}

std::optional<double> verify_threshold(const Json &rec)
{
    auto v = rec.find("verify");
    if (v != rec.end() && v->is_object()) {
        auto t = v->find("threshold");
        if (t != v->end() && t->is_number())
            return t->get<double>();
        return std::nullopt;
    }
    auto t = rec.find("verify_threshold");
    if (t != rec.end() && t->is_number())
        return t->get<double>();
    return std::nullopt;
}

std::optional<std::vector<int>> syllables(const Json &rec)
{
    auto v = rec.find("verify");
    if (v == rec.end() || !v->is_object())
        return std::nullopt;
    auto s = v->find("syllables");
    if (s == v->end() || !s->is_array())
        return std::nullopt;
    std::vector<int> out;
    for (const Json &x : *s)
        if (x.is_number())
            out.push_back(x.get<int>());
    return out;
}

void ensure_dir(const std::string &path)
{
    std::string cur;
    size_t i = 0;
    while (i <= path.size()) {
        size_t j = path.find('/', i);
        if (j == std::string::npos)
            j = path.size();
        cur = path.substr(0, j);
        if (!cur.empty())
            mkdir(cur.c_str(), 0755); // already there, or a parent we may not make
        i = j + 1;
    }
}

} // namespace kws
