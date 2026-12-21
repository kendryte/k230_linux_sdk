/* Copyright (c) 2026, Canaan Bright Sight Co., Ltd
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * On-board test for libopen_kws, driven through kws::Engine.
 *
 *     /root/app/open_kws/open_kws_test [-d DIR]
 *
 * Results go to the console; no display, no touch panel and no microphone are
 * needed, every signal is synthesised. Nothing is written to the enrollment
 * directories, so a run leaves registered words alone. Exit status 0 means
 * every case passed.
 *
 * The cases are chosen for where this code can go wrong *quietly*. Loading the
 * other language's model or CMVN constants, loading a record that belongs to
 * the other inventory, and failing to hand a kmodel back when the language
 * switches all produce a system that looks healthy and behaves wrongly. Those
 * get cases. Argument validation, setters that echo a value back, and debug
 * views nothing calls do not: when they break, they break loudly, and a test
 * is not what finds them.
 *
 * Each check reports the first thing it found wrong. Cases are independent;
 * one failure does not stop the run.
 *
 * What it cannot tell you: numerical correctness or whether a real wake word
 * actually fires. The acoustic path is never compared against reference
 * values, so an algorithm returning well-formed but wrong numbers passes here;
 * a real wake-up needs a microphone and a voice.
 */
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include <dirent.h>
#include <unistd.h>

#include "kws_engine.h"

using kws::Json;
using kws::Lang;

namespace {

constexpr int SR = kws::SAMPLE_RATE;
constexpr int CHUNK = kws::CHUNK;
std::string ROOT;

// ---------------------------------------------------------------- harness

// A case passes by returning "", fails by returning a reason or throwing.
using Case = std::function<std::string()>;

struct Runner {
    int ok = 0, fail = 0, skip = 0;
    std::vector<std::string> failures;

    void check(const std::string &name, const Case &fn)
    {
        std::string r;
        try {
            r = fn();
        } catch (const std::exception &e) {
            r = std::string("exception: ") + e.what();
        }
        if (r.empty()) {
            ok++;
            printf("  ok   %s\n", name.c_str());
        } else {
            fail++;
            failures.push_back(name + ": " + r);
            printf("  FAIL %-44s %s\n", name.c_str(), r.c_str());
        }
        fflush(stdout);
    }

    void skipped(const std::string &name, const std::string &why)
    {
        skip++;
        printf("  skip %-44s %s\n", name.c_str(), why.c_str());
    }

    void section(const std::string &title) { printf("\n--- %s\n", title.c_str()); }

    bool summary()
    {
        printf("\n%s\n", std::string(64, '=').c_str());
        printf("%d passed, %d failed, %d skipped\n", ok, fail, skip);
        for (const std::string &f : failures)
            printf("  ! %s\n", f.c_str());
        printf("%s\n", fail ? "FAILED" : "ALL PASSED");
        return fail == 0;
    }
};

// "" when fn() throws E, a reason otherwise.
template <typename E> std::string raises(const std::function<void()> &fn)
{
    try {
        fn();
    } catch (const E &) {
        return "";
    } catch (const std::exception &e) {
        return std::string("raised another error: ") + e.what();
    }
    return "did not raise";
}

std::string fmt(const char *f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    char buf[256];
    vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

// ---------------------------------------------------------------- signals

std::vector<int16_t> silence(int n)
{
    return std::vector<int16_t>(n, 0);
}

std::vector<int16_t> tone(int n, double freq = 440, double amp = 6000)
{
    std::vector<int16_t> b(n);
    double k = 2.0 * M_PI * freq / SR;
    for (int i = 0; i < n; i++)
        b[i] = (int16_t)(amp * std::sin(k * i));
    return b;
}

// A rising chirp with an envelope: not speech, but broadband enough that the
// frontend and the encoder see something non-trivial.
std::vector<int16_t> sweep(int n, double f0 = 180, double f1 = 2600, double amp = 9000)
{
    std::vector<int16_t> b(n);
    for (int i = 0; i < n; i++) {
        double t = (double)i / n;
        double f = f0 + (f1 - f0) * t;
        double env = std::min({1.0, 4.0 * t, 4.0 * (1.0 - t)});
        b[i] = (int16_t)(amp * env * std::sin(2.0 * M_PI * f * i / SR));
    }
    return b;
}

std::vector<int16_t> cat(std::initializer_list<std::vector<int16_t>> parts)
{
    std::vector<int16_t> out;
    for (const auto &p : parts)
        out.insert(out.end(), p.begin(), p.end());
    return out;
}

// Units valid in both inventories (ids < 42 < 59), so one literal serves both.
Json record(const std::string &kw_id = "t_kw", std::vector<int> units = {18, 15, 22, 13, 25},
            double th = -3.0, const Json &verify = nullptr)
{
    Json rec = {{"kw_id", kw_id},
                {"threshold", th},
                {"hypotheses", Json::array({{{"units", units}, {"weight", 1.0}}})}};
    if (!verify.is_null())
        rec["verify"] = verify;
    return rec;
}

bool has_entry(const std::string &dir, const std::string &name)
{
    DIR *d = opendir(dir.c_str());
    if (!d)
        return false;
    bool found = false;
    while (struct dirent *e = readdir(d))
        found |= name == e->d_name;
    closedir(d);
    return found;
}

// ---------------------------------------------------------------- library level

void test_module(Runner &r)
{
    r.section("library");

    r.check("library surface", [] {
        auto langs = kws::available();
        if (langs.empty())
            return std::string("available() is empty");
        if (SR != 16000 || CHUNK != 2560 || kws::MAX_KEYWORDS != 8)
            return fmt("constants %d/%d/%d", SR, CHUNK, kws::MAX_KEYWORDS);
        return std::string();
    });

    // level / trim / ensure_dir: metering, endpointing and writing a keyword
    // all go through these.
    r.check("audio helpers", [] {
        auto t = tone(CHUNK);
        auto [rms, peak] = kws::level(t.data(), t.size());
        if (!(rms > 0.0 && rms < 1.0 && peak > 0.0 && peak < 1.0))
            return fmt("level(tone) = %.4f/%.4f", rms, peak);
        auto s = silence(CHUNK);
        auto z = kws::level(s.data(), s.size());
        if (z.first != 0.0 || z.second != 0.0)
            return std::string("level(silence) is not zero");
        Lang l = kws::available()[0];
        auto quiet = silence(SR);
        if (kws::trim(quiet.data(), quiet.size(), l))
            return std::string("trim found speech in silence");
        auto loud = cat({silence(SR / 2), sweep(SR), silence(SR / 2)});
        auto span = kws::trim(loud.data(), loud.size(), l);
        if (!span)
            return std::string("trim found nothing in a loud middle section");
        if (!(span->first < span->second && span->second <= (size_t)SR * 2))
            return fmt("trim span %zu..%zu", span->first, span->second);
        std::string d = ROOT + "enroll/_t/x/";
        kws::ensure_dir(d); // nested
        bool made = has_entry(ROOT + "enroll/_t", "x");
        rmdir((ROOT + "enroll/_t/x").c_str());
        rmdir((ROOT + "enroll/_t").c_str());
        return made ? std::string() : std::string("ensure_dir did not create a nested path");
    });

    // Chinese records carry the verification threshold flat, English ones
    // inside verify{}; the facade has to read either.
    r.check("both record schemas are readable", [] {
        if (kws::verify_threshold({{"verify_threshold", -3.0}}) != -3.0)
            return std::string("flat verify_threshold not read");
        if (kws::verify_threshold({{"verify", {{"threshold", -6.0}}}}) != -6.0)
            return std::string("nested verify.threshold not read");
        if (kws::verify_threshold(Json::object()))
            return std::string("a record without a threshold did not give none");
        auto s = kws::syllables({{"verify", {{"syllables", {2, 3}}}}});
        if (!s || *s != std::vector<int>{2, 3})
            return std::string("syllables not read");
        if (kws::syllables({{"verify_threshold", -3.0}}))
            return std::string("syllables invented for a flat record");
        return std::string();
    });
}

// ---------------------------------------------------------------- per language

// Construction and, more to the point, release. Switching language closes one
// engine and opens the other. If the kmodel is not handed back to the KPU pool
// the second open fails, so the reopen loop is the real subject here.
void test_engine(Runner &r, Lang lang)
{
    const kws::Profile &p = kws::profile(lang);
    r.check("engine loads, reports itself, releases x3", [&] {
        {
            kws::Engine e(lang, ROOT);
            if ((int)e.units().size() != p.n_units)
                return fmt("units %zu, profile says %d", e.units().size(), p.n_units);
            if (e.units_sha1().empty())
                return std::string("no units_sha1");
            if (e.lang() != lang || e.enroll_dir() != ROOT + p.enroll_dir)
                return std::string("lang/enroll_dir wrong");
        }
        for (int i = 0; i < 3; i++)
            kws::Engine e(lang, ROOT);
        return std::string();
    });
}

// The quiet failures. A mismatched kmodel, mismatched CMVN constants or a
// record from the other inventory all load without complaint and then score
// nonsense; each has a guard, and each guard is checked here.
void test_cross_language(Runner &r, Lang lang, kws::Engine &eng)
{
    Lang other = lang == Lang::ZH ? Lang::EN : Lang::ZH;
    if (!kws::is_available(other)) {
        r.skipped("cross-language guards", "only one language built");
        return;
    }
    // Engine always loads its own profile's files, so the mixed-up loads are
    // staged in a scratch tree of symlinks that swaps one of them.
    r.check("the other language's model and assets are refused", [&] {
        const kws::Profile &mine = kws::profile(lang), &theirs = kws::profile(other);
        std::string tmp = ROOT + "enroll/_x/";
        auto stage = [&](const char *model, const char *assets) {
            std::string m = tmp + mine.model, a = tmp + mine.assets;
            kws::ensure_dir(m.substr(0, m.rfind('/') + 1));
            kws::ensure_dir(a.substr(0, a.rfind('/') + 1));
            unlink(m.c_str());
            unlink(a.c_str());
            unlink((tmp + mine.units).c_str());
            return symlink((ROOT + model).c_str(), m.c_str()) == 0 &&
                   symlink((ROOT + assets).c_str(), a.c_str()) == 0 &&
                   symlink((ROOT + mine.units).c_str(), (tmp + mine.units).c_str()) == 0;
        };
        auto cleanup = [&] {
            unlink((tmp + mine.model).c_str());
            unlink((tmp + mine.assets).c_str());
            unlink((tmp + mine.units).c_str());
            std::string m = std::string(mine.model);
            rmdir((tmp + m.substr(0, m.rfind('/'))).c_str());
            rmdir((tmp + mine.code).c_str());
            rmdir(tmp.c_str());
        };
        std::string bad;
        if (!stage(theirs.model, mine.assets)) {
            bad = "cannot stage the other model";
        } else if (!(bad = raises<kws::RuntimeError>([&] { kws::Engine e(lang, tmp); })).empty()) {
            bad = "the other model: " + bad;
        } else if (!stage(mine.model, theirs.assets)) {
            bad = "cannot stage the other assets";
        } else if (!(bad = raises<kws::RuntimeError>([&] { kws::Engine e(lang, tmp); })).empty()) {
            bad = "the other assets: " + bad;
        }
        cleanup();
        return bad;
    });

    r.check("foreign records refused, legacy ones kept", [&] {
        Json mine = record("mine");
        eng.stamp(mine);
        if (!(mine["lang"] == kws::profile(lang).code && mine["units_sha1"] == eng.units_sha1() &&
              mine["n_units"] == kws::profile(lang).n_units))
            return std::string("stamp() did not mark the record");
        if (!eng.accepts(mine))
            return std::string("own record refused");
        if (!eng.accepts(record("legacy")))
            return std::string("a legacy record carrying no identity was refused");
        Json foreign = mine;
        foreign["lang"] = kws::profile(other).code;
        foreign["units_sha1"] = "deadbeef1234";
        foreign["n_units"] = kws::profile(other).n_units;
        return eng.accepts(foreign) ? std::string("a foreign record was accepted")
                                    : std::string();
    });
}

void test_keywords(Runner &r, kws::Engine &eng)
{
    r.check("keywords add / replace / clear / limit", [&] {
        eng.clear_keywords();
        if (eng.add_keyword(record("a")) != 0 || eng.add_keyword(record("b")) != 1)
            return std::string("indices are not sequential");
        if (eng.keywords() != std::vector<std::string>{"a", "b"})
            return std::string("keywords() wrong after add");
        eng.clear_keywords();
        eng.set_keywords({record("x"), record("y")});
        if (eng.keywords() != std::vector<std::string>{"x", "y"})
            return std::string("set_keywords wrong");
        eng.clear_keywords();
        for (int i = 0; i < kws::MAX_KEYWORDS; i++)
            eng.add_keyword(record("k" + std::to_string(i)));
        std::string out = raises<kws::ValueError>([&] { eng.add_keyword(record("over")); });
        eng.clear_keywords();
        return out;
    });

    // One case over every malformed shape rather than one case each: this is
    // stable validation code, it only needs to be known to still be on.
    r.check("malformed records refused, mismatched grouping re-derived", [&] {
        Json one = Json::array({{{"units", {3}}}});
        Json nine = Json::array();
        for (int i = 0; i < 9; i++)
            nine.push_back({{"units", {3}}});
        std::vector<std::pair<std::string, Json>> bad = {
            {"no hypotheses", {{"threshold", -3.0}}},
            {"no threshold", {{"hypotheses", one}}},
            {"no units", {{"threshold", -3.0}, {"hypotheses", Json::array({{{"weight", 1.0}}})}}},
            {"empty units",
             {{"threshold", -3.0}, {"hypotheses", Json::array({{{"units", Json::array()}}})}}},
            {"unit out of range",
             {{"threshold", -3.0}, {"hypotheses", Json::array({{{"units", {999}}}})}}},
            {"negative unit",
             {{"threshold", -3.0}, {"hypotheses", Json::array({{{"units", {-1}}}})}}},
            {"nine hypotheses", {{"threshold", -3.0}, {"hypotheses", nine}}},
            {"not a dict", Json::array({1, 2})},
        };
        for (const auto &b : bad) {
            std::string out = raises<kws::ValueError>([&] { eng.add_keyword(b.second); });
            if (!out.empty())
                return b.first + ": " + out;
        }
        // A grouping whose lengths do not add up is ignored and re-derived
        // from the language pack, so an older or hand-edited record still loads.
        eng.clear_keywords();
        Json rec = record("s", {18, 15, 22}, -3.0, {{"syllables", {2, 2}}, {"threshold", -6.0}});
        std::string out =
            eng.add_keyword(rec) == 0 ? "" : "a mismatched verify.syllables was rejected";
        eng.clear_keywords();
        return out;
    });
}

void test_streaming(Runner &r, kws::Engine &eng)
{
    r.check("push events, clock and stats", [&] {
        eng.clear_keywords();
        eng.add_keyword(record("s"));
        eng.reset();
        auto s = silence(CHUNK);
        eng.push(s.data(), s.size());
        eng.reset();
        for (int i = 0; i < 4; i++)
            eng.push(s.data(), s.size());
        kws::Stats st = eng.stats();
        double want = 4 * CHUNK * 1000.0 / SR;
        if (std::fabs(st.audio_ms - want) > 1.0)
            return fmt("clock advanced %.1f ms, expected %.1f", st.audio_ms, want);
        if (st.keywords.size() != 1 || st.keywords[0].kw_id != "s")
            return fmt("stats lists %zu keyword(s)", st.keywords.size());
        return std::string();
    });

    // With the VAD on, silence must not reach the KPU; with it off, it must.
    // The cheapest proof the gate is wired to the encoder at all.
    r.check("VAD gates silence, disabling it runs the KPU", [&] {
        auto s = silence(CHUNK);
        eng.set_vad(true);
        eng.reset();
        for (int i = 0; i < 6; i++)
            eng.push(s.data(), s.size());
        int skipped = eng.stats().n_skip;
        eng.set_vad(false);
        eng.reset();
        for (int i = 0; i < 6; i++)
            eng.push(s.data(), s.size());
        int ran = eng.stats().n_infer;
        eng.set_vad(true);
        if (skipped == 0)
            return std::string("VAD on: nothing was skipped");
        return ran > 0 ? std::string() : std::string("VAD off: no inference ran");
    });

    // A threshold only a near-perfect match reaches, so a chirp firing means
    // the trigger path is broken, not that the day was noisy.
    r.check("a non-speech chirp does not wake a word", [&] {
        eng.clear_keywords();
        eng.add_keyword(record("strict", {18, 15, 22, 13, 25}, -0.2));
        eng.set_vad(false);
        eng.reset();
        size_t fired = 0;
        auto c = sweep(CHUNK);
        for (int i = 0; i < 8; i++)
            fired += eng.push(c.data(), c.size()).size();
        eng.set_vad(true);
        eng.clear_keywords();
        return fired ? fmt("a chirp triggered %zu wake-up(s)", fired) : std::string();
    });
}

// The state machine end to end: several steps, several early-exit error paths,
// and a progress counter only some of them touch. A chirp is not speech, so
// the run ends in a documented error rather than a keyword. What is checked is
// that the path executes and reports that error instead of hanging or raising
// something unexpected.
void test_enrollment(Runner &r, kws::Engine &eng)
{
    r.check("enroll_result before enroll_begin raises",
            [&] { return raises<kws::ValueError>([&] { eng.enroll_result("t"); }); });

    // The enroller captures the quality limits when enroll_begin() constructs
    // it, so they must be relaxed BEFORE that call -- a synthesised chirp has
    // too flat an energy profile to clear the default SNR floor.
    eng.set_quality(1.0, -200.0);
    eng.enroll_begin();

    r.check("silence refused, three synthetic takes accepted", [&] {
        if (eng.enroll_count() != 0)
            return std::string("enroll_count did not start at zero");
        // Silence stays refused with the gate wide open: the peak check runs
        // ahead of the SNR one and set_quality cannot switch it off.
        auto s = silence(SR);
        if (eng.enroll_add(s.data(), s.size(), std::nullopt).ok)
            return std::string("silence was accepted as a take");
        std::string early = raises<kws::ValueError>([&] { eng.enroll_result("t"); });
        if (!early.empty())
            return "result before the steps finished: " + early;
        std::string refused;
        for (int i = 0; i < 3; i++) {
            auto c = sweep((int)(SR * 0.8), 200 + 90 * i);
            kws::TakeResult t = eng.enroll_add(c.data(), c.size(), std::nullopt);
            if (!t.ok)
                refused += (refused.empty() ? "" : ", ") + t.reason;
        }
        if (!refused.empty())
            return "takes refused: " + refused;
        return eng.enroll_count() == 3 ? std::string()
                                       : std::string("enroll_count did not follow");
    });

    r.check("enroll_step runs to a documented outcome", [&] {
        kws::EnrollProgress p{false, 0, 1};
        for (int i = 0; i < 400 && !p.done; i++) // bounded: the loop must end
            p = eng.enroll_step();
        if (!p.done)
            return std::string("did not finish in 400 steps");
        if (!(0 <= p.progress && p.progress <= p.total))
            return fmt("progress %d/%d out of range", p.progress, p.total);
        if (p.total <= 1)
            return fmt("three takes on file but total is %d", p.total);
        static const char *known[] = {"need at least 2 recordings", "no unit sequence decoded",
                                      "no phoneme sequence decoded", "keyword too short",
                                      "wake word too short", "recordings inconsistent",
                                      "model error"};
        try {
            Json rec = eng.enroll_result("t_kw");
            for (const char *k : {"kw_id", "hypotheses", "threshold"})
                if (!rec.contains(k))
                    return std::string("record missing ") + k;
        } catch (const kws::ValueError &e) {
            for (const char *k : known)
                if (std::string(e.what()) == k)
                    return std::string();
            return std::string("undocumented error ") + e.what();
        }
        return std::string();
    });

    eng.enroll_end();
    eng.set_quality(kws::CLIP_RATIO_MAX, kws::MIN_SNR_DB);
    r.check("enroll_add after enroll_end raises", [&] {
        return raises<kws::RuntimeError>([&] {
            auto t = tone(SR);
            eng.enroll_add(t.data(), t.size(), std::nullopt);
        });
    });
}

// The only language rule that runs on the board. Chinese syllables follow
// from the unit ids; English ones are cut at enrollment by the language pack
// and have to be right, because the second stage groups by those lengths.
void test_english_rules(Runner &r, kws::Engine &eng)
{
    r.check("syllabification and syllable rendering", [&] {
        std::vector<int> kendryte = {18, 15, 22, 13, 25, 11, 30, 8, 33}; // HH EY K EH N D R AY T
        auto got = eng.syllabify(kendryte);
        if (!got || *got != std::vector<int>{2, 3, 4})
            return std::string("syllabify did not give [2, 3, 4]");
        if (eng.syllabify({24, 24, 24})) // M M M, no vowel nucleus
            return std::string("a sequence with no vowel nucleus got a grouping");
        std::string text =
            eng.unit_text(record("g", kendryte, -3.0, {{"syllables", {2, 3, 4}}, {"threshold", -6.0}}));
        size_t bars = 0;
        for (char ch : text)
            bars += ch == '|';
        return bars == 2 ? std::string() : "unit_text did not group: " + text;
    });
}

std::string program_dir()
{
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0)
        return "./";
    buf[n] = 0;
    std::string p(buf);
    return p.substr(0, p.rfind('/') + 1);
}

} // namespace

int main(int argc, char **argv)
{
    ROOT = program_dir();
    int c;
    while ((c = getopt(argc, argv, "d:h")) != -1) {
        if (c == 'd') {
            ROOT = optarg;
            if (ROOT.back() != '/')
                ROOT += '/';
        } else {
            printf("Usage: %s [-d DIR]   (DIR: model / asset directory, default: the program's)\n",
                   argv[0]);
            return c == 'h' ? 0 : 1;
        }
    }

    printf("open_kws interface test\nlanguages in libopen_kws:");
    for (Lang l : kws::available())
        printf(" %s", kws::profile(l).code);
    printf("\n");
    Runner r;
    test_module(r);

    for (Lang lang : kws::available()) {
        r.section(kws::profile(lang).code);
        test_engine(r, lang);
        try {
            kws::Engine eng(lang, ROOT);
            test_cross_language(r, lang, eng);
            test_keywords(r, eng);
            test_streaming(r, eng);
            test_enrollment(r, eng);
            if (lang == Lang::EN)
                test_english_rules(r, eng);
        } catch (const std::exception &e) {
            r.fail++;
            r.failures.push_back(std::string(kws::profile(lang).code) + ": aborted: " + e.what());
            printf("  FAIL %s aborted: %s\n", kws::profile(lang).code, e.what());
        }
    }
    return r.summary() ? 0 : 1;
}
