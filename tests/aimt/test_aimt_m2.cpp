// AIMT-M2 tests. All audio is SYNTHETIC_AUDIO generated in memory (nothing committed). Results say nothing about
// real audio: PUBLIC_LICENSED_AUDIO / OWNER_REAL_AUDIO = NOT_MEASURED.
#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <functional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "dsp/beat_tracker.h"
#include "exporters/korg/korg_style_smf.h"
#include "ingest/style_ingester.h"
#include "ingest/transcription_parser.h"

namespace dsp = ai_arranger::aimt::dsp;
using namespace ai_arranger::aimt::ingest;
namespace korg = ai_arranger::exporters::korg;
namespace fs = std::filesystem;

static int g_fail = 0;
#define CHECK(c)                                                                          \
    do {                                                                                  \
        if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } \
    } while (0)

constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kSr = 44100;
using Sig = std::vector<float>;

struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed = 0x9E3779B97F4A7C15ull) : s(seed) {}
    uint64_t u() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    double next() { return double(u() >> 11) / double(1ull << 52) - 1.0; }   // [-1,1)
    uint32_t below(uint32_t n) { return uint32_t(u() % n); }
};

// ── beat fixtures ────────────────────────────────────────────────────────
struct Truth { std::vector<double> beats, downbeats; };

// `nb` beats per bar; beat 1 = low kick (accent), others = noise ticks / hats. Beats on an exact grid from t=0.
static Sig clickLoop(double bpm, int nb, int bars, Truth& truth, bool snare_mix = true) {
    const double per = 60.0 / bpm;
    Sig x(size_t((bars * nb * per + 0.3) * kSr), 0.f);
    Rng r;
    for (int i = 0; i < bars * nb; ++i) {
        const double t0 = i * per;
        truth.beats.push_back(t0);
        if (i % nb == 0) truth.downbeats.push_back(t0);
        const size_t o = size_t(std::llround(t0 * kSr));
        const bool kick = i % nb == 0;
        for (size_t k = 0; o + k < x.size() && k < size_t(0.12 * kSr); ++k) {
            const double t = double(k) / kSr;
            double v;
            if (kick) v = 0.7 * std::exp(-t / 0.05) * std::sin(2 * kPi * (55 + 90 * std::exp(-t / 0.015)) * t);
            else if (snare_mix && i % nb == 1) v = 0.35 * std::exp(-t / 0.04) * r.next();
            else v = 0.18 * std::exp(-t / 0.012) * std::sin(2 * kPi * 3500 * t);
            x[o + k] += float(v);
        }
    }
    return x;
}

static double f1(const std::vector<double>& est, const std::vector<double>& ref, double tol = 0.07) {
    std::vector<bool> used(est.size(), false);
    size_t tp = 0;
    for (double r : ref)
        for (size_t i = 0; i < est.size(); ++i)
            if (!used[i] && std::fabs(est[i] - r) <= tol) { used[i] = true; ++tp; break; }
    if (tp == 0) return 0;
    const double p = double(tp) / double(est.size()), rc = double(tp) / double(ref.size());
    return 2 * p * rc / (p + rc);
}

static bool gridSane(const dsp::BeatGrid& g, double dur_s) {
    if (!std::isfinite(g.tempo_bpm) || !std::isfinite(g.confidence)) return false;
    if (g.confidence < 0 || g.confidence > 1) return false;
    if (g.time_sig_den != 4 || (g.time_sig_num != 3 && g.time_sig_num != 4)) return false;
    if (g.tempo_bpm != 0 && (g.tempo_bpm < 40.0 || g.tempo_bpm > 240.0)) return false;
    for (size_t i = 0; i < g.beats_s.size(); ++i) {
        if (!std::isfinite(g.beats_s[i]) || g.beats_s[i] < 0 || g.beats_s[i] >= dur_s) return false;
        if (i && g.beats_s[i] <= g.beats_s[i - 1]) return false;
    }
    std::set<double> b(g.beats_s.begin(), g.beats_s.end());
    for (double d : g.downbeats_s) if (!b.count(d)) return false;
    if (!g.downbeats_s.empty() && g.downbeats_s.size() >= g.beats_s.size()) return false;   // strict subset
    if (g.confidence == 0 && (!g.beats_s.empty() || !g.downbeats_s.empty())) return false;
    return true;
}

static void beatTests() {
    struct C { double bpm; int nb; int bars; };
    double worstTempoErr = 0, minBeatF1 = 1, minDownF1 = 1;
    for (C c : {C{75, 4, 8}, C{96, 4, 8}, C{120, 4, 8}, C{140, 4, 8}, C{108, 3, 8}}) {
        Truth t;
        const Sig x = clickLoop(c.bpm, c.nb, c.bars, t);
        const auto g = dsp::trackBeats(x, kSr);
        const double dur = double(x.size()) / kSr;
        CHECK(gridSane(g, dur));
        const double err = std::fabs(g.tempo_bpm - c.bpm) / c.bpm;
        const double bf = f1(g.beats_s, t.beats), df = f1(g.downbeats_s, t.downbeats);
        std::printf("beat bpm=%.0f nb=%d -> est %.2f (err %.2f%%) sig=%d/4 beatF1=%.3f downF1=%.3f conf=%.2f\n", c.bpm, c.nb,
                    g.tempo_bpm, 100 * err, g.time_sig_num, bf, df, g.confidence);
        CHECK(err <= 0.04);
        CHECK(g.time_sig_num == c.nb);
        CHECK(bf >= 0.9);
        CHECK(df >= 0.8);
        CHECK(g.confidence > 0.3);
        worstTempoErr = std::max(worstTempoErr, err);
        minBeatF1 = std::min(minBeatF1, bf);
        minDownF1 = std::min(minDownF1, df);
        CHECK(dsp::trackBeats(x, kSr).beats_s == g.beats_s);   // deterministic
    }
    std::printf("SUMMARY SYNTHETIC_AUDIO worst_tempo_err=%.2f%% min_beat_F1=%.3f min_down_F1=%.3f\n", 100 * worstTempoErr, minBeatF1, minDownF1);

    // Resilience: nothing may crash, go non-finite, or invent a grid.
    const auto empty = dsp::trackBeats({}, kSr);
    CHECK(empty.confidence == 0 && empty.beats_s.empty() && empty.tempo_bpm == 0);
    const Sig silent(size_t(10 * kSr), 0.f);
    CHECK(dsp::trackBeats(silent, kSr).confidence == 0);
    Truth t0;
    const Sig shortSig = clickLoop(120, 4, 1, t0);   // ~2.3 s < kBeatMinSeconds
    CHECK(dsp::trackBeats(shortSig, kSr).confidence == 0);
    Rng r(7);
    Sig noise(size_t(12 * kSr));
    for (auto& v : noise) v = float(0.5 * r.next());
    const auto gn = dsp::trackBeats(noise, kSr);
    CHECK(gridSane(gn, 12.0));
    CHECK(gn.confidence == 0);   // non-periodic
    Sig nan = clickLoop(120, 4, 6, t0);
    nan[1000] = std::numeric_limits<float>::quiet_NaN();
    nan[2000] = std::numeric_limits<float>::infinity();
    CHECK(gridSane(dsp::trackBeats(nan, kSr), double(nan.size()) / kSr));
    Sig huge = clickLoop(120, 4, 6, t0);
    for (auto& v : huge) v *= 1e30f;
    CHECK(gridSane(dsp::trackBeats(huge, kSr), double(huge.size()) / kSr));
    CHECK(dsp::trackBeats(silent, 100).confidence == 0);       // bad sample rates
    CHECK(dsp::trackBeats(silent, 4000000).confidence == 0);
    Sig dc(size_t(10 * kSr), 0.7f);
    CHECK(dsp::trackBeats(dc, kSr).confidence == 0);
    // Tail is never dropped: a click track that ends exactly on a beat still gets a late beat.
    Truth t1;
    const Sig tailSig = clickLoop(120, 4, 4, t1);
    const auto gt = dsp::trackBeats(tailSig, kSr);
    CHECK(!gt.beats_s.empty() && gt.beats_s.back() > t1.beats.back() - 0.1);
}

// ── parser fixtures ──────────────────────────────────────────────────────
static const std::string kBase =
    R"({"schema":"aimt_transcription_v1","producer":{"name":"aimt-worker","version":"0.0.1"},)"
    R"("source":{"stem":"My Style","sample_rate":48000,"duration_s":10.5,"rights_attestation":"owner"},)"
    R"("audio_quality":{"snr_db":30.0,"clipped_ratio":0.0,"loop_wrap_jump":0.5,"flags":[]},)"
    R"("grid":{"tempo_bpm":120.0,"time_sig":[4,4],"beats_s":[0.0,0.5],"downbeats_s":[0.0],"confidence":0.9,"method":"dsp"},)"
    R"("sections":[{"id":"s1","start_bar":0,"bars":2,"role_guess":"main","transpose_to_cmajor7":-2,"chord_label_meta":["Dm7"]},)"
    R"({"id":"s2","start_bar":2,"bars":1,"role_guess":"fill","transpose_to_cmajor7":0}],)"
    R"("tracks":[)"
    R"({"role":"DRUM","section_id":"s1","reliability":0.9,"excluded":false,"exclude_reason":"","notes":[)"
    R"({"tick":0,"dur":120,"pitch":36,"vel":100,"conf":0.9},{"tick":480,"dur":120,"pitch":5,"vel":90},)"
    R"({"tick":3700,"dur":140,"pitch":38,"vel":80},{"tick":3839,"dur":1,"pitch":42,"vel":70}]},)"
    R"({"role":"BASS","section_id":"s1","reliability":0.8,"notes":[)"
    R"({"tick":0,"dur":480,"pitch":40,"vel":100},{"tick":480,"dur":240,"pitch":9,"vel":100},)"
    R"({"tick":960,"dur":240,"pitch":14,"vel":100},{"tick":1440,"dur":240,"pitch":2,"vel":100}]},)"
    R"({"role":"ACC1","section_id":"s1","reliability":0.3,"notes":[{"tick":0,"dur":480,"pitch":60,"vel":90}]},)"
    R"({"role":"ACC2","section_id":"s2","reliability":0.95,"excluded":true,"exclude_reason":"bleed","notes":[{"tick":0,"dur":480,"pitch":64,"vel":90}]},)"
    R"({"role":"PERC","section_id":"s2","reliability":0.7,"notes":[{"tick":0,"dur":60,"pitch":3,"vel":90}]})"
    R"(],"ppqn":480})";

static std::string mut(const std::string& find, const std::string& repl, const std::string& base = kBase) {
    const auto p = base.find(find);
    if (p == std::string::npos) { std::printf("FAIL fixture missing '%s'\n", find.c_str()); ++g_fail; return base; }
    std::string s = base;
    s.replace(p, find.size(), repl);
    return s;
}
static bool rejects(const std::string& json, const char* name, const char* needle = nullptr) {
    const auto r = parseAimtTranscriptionV1(json);
    const auto* e = std::get_if<std::string>(&r);
    if (!e) { std::printf("FAIL parser accepted: %s\n", name); ++g_fail; return false; }
    if (needle && e->find(needle) == std::string::npos) {
        std::printf("FAIL %s: reason '%s' lacks '%s'\n", name, e->c_str(), needle);
        ++g_fail;
        return false;
    }
    return true;
}

static void parserTests() {
    const auto ok = parseAimtTranscriptionV1(kBase);
    CHECK(std::holds_alternative<AimtTranscription>(ok));
    if (auto* t = std::get_if<AimtTranscription>(&ok)) {
        CHECK(t->ppqn == 480 && t->tempo_bpm == 120.0 && t->num == 4 && t->den == 4);
        CHECK(t->sections.size() == 2 && t->tracks.size() == 5);
        CHECK(t->tracks[1].korg_channel == korg::kBassCh && t->tracks[0].korg_channel == korg::kDrumCh);
        CHECK(t->tracks[2].korg_channel == korg::kAcc1Ch && t->tracks[3].korg_channel == korg::kAcc1Ch + 1);
        CHECK(t->tracks[4].korg_channel == korg::kPercCh);
        CHECK(t->source_stem == "My Style");
    }
    rejects("", "empty");
    rejects(kBase + "x", "trailing garbage", "trailing");
    rejects(kBase + " {}", "trailing second doc", "trailing");
    rejects(mut(",\"ppqn\":480}", ",\"ppqn\":480,\"extra\":1}"), "unknown top key", "unknown key");
    rejects(mut("\"stem\":", "\"stemm\":"), "unknown nested key", "unknown key");
    rejects(mut("\"pitch\":5,", "\"pitch\":5,\"bogus\":1,"), "unknown note key", "unknown key");
    rejects(mut(",\"ppqn\":480}", ",\"ppqn\":480,\"ppqn\":480}"), "duplicate key", "duplicate key");
    rejects(mut("\"pitch\":36,", "\"pitch\":36,\"pitch\":36,"), "duplicate note key", "duplicate key");
    rejects(mut("120.0", "NaN"), "NaN tempo");
    rejects(mut("120.0", "Infinity"), "Infinity tempo");
    rejects(mut("120.0", "-Infinity"), "-Infinity tempo");
    rejects(mut("120.0", "1e999"), "overflow tempo", "range");
    rejects(mut("0.9,\"excluded\"", "NaN,\"excluded\""), "NaN reliability");
    rejects(mut("aimt_transcription_v1", "aimt_transcription_v2"), "schema mismatch", "schema");
    rejects(mut("{\"schema\":\"aimt_transcription_v1\",", "{"), "missing schema", "missing key");
    rejects(mut("\"tick\":0,\"dur\":120,\"pitch\":36", "\"tick\":-1,\"dur\":120,\"pitch\":36"), "negative tick", "tick");
    rejects(mut("\"tick\":0,\"dur\":120,\"pitch\":36", "\"tick\":4294967296,\"dur\":120,\"pitch\":36"), "tick > u32", "tick");
    rejects(mut("\"tick\":0,\"dur\":120,\"pitch\":36", "\"tick\":99999999999999999999,\"dur\":120,\"pitch\":36"), "tick int64 overflow", "overflow");
    rejects(mut("\"tick\":0,\"dur\":120,\"pitch\":36", "\"tick\":0.0,\"dur\":120,\"pitch\":36"), "float tick", "integer");
    rejects(mut("\"tick\":0,\"dur\":120,\"pitch\":36", "\"tick\":600,\"dur\":120,\"pitch\":36"), "non-monotonic ticks", "non-monotonic");
    rejects(mut("\"tick\":3700,\"dur\":140", "\"tick\":3700,\"dur\":141"), "tick+dur > length", "exceeds");
    rejects(mut("\"tick\":0,\"dur\":120,\"pitch\":36", "\"tick\":0,\"dur\":0,\"pitch\":36"), "dur 0", "dur");
    rejects(mut("\"pitch\":36", "\"pitch\":128"), "pitch 128", "pitch");
    rejects(mut("\"pitch\":36", "\"pitch\":-1"), "pitch -1", "pitch");
    rejects(mut("\"vel\":100,\"conf\"", "\"vel\":0,\"conf\""), "vel 0", "vel");
    rejects(mut("\"vel\":100,\"conf\"", "\"vel\":128,\"conf\""), "vel 128", "vel");
    rejects(mut("\"conf\":0.9}", "\"conf\":1.5}"), "note conf > 1", "conf");
    rejects(mut("\"reliability\":0.9", "\"reliability\":-0.1"), "reliability < 0", "reliability");
    rejects(mut("\"reliability\":0.9", "\"reliability\":1.01"), "reliability > 1", "reliability");
    rejects(mut("\"role\":\"BASS\"", "\"role\":\"GUITAR\""), "unknown role", "unknown track role");
    rejects(mut("\"role\":\"ACC1\"", "\"role\":\"ACC6\""), "ACC6", "unknown track role");
    rejects(mut("\"role\":\"BASS\"", "\"role\":\"bass\""), "lowercase role", "unknown track role");
    rejects(mut("\"section_id\":\"s2\",\"reliability\":0.7", "\"section_id\":\"nope\",\"reliability\":0.7"), "unknown section_id", "section_id");
    rejects(mut("\"role\":\"PERC\"", "\"role\":\"ACC2\""), "duplicate role+section", "duplicate");
    rejects(mut("\"ppqn\":480", "\"ppqn\":95"), "ppqn 95", "ppqn");
    rejects(mut("\"ppqn\":480", "\"ppqn\":1921"), "ppqn 1921", "ppqn");
    rejects(mut("\"ppqn\":480", "\"ppqn\":\"480\""), "ppqn string", "integer");
    rejects(mut("\"ppqn\":480", "\"ppqn\":480.0"), "ppqn float", "integer");
    rejects(mut("120.0", "19.9"), "tempo 19.9", "tempo_bpm");
    rejects(mut("120.0", "300.1"), "tempo 300.1", "tempo_bpm");
    rejects(mut("[4,4]", "[0,4]"), "num 0", "time_sig");
    rejects(mut("[4,4]", "[13,4]"), "num 13", "time_sig");
    rejects(mut("[4,4]", "[4,3]"), "den 3", "time_sig");
    rejects(mut("[4,4]", "[4,16]"), "den 16", "time_sig");
    rejects(mut("[4,4]", "[4]"), "short time_sig", "time_sig");
    rejects(mut("[4,4]", "[4,4,4]"), "long time_sig", "time_sig");
    rejects(mut("\"bars\":2", "\"bars\":0"), "bars 0", "bars");
    rejects(mut("\"bars\":2", "\"bars\":65"), "bars 65", "bars");
    rejects(mut("\"transpose_to_cmajor7\":-2", "\"transpose_to_cmajor7\":12"), "transpose 12", "transpose");
    rejects(mut("\"transpose_to_cmajor7\":-2", "\"transpose_to_cmajor7\":-12"), "transpose -12", "transpose");
    rejects(mut("\"role_guess\":\"main\"", "\"role_guess\":\"verse\""), "role_guess", "role_guess");
    rejects(mut("\"id\":\"s1\"", "\"id\":\"\""), "empty section id", "id");
    rejects(mut("\"id\":\"s2\"", "\"id\":\"s1\""), "duplicate section id", "duplicate section id");
    rejects(mut("\"excluded\":false", "\"excluded\":0"), "bool as int", "boolean");
    rejects(mut("\"method\":\"dsp\"", "\"method\":\"magic\""), "grid method", "method");
    rejects(mut("\"rights_attestation\":\"owner\"", "\"rights_attestation\":\"stolen\""), "rights", "rights");
    rejects(mut("\"s1\",\"start_bar\"", "\"s1\\u0000x\",\"start_bar\""), "NUL escape", "not allowed in aimt_transcription_v1");
    rejects(mut("\"id\":\"s1\",\"start", "\"id\":\"s1\\q\",\"start"), "bad escape");
    rejects(mut("\"flags\":[]", "\"flags\":[1]"), "wrong flags type", "string");
    rejects(mut("{\"tick\":0,\"dur\":480,\"pitch\":60,\"vel\":90}", "{\"tick\":0,\"dur\":480,\"vel\":90}"), "missing pitch", "pitch");
    rejects(mut("\"ppqn\":480}", "\"ppqn\":480,}"), "trailing comma");
    rejects(mut("\"ppqn\":480}", "\"ppqn\":01}"), "leading zero");
    rejects("[]", "array document");
    rejects("{\"schema\":", "truncated");
    rejects(mut("\"chord_label_meta\":[\"Dm7\"]", "\"chord_label_meta\":" + std::string(40, '[') + std::string(40, ']')), "deep nesting 40", "depth");
    rejects(mut("\"chord_label_meta\":[\"Dm7\"]", "\"chord_label_meta\":" + std::string(10000, '[')), "deep nesting 10000", "depth");
    {   // depth exactly at the limit is syntactically fine (rejected later as a wrong type, not by depth)
        auto r = parseAimtTranscriptionV1(mut("\"chord_label_meta\":[\"Dm7\"]", "\"chord_label_meta\":" + std::string(28, '[') + std::string(28, ']')));
        const auto* e = std::get_if<std::string>(&r);
        CHECK(e && e->find("depth") == std::string::npos);
    }
    {   // oversized input
        std::string big = kBase;
        big.append(kMaxJsonBytes, ' ');
        rejects(big, "oversized", "16 MiB");
    }
    {   // too many notes / tracks / sections
        std::string notes;
        for (size_t i = 0; i < kMaxNotesPerTrack + 1; ++i) notes += (i ? "," : "") + std::string("{\"tick\":0,\"dur\":1,\"pitch\":60,\"vel\":1}");
        rejects(mut("\"notes\":[{\"tick\":0,\"dur\":60,\"pitch\":3,\"vel\":90}]", "\"notes\":[" + notes + "]"), "65537 notes", "too many notes");
        std::string tracks;
        for (size_t i = 0; i < kMaxTracks + 1; ++i) tracks += (i ? "," : "") + std::string("{\"role\":\"DRUM\",\"section_id\":\"s1\",\"reliability\":1,\"notes\":[]}");
        rejects(mut("\"tracks\":[", "\"tracks\":[" + tracks + ","), "257 tracks", "too many tracks");
        std::string secs;
        for (size_t i = 0; i < kMaxSections + 1; ++i)
            secs += (i ? "," : "") + std::string("{\"id\":\"x") + std::to_string(i) + "\",\"bars\":1,\"role_guess\":\"main\",\"transpose_to_cmajor7\":0}";
        rejects(mut("\"sections\":[", "\"sections\":[" + secs + ","), "65 sections", "too many sections");
        // Exactly at the cap is accepted.
        std::string ok64;
        for (size_t i = 0; i < kMaxNotesPerTrack; ++i) ok64 += (i ? "," : "") + std::string("{\"tick\":0,\"dur\":1,\"pitch\":60,\"vel\":1}");
        CHECK(std::holds_alternative<AimtTranscription>(parseAimtTranscriptionV1(
            mut("\"notes\":[{\"tick\":0,\"dur\":60,\"pitch\":3,\"vel\":90}]", "\"notes\":[" + ok64 + "]"))));
    }
    {   // byte-flip / truncation fuzz: never crashes (ASan/UBSan lanes), never throws
        Rng r(99);
        size_t accepted = 0;
        for (int it = 0; it < 4000; ++it) {
            std::string s = kBase;
            if (it % 4 == 0) s.resize(r.below(uint32_t(s.size())));
            else for (int k = 0, n = 1 + int(r.below(4)); k < n; ++k) s[r.below(uint32_t(s.size()))] = char(r.below(256));
            const auto p = parseAimtTranscriptionV1(s);
            if (auto* t = std::get_if<AimtTranscription>(&p)) { ++accepted; (void)ingest(*t, 0.5f); }
        }
        std::printf("fuzz: 4000 mutated inputs, %zu accepted\n", accepted);
    }
}

// ── ingester ─────────────────────────────────────────────────────────────
static AimtTranscription parsed(const std::string& j = kBase) {
    auto r = parseAimtTranscriptionV1(j);
    if (auto* t = std::get_if<AimtTranscription>(&r)) return *t;
    std::printf("FAIL fixture parse: %s\n", std::get<std::string>(r).c_str());
    ++g_fail;
    return {};
}

// Max simultaneous sounding count per (channel, pitch); a legal lifecycle never exceeds 1.
static int maxDepthKorg(const korg::Style& st) {
    int worst = 0;
    for (const auto& e : st.elements) {
        std::map<int, int> d;
        for (const auto& ev : e.events) {
            const int key = (ev.status & 0x0F) << 8 | ev.d1;
            if ((ev.status & 0xF0) == 0x90) worst = std::max(worst, ++d[key]);
            else --d[key];
        }
    }
    return worst;
}
static int maxDepthUasf(const ai_arranger::uasf::StyleDefinition& st) {
    int worst = 0;
    for (const auto& sec : st.sections)
        for (const auto& t : sec.tracks) {
            std::map<int, int> d;
            for (const auto& ev : t.events) {
                const int key = ev.channel << 8 | ev.data1;
                if (ev.type == ai_arranger::uasf::MidiEventType::NoteOn) worst = std::max(worst, ++d[key]);
                else --d[key];
            }
        }
    return worst;
}

static void checkStyleInvariants(const IngestResult& r, const AimtTranscription& tr) {
    CHECK(maxDepthKorg(r.korg_style) <= 1 && maxDepthUasf(r.style) <= 1);
    CHECK(r.ok && r.validate_errors.empty());
    CHECK(korg::validate(r.korg_style).empty());
    CHECK(!r.hardware_verified && r.l3_status == "NOT_TESTED");
    CHECK(r.korg_style.ppqn == tr.ppqn);
    for (const auto& e : r.korg_style.elements) {
        std::map<int, std::vector<int>> open;   // (ch<<8|pitch) -> note-on ticks
        for (const auto& ev : e.events) {
            const uint8_t hi = ev.status & 0xF0, ch = ev.status & 0x0F;
            CHECK(ev.tick < e.length);                                           // whole-bar boundary
            CHECK(hi == 0x90 || hi == 0x80);                                      // notes only: no chord/CC/PC events
            CHECK(ev.provenance_bucket == uint8_t(korg::NoteProvenance::Synthesized));
            CHECK(ev.provenance_bucket != uint8_t(korg::NoteProvenance::SourcePreserved));
            if (korg::isChordDriven(ch)) CHECK(ev.d1 > korg::kChordEventNoteMax);   // 0 notes in 0..11, any message
            const int key = ch << 8 | ev.d1;
            if (hi == 0x90) open[key].push_back(int(ev.tick));
            else {
                CHECK(!open[key].empty());
                if (!open[key].empty()) { CHECK(ev.tick > uint32_t(open[key].front())); open[key].erase(open[key].begin()); }
            }
        }
        for (auto& [k, v] : open) CHECK(v.empty());
    }
}

static std::vector<korg::Event> eventsOn(const IngestResult& r, size_t el, uint8_t ch) {
    std::vector<korg::Event> out;
    for (const auto& e : r.korg_style.elements[el].events) if ((e.status & 0x0F) == ch) out.push_back(e);
    return out;
}

static void ingestTests() {
    const AimtTranscription tr = parsed();
    const IngestResult r = ingest(tr, 0.5f);
    checkStyleInvariants(r, tr);
    CHECK(r.korg_style.elements.size() == 2 && r.korg_style.elements[0].marker == "v1cv1" && r.korg_style.elements[1].marker == "f1cv1");
    CHECK(korg::isValidMarker(r.korg_style.elements[0].marker) && korg::isValidMarker(r.korg_style.elements[1].marker));
    CHECK(r.korg_style.elements[0].length == 3840 && r.korg_style.elements[1].length == 1920);
    CHECK(r.korg_style.mpqn == 500000);
    CHECK(r.style.tempo_bpm == 120 && r.style.resolution == 480 && r.style.sections.size() == 2);
    CHECK(r.style.sections[0].type == ai_arranger::uasf::SectionType::Main1 && r.style.sections[1].type == ai_arranger::uasf::SectionType::Fill1);
    CHECK(r.style.sections[0].bars == 2 && r.style.sections[0].beats_per_bar == 4 && r.style.sections[0].beat_note == 4);

    // Reliability gating: ACC1 (0.3 < 0.5) and ACC2 (excluded) are recorded, never silently dropped or invented.
    CHECK(r.excluded_tracks.size() == 2 && r.included_tracks == 3);
    CHECK(r.excluded_tracks[0].role == "ACC1" && r.excluded_tracks[0].reason.find("reliability") != std::string::npos);
    CHECK(r.excluded_tracks[1].role == "ACC2" && r.excluded_tracks[1].reason == "bleed");
    CHECK(eventsOn(r, 0, korg::kAcc1Ch).empty() && eventsOn(r, 1, korg::kAcc1Ch + 1).empty());

    // Transpose -2 on BASS with octave folding to >= 12; DRUM/PERC untouched.
    const auto bass = eventsOn(r, 0, korg::kBassCh);
    std::vector<int> on;
    for (const auto& e : bass) if ((e.status & 0xF0) == 0x90) on.push_back(e.d1);
    CHECK((on == std::vector<int>{38, 19, 12, 12}));   // 40-2, 9-2=7->19, 14-2=12, 2-2=0->12
    const auto drum = eventsOn(r, 0, korg::kDrumCh);
    std::vector<int> don;
    for (const auto& e : drum) if ((e.status & 0xF0) == 0x90) don.push_back(e.d1);
    CHECK((don == std::vector<int>{36, 5, 38}));       // pitch 5 (< 12) kept; 42 at the last tick dropped
    CHECK(r.dropped_notes == 1);
    // Note-off clamp: 3700+140 == length -> off at length-1.
    CHECK(drum.back().tick == 3839 && (drum.back().status & 0xF0) == 0x80);
    const auto perc = eventsOn(r, 1, korg::kPercCh);
    CHECK(perc.size() == 2 && perc[0].d1 == 3 && perc[0].tick == 0 && perc[1].tick == 60);   // 0..11 on PERC is fine
    // Both models agree on note counts.
    size_t un = 0, kn = 0;
    for (const auto& s : r.style.sections) for (const auto& t : s.tracks) un += t.events.size();
    for (const auto& e : r.korg_style.elements) kn += e.events.size();
    CHECK(un == kn && un == 2 * r.emitted_notes);

    // Writes and re-reads as SMF.
    const auto w = korg::write(r.korg_style);
    CHECK(w.ok);
    const auto back = korg::parse(w.bytes);
    CHECK(back.ok && back.style.elements.size() == 2);

    // Independent runs are identical.
    const IngestResult r2 = ingest(parsed(), 0.5f);
    CHECK(korg::write(r2.korg_style).bytes == w.bytes);

    // Threshold behaviour.
    const IngestResult lo = ingest(tr, 0.0f);
    CHECK(lo.ok && lo.excluded_tracks.size() == 1 && lo.included_tracks == 4);
    checkStyleInvariants(lo, tr);
    const IngestResult hi = ingest(tr, 0.85f);
    CHECK(hi.ok && hi.excluded_tracks.size() == 4 && hi.included_tracks == 1);   // only DRUM (0.9) survives
    const IngestResult none = ingest(tr, 1.0f);
    CHECK(!none.ok && none.error.find("no usable notes") != std::string::npos);
    for (float bad : {-0.1f, 1.1f, std::numeric_limits<float>::quiet_NaN()}) CHECK(!ingest(tr, bad).ok);

    // A section kind beyond Korg's element count fails closed (5th main).
    AimtTranscription many = tr;
    many.tracks.clear();
    many.sections.clear();
    for (int i = 0; i < 5; ++i) many.sections.push_back({"m" + std::to_string(i), 0, 1, 0, "main"});
    CHECK(!ingest(many, 0.5f).ok);

    // Randomised property test: every constructed style validates, never a chord event, never a bar crossing.
    Rng rg(2024);
    const char* roles[] = {"DRUM", "PERC", "BASS", "ACC1", "ACC2", "ACC3", "ACC4", "ACC5"};
    int made = 0;
    for (int it = 0; it < 300; ++it) {
        AimtTranscription t;
        t.ppqn = 96 + rg.below(1825);
        t.tempo_bpm = 20 + 280 * (rg.next() * 0.5 + 0.5);
        const uint8_t dens[] = {2, 4, 8};
        t.den = dens[rg.below(3)];
        t.num = uint8_t(1 + rg.below(12));
        if ((uint64_t{t.ppqn} * 4 * t.num) % t.den) continue;   // not a whole-tick bar: the parser's section math would reject nothing, validate would
        const uint32_t nsec = 1 + rg.below(4);
        const char* kinds[] = {"main", "intro", "fill", "ending"};
        for (uint32_t s = 0; s < nsec; ++s)
            t.sections.push_back({"s" + std::to_string(s), 0, 1 + rg.below(4), int8_t(int(rg.below(23)) - 11), kinds[s]});
        for (uint32_t s = 0; s < nsec; ++s)
            for (int ri = 0; ri < 8; ++ri) {
                if (rg.below(3) == 0) continue;
                AimtTrack tk;
                tk.role = roles[ri];
                tk.korg_channel = uint8_t(ri == 0 ? korg::kDrumCh : ri == 1 ? korg::kPercCh : ri == 2 ? korg::kBassCh : korg::kAcc1Ch + (ri - 3));
                tk.section_id = t.sections[s].id;
                tk.reliability = float(rg.next() * 0.5 + 0.5);
                const uint64_t len = sectionLengthTicks(t.sections[s].bars, t.ppqn, t.num, t.den);
                uint32_t tick = 0;
                for (int n = 0; n < 40; ++n) {
                    tick += rg.below(uint32_t(len / 20 + 1));
                    if (tick >= len) break;
                    const uint32_t dur = 1 + rg.below(uint32_t(len - tick));
                    tk.notes.push_back({tick, dur, uint8_t(rg.below(128)), uint8_t(1 + rg.below(127)), 0.5f});
                }
                t.tracks.push_back(std::move(tk));
            }
        const IngestResult pr = ingest(t, 0.25f);
        if (pr.ok) { ++made; checkStyleInvariants(pr, t); }
        else CHECK(pr.error.find("no usable notes") != std::string::npos);
    }
    CHECK(made > 150);
}


static std::string replaceAll(std::string s, const std::string& a, const std::string& b) {
    for (size_t p = 0; (p = s.find(a, p)) != std::string::npos; p += b.size()) s.replace(p, a.size(), b);
    return s;
}

static AimtTranscription oneTrack(const char* role, uint8_t ch, std::vector<AimtNote> notes, int8_t transpose = 0) {
    AimtTranscription t;
    t.ppqn = 480; t.tempo_bpm = 120; t.num = 4; t.den = 4;
    t.sections.push_back({"s1", 0, 1, transpose, "main"});
    AimtTrack tk;
    tk.role = role; tk.korg_channel = ch; tk.section_id = "s1"; tk.reliability = 1.0; tk.notes = std::move(notes);
    t.tracks.push_back(std::move(tk));
    return t;
}

static void round2Tests() {
    // P1-1: reliability stays double; 0.499999999 must not round up to 0.5.
    {
        auto t = oneTrack("DRUM", korg::kDrumCh, {{0, 100, 36, 100, 0}});
        t.tracks[0].reliability = 0.499999999;
        const auto r = ingest(t, 0.5);
        CHECK(!r.ok && r.included_tracks == 0 && r.excluded_tracks.size() == 1);
        auto j = parseAimtTranscriptionV1(mut("\"reliability\":0.9", "\"reliability\":0.499999999"));
        auto* pt = std::get_if<AimtTranscription>(&j);
        CHECK(pt && double(pt->tracks[0].reliability) == 0.499999999);
        if (pt) { pt->tracks.resize(1); const auto r2 = ingest(*pt, 0.5); CHECK(r2.included_tracks == 0 && r2.excluded_tracks.size() == 1); }
        t.tracks[0].reliability = 0.5;
        CHECK(ingest(t, 0.5).ok);
    }
    // P1-2: direct API validates every invariant before any division / conversion.
    {
        const AimtTranscription good = oneTrack("BASS", korg::kBassCh, {{0, 100, 40, 100, 0}, {200, 100, 41, 100, 0}});
        CHECK(ingest(good, 0.5).ok);
        auto bad = [&](const char* name, auto&& f, double minrel = 0.5) {
            AimtTranscription t = good;
            f(t);
            const auto r = ingest(t, minrel);
            if (r.ok || r.error.empty()) { std::printf("FAIL direct API accepted/blank error: %s\n", name); ++g_fail; }
        };
        bad("den 0", [](auto& t) { t.den = 0; });
        bad("den 3", [](auto& t) { t.den = 3; });
        bad("num 0", [](auto& t) { t.num = 0; });
        bad("num 13", [](auto& t) { t.num = 13; });
        bad("ppqn 0", [](auto& t) { t.ppqn = 0; });
        bad("ppqn 95", [](auto& t) { t.ppqn = 95; });
        bad("ppqn 70000", [](auto& t) { t.ppqn = 70000; });
        bad("tempo 0", [](auto& t) { t.tempo_bpm = 0; });
        bad("tempo NaN", [](auto& t) { t.tempo_bpm = std::numeric_limits<double>::quiet_NaN(); });
        bad("tempo inf", [](auto& t) { t.tempo_bpm = std::numeric_limits<double>::infinity(); });
        bad("tempo 301", [](auto& t) { t.tempo_bpm = 301; });
        bad("minrel -1", [](auto&) {}, -1.0);
        bad("minrel 2", [](auto&) {}, 2.0);
        bad("minrel NaN", [](auto&) {}, std::numeric_limits<double>::quiet_NaN());
        bad("empty section id", [](auto& t) { t.sections[0].id = ""; t.tracks[0].section_id = ""; });
        bad("dup section id", [](auto& t) { t.sections.push_back(t.sections[0]); });
        bad("bars 0", [](auto& t) { t.sections[0].bars = 0; });
        bad("bars 65", [](auto& t) { t.sections[0].bars = 65; });
        bad("bars huge", [](auto& t) { t.sections[0].bars = 0xFFFFFFFFu; });
        bad("transpose 12", [](auto& t) { t.sections[0].transpose_to_cmajor7 = 12; });
        bad("transpose -12", [](auto& t) { t.sections[0].transpose_to_cmajor7 = -12; });
        bad("role_guess", [](auto& t) { t.sections[0].role_guess = "verse"; });
        bad("role unknown", [](auto& t) { t.tracks[0].role = "GUITAR"; });
        bad("channel mismatch", [](auto& t) { t.tracks[0].korg_channel = korg::kDrumCh; });
        bad("channel 0", [](auto& t) { t.tracks[0].korg_channel = 0; });
        bad("unknown section ref", [](auto& t) { t.tracks[0].section_id = "zz"; });
        bad("dup (section, role)", [](auto& t) { t.tracks.push_back(t.tracks[0]); });
        bad("reliability NaN", [](auto& t) { t.tracks[0].reliability = std::numeric_limits<double>::quiet_NaN(); });
        bad("reliability 1.5", [](auto& t) { t.tracks[0].reliability = 1.5; });
        bad("reliability -0.1", [](auto& t) { t.tracks[0].reliability = -0.1; });
        bad("dur 0", [](auto& t) { t.tracks[0].notes[0].dur = 0; });
        bad("pitch 200", [](auto& t) { t.tracks[0].notes[0].pitch = 200; });
        bad("vel 0", [](auto& t) { t.tracks[0].notes[0].vel = 0; });
        bad("vel 200", [](auto& t) { t.tracks[0].notes[0].vel = 200; });
        bad("non-monotonic", [](auto& t) { t.tracks[0].notes[0].tick = 500; });
        bad("tick+dur overflow", [](auto& t) { t.tracks[0].notes[1] = {0xFFFFFFF0u, 0x20u, 40, 100, 0}; });
        bad("tick+dur > length", [](auto& t) { t.tracks[0].notes[1].dur = 1800; });
        bad("note conf NaN", [](auto& t) { t.tracks[0].notes[0].conf = std::numeric_limits<float>::quiet_NaN(); });
        bad("no sections", [](auto& t) { t.sections.clear(); t.tracks.clear(); });
        // Exactly at the length is allowed (clamped by ingest).
        AimtTranscription edge = good;
        edge.tracks[0].notes[1].dur = 1920 - 200;
        CHECK(ingest(edge, 0.5).ok);
    }
    // P1-3: overlapping same-channel same-(folded)-pitch notes keep a legal lifecycle in BOTH models.
    {
        // transposed: pitch 0 and 12 both fold to 12
        auto t = oneTrack("BASS", korg::kBassCh, {{0, 100, 0, 100, 0}, {50, 100, 12, 90, 0}});
        const auto r = ingest(t, 0.5);
        CHECK(r.ok);
        checkStyleInvariants(r, t);
        CHECK(maxDepthKorg(r.korg_style) == 1 && maxDepthUasf(r.style) == 1);
        const auto bass = eventsOn(r, 0, korg::kBassCh);
        CHECK(bass.size() == 4 && bass[1].tick == 50 && (bass[1].status & 0xF0) == 0x80 && bass[2].tick == 50 && bass[2].d2 == 90);
        CHECK(r.overlap_trimmed == 1);
        // same tick collision: one note survives
        auto t2 = oneTrack("BASS", korg::kBassCh, {{100, 50, 12, 100, 0}, {100, 80, 0, 70, 0}});
        const auto r2 = ingest(t2, 0.5);
        CHECK(r2.ok && maxDepthKorg(r2.korg_style) == 1 && maxDepthUasf(r2.style) == 1);
        CHECK(eventsOn(r2, 0, korg::kBassCh).size() == 2 && r2.emitted_notes == 1 && r2.overlap_dropped == 1);
        // DRUM, no transposition, same pitch overlapping
        auto t3 = oneTrack("DRUM", korg::kDrumCh, {{0, 200, 36, 100, 0}, {100, 50, 36, 100, 0}, {120, 10, 38, 100, 0}});
        const auto r3 = ingest(t3, 0.5);
        CHECK(r3.ok && maxDepthKorg(r3.korg_style) == 1 && maxDepthUasf(r3.style) == 1 && r3.emitted_notes == 3);
        // note clamped at the bar end followed by nothing: still fine; chained overlaps
        auto t4 = oneTrack("ACC1", korg::kAcc1Ch, {{0, 300, 60, 100, 0}, {10, 300, 60, 100, 0}, {20, 300, 60, 100, 0}});
        const auto r4 = ingest(t4, 0.5);
        CHECK(r4.ok && maxDepthKorg(r4.korg_style) == 1 && maxDepthUasf(r4.style) == 1 && r4.emitted_notes == 3);
    }
    // P2-1: \uXXXX decoding to UTF-8; surrogate pairs; lone surrogates rejected.
    {
        const std::string lit = replaceAll(kBase, "\"s1\"", "\"\xC3\xA9\"");
        const std::string esc = replaceAll(kBase, "\"s1\"", "\"\\u00e9\"");
        const auto a = parseAimtTranscriptionV1(lit), b = parseAimtTranscriptionV1(esc);
        CHECK(std::holds_alternative<AimtTranscription>(a) && std::holds_alternative<AimtTranscription>(b));
        if (auto* tb = std::get_if<AimtTranscription>(&b)) {
            CHECK(tb->sections[0].id == "\xC3\xA9" && tb->tracks[0].section_id == "\xC3\xA9");
            if (auto* ta = std::get_if<AimtTranscription>(&a)) CHECK(ta->sections[0].id == tb->sections[0].id);
        }
        const auto sp = parseAimtTranscriptionV1(replaceAll(kBase, "\"s1\"", "\"\\ud83d\\ude00\""));
        const auto* tsp = std::get_if<AimtTranscription>(&sp);
        CHECK(tsp && tsp->sections[0].id == "\xF0\x9F\x98\x80");
        rejects(replaceAll(kBase, "\"s1\"", "\"\\u0000\""), "NUL in section id and section_id", "not allowed in aimt_transcription_v1");
        rejects(mut("\"stem\":\"My Style\"", "\"stem\":\"My\\u0000Style\""), "NUL in source.stem", "not allowed in aimt_transcription_v1");
        rejects(mut("\"name\":\"aimt-worker\"", "\"name\":\"\\u0000\""), "NUL in producer", "not allowed in aimt_transcription_v1");
        rejects(mut("\"exclude_reason\":\"bleed\"", "\"exclude_reason\":\"b\\u0000\""), "NUL in exclude_reason", "not allowed in aimt_transcription_v1");
        rejects(mut("\"role\":\"BASS\"", "\"role\":\"BASS\\u0000\""), "NUL in role", "not allowed in aimt_transcription_v1");
        // Direct API: embedded NUL in a string field is refused too.
        {
            auto t = oneTrack("BASS", korg::kBassCh, {{0, 100, 40, 100, 0}});
            t.sections[0].id = std::string("s\0x", 3);
            t.tracks[0].section_id = t.sections[0].id;
            CHECK(!ingest(t, 0.5).ok);
            auto u = oneTrack("BASS", korg::kBassCh, {{0, 100, 40, 100, 0}});
            u.source_stem = std::string("a\0b", 3);
            CHECK(!ingest(u, 0.5).ok);
        }
        rejects(replaceAll(kBase, "\"s1\"", "\"\\ud800\""), "lone high surrogate", "surrogate");
        rejects(replaceAll(kBase, "\"s1\"", "\"\\udc00\""), "lone low surrogate", "surrogate");
        rejects(replaceAll(kBase, "\"s1\"", "\"\\ud800\\u0041\""), "high + non-low", "surrogate");
        rejects(replaceAll(kBase, "\"s1\"", "\"\\ud800x\""), "high + raw char", "surrogate");
        rejects(replaceAll(kBase, "\"s1\"", "\"\\u00zz\""), "bad hex");
        rejects(replaceAll(kBase, "\"s1\"", "\"a\xFF\""), "invalid raw UTF-8", "UTF-8");
        rejects(replaceAll(kBase, "\"s1\"", "\"\xC0\x80\""), "overlong UTF-8", "UTF-8");
    }
    // P2-2: strtod ERANGE (underflow and overflow) rejected; true zeros accepted.
    {
        rejects(mut("\"reliability\":0.9", "\"reliability\":1e-9999"), "underflow", "range");
        rejects(mut("\"reliability\":0.9", "\"reliability\":1e9999"), "overflow");
        for (const char* z : {"0", "0.0", "0e0", "-0.0", "0.0e+0"})
            CHECK(std::holds_alternative<AimtTranscription>(parseAimtTranscriptionV1(mut("\"reliability\":0.9", std::string("\"reliability\":") + z))));
    }
}

// ── CLI ──────────────────────────────────────────────────────────────────
static int sh(const std::string& cmd) {
    const int rc = std::system(cmd.c_str());
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
}
static std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

// Runs the CLI with an explicit stdout descriptor and default SIGPIPE (an ignored signal would be inherited
// through exec and hide a death-by-SIGPIPE). Returns the exit code, or 1000+signal if it was killed.
static int runCliFd(const std::string& cli, const std::vector<std::string>& args, int out_fd,
                    const std::function<void()>& during = {}, const std::function<void()>& child_setup = {}) {
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::signal(SIGPIPE, SIG_DFL);
        if (child_setup) child_setup();
        if (out_fd >= 0) ::dup2(out_fd, 1); else ::close(1);
        const int nul = ::open("/dev/null", O_WRONLY);
        if (nul >= 0) ::dup2(nul, 2);
        std::vector<char*> av;
        std::string c = cli;
        av.push_back(c.data());
        std::vector<std::string> a = args;
        for (auto& x : a) av.push_back(x.data());
        av.push_back(nullptr);
        ::execv(cli.c_str(), av.data());
        ::_exit(127);
    }
    if (during) during();
    int st = 0;
    ::waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) ? 1000 + WTERMSIG(st) : -1;
}

static void cliTests(const std::string& cli) {
    const fs::path dir = fs::temp_directory_path() / ("aimt_m2_test_" + std::to_string(::getpid()));
    fs::create_directories(dir);
    auto q = [](const fs::path& p) { return "'" + p.string() + "'"; };
    const fs::path in = dir / "in.json", bad = dir / "bad.json", out = dir / "out.mid", out2 = dir / "out2.mid";
    std::ofstream(in) << kBase;
    std::ofstream(bad) << mut("\"vel\":100,\"conf\"", "\"vel\":0,\"conf\"");
    const std::string c = q(cli);

    CHECK(sh(c + " " + q(in) + " --out-mid " + q(out) + " > " + q(dir / "s1.json")) == 0);
    CHECK(fs::exists(out) && fs::file_size(out) > 30);
    const std::string mid1 = slurp(out);
    CHECK(mid1.compare(0, 4, "MThd") == 0);
    const std::string s1 = slurp(dir / "s1.json");
    CHECK(s1.find("\"ok\":true") != std::string::npos && s1.find("\"validate_errors\":[]") != std::string::npos);
    CHECK(s1.find("\"hardware_verified\":false") != std::string::npos && s1.find("\"l3_status\":\"NOT_TESTED\"") != std::string::npos);
    CHECK(s1.find("\"excluded_tracks\":[{\"role\":\"ACC1\"") != std::string::npos);

    // Independent run: byte-identical summary and MIDI.
    CHECK(sh(c + " " + q(in) + " --out-mid " + q(out2) + " > " + q(dir / "s2.json")) == 0);
    CHECK(slurp(dir / "s2.json") == s1 && slurp(out2) == mid1);

    for (const char* filename : {"out.stg", "out.STG", "out.StG", ".stg",
                                 "z.stg ", "z.stg.", "z.STG .", "z.stg\t"}) {
        const fs::path disguised = dir / filename;
        const fs::path error = dir / "disguise-error.txt";
        const std::string cmd = c + " " + q(in) + " --out-mid " + q(disguised) + " > /dev/null 2> " + q(error);
        CHECK(sh(cmd) != 0);
        CHECK(!fs::exists(disguised));
        CHECK(slurp(error).find("refusing to write MIDI to a .stg") != std::string::npos);
        std::ofstream(disguised) << "existing bytes";
        CHECK(sh(cmd) != 0);
        CHECK(slurp(disguised) == "existing bytes");
        fs::remove(disguised);
    }
    CHECK(!fs::exists(dir / "z.stg"));

    // No clobber: second publish to an existing file fails with exit 2 and leaves it untouched.
    CHECK(sh(c + " " + q(in) + " --out-mid " + q(out) + " > /dev/null 2>&1") == 2);
    CHECK(slurp(out) == mid1);
    // Symlinked output (existing target, and dangling) is refused.
    const fs::path link = dir / "link.mid", dangling = dir / "dangling.mid";
    fs::create_symlink(out, link);
    fs::create_symlink(dir / "does_not_exist.mid", dangling);
    CHECK(sh(c + " " + q(in) + " --out-mid " + q(link) + " > /dev/null 2>&1") == 2);
    CHECK(sh(c + " " + q(in) + " --out-mid " + q(dangling) + " > /dev/null 2>&1") == 2);
    CHECK(!fs::exists(dir / "does_not_exist.mid") && slurp(out) == mid1);
    // No stray temp files left behind.
    for (const auto& e : fs::directory_iterator(dir)) CHECK(e.path().filename().string().rfind(".aimt_tmp_", 0) != 0);

    // Rejections: exit 10, no output file.
    const fs::path out3 = dir / "out3.mid";
    CHECK(sh(c + " " + q(bad) + " --out-mid " + q(out3) + " > " + q(dir / "s3.json")) == 10);
    CHECK(!fs::exists(out3) && slurp(dir / "s3.json").find("\"ok\":false") != std::string::npos);
    CHECK(sh(c + " " + q(in) + " --min-reliability 1 --out-mid " + q(out3) + " > /dev/null") == 10 && !fs::exists(out3));
    // Without --out-mid nothing is written.
    CHECK(sh(c + " " + q(in) + " > /dev/null") == 0);
    // --min-reliability is honoured.
    CHECK(sh(c + " " + q(in) + " --min-reliability 0 > " + q(dir / "s4.json")) == 0);
    CHECK(slurp(dir / "s4.json").find("\"included_tracks\":4") != std::string::npos);

    // CLI / I-O errors: exit 2.
    CHECK(sh(c + " > /dev/null 2>&1") == 2);
    CHECK(sh(c + " " + q(dir / "missing.json") + " > /dev/null 2>&1") == 2);
    CHECK(sh(c + " " + q(dir) + " > /dev/null 2>&1") == 2);   // directory, not a regular file
    CHECK(sh(c + " " + q(in) + " --min-reliability 2 > /dev/null 2>&1") == 2);
    CHECK(sh(c + " " + q(in) + " --min-reliability nan > /dev/null 2>&1") == 2);
    for (const char* bad : {"''", "'1e-9999'", "'-1e-9999'", "abc", "'-0.1'", "'1.1'", "'0.5x'", "' 0.5'", "'0.5 '", "inf", "'1e9999'", "0x1"}) {
        const int rc = sh(c + " " + q(in) + " --min-reliability " + bad + " > " + q(dir / "mr.json") + " 2> /dev/null");
        if (rc != 2 || !slurp(dir / "mr.json").empty()) { std::printf("FAIL --min-reliability %s accepted rc=%d\n", bad, rc); ++g_fail; }
    }
    for (const char* good : {"0", "1", "0.5", "'0.0'", "1.0", "0e0"})
        CHECK(sh(c + " " + q(in) + " --min-reliability " + good + " > /dev/null 2>&1") != 2);
    CHECK(sh(c + " " + q(in) + " --bogus > /dev/null 2>&1") == 2);
    // Unwritable stdout (closed fd): exit 2 and the just-published file is rolled back.
    const fs::path out4 = dir / "out4.mid";
    CHECK(sh(c + " " + q(in) + " --out-mid " + q(out4) + " >&- 2> /dev/null") == 2);
    CHECK(!fs::exists(out4));   // rolled back: a failed summary leaves no newly created file
    for (const auto& e : fs::directory_iterator(dir)) CHECK(e.path().filename().string().rfind(".aimt_tmp_", 0) != 0);
    // P2-4: a failed publication prints NO ok:true on stdout and exits 2.
    const fs::path so = dir / "so.json";
    auto noOk = [&](const char* name, const fs::path& target) {
        const int rc = sh(c + " " + q(in) + " --out-mid " + q(target) + " > " + q(so) + " 2> /dev/null");
        if (rc != 2 || slurp(so).find("\"ok\":true") != std::string::npos) { std::printf("FAIL publish failure case: %s rc=%d\n", name, rc); ++g_fail; }
    };
    noOk("existing file", out);
    noOk("symlink", link);
    noOk("dangling symlink", dangling);
    noOk("missing parent", dir / "no_such_dir" / "x.mid");
    CHECK(slurp(so).empty());
    // P2-3: non-regular input (FIFO, directory) fails cleanly without blocking.
    const fs::path fifo = dir / "fifo.json";
    CHECK(::mkfifo(fifo.c_str(), 0600) == 0);
    CHECK(sh(c + " " + q(fifo) + " > /dev/null 2>&1") == 2);
    CHECK(sh(c + " " + q(dir) + " > /dev/null 2>&1") == 2);
    // Input larger than the 16 MiB cap is refused.
    const fs::path huge = dir / "huge.json";
    { std::ofstream h(huge, std::ios::binary); std::string blk(1 << 20, ' '); for (int i = 0; i < 17; ++i) h << blk; }
    CHECK(sh(c + " " + q(huge) + " > /dev/null 2>&1") == 2);
    // Round 6: a write failure (RLIMIT_FSIZE) must never leave out_path or a staging dir behind, and a retry succeeds.
    {
        const fs::path o = dir / "fsize.mid", so6 = dir / "so6.json";
        CHECK(mid1.size() > 128);
        const int sfd = ::open(so6.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        const int rc = runCliFd(cli, {in.string(), "--out-mid", o.string()}, sfd, {}, [] {
            ::signal(SIGXFSZ, SIG_IGN);
            const rlimit rl{128, 128};
            ::setrlimit(RLIMIT_FSIZE, &rl);
        });
        ::close(sfd);
        CHECK(rc == 2);
        CHECK(!fs::exists(o) && slurp(so6).find("\"ok\":true") == std::string::npos);
        for (const auto& e : fs::directory_iterator(dir)) {
            const std::string n = e.path().filename().string();
            CHECK(n.rfind(".aimt_stage_", 0) != 0 && n.rfind(".aimt_tmp_", 0) != 0);
        }
        CHECK(sh(c + " " + q(in) + " --out-mid " + q(o) + " > /dev/null 2>&1") == 0);
        CHECK(fs::exists(o) && slurp(o) == mid1);
        for (const auto& e : fs::directory_iterator(dir)) CHECK(e.path().filename().string().rfind(".aimt_stage_", 0) != 0);
    }
    // Round 5: stdout may be a character device such as /dev/null (macOS poll() reports POLLHUP/POLLNVAL there);
    // the file is created directly with O_EXCL: no temp file, ever.
    {
        const fs::path o = dir / "devnull.mid";
        CHECK(sh(c + " " + q(in) + " --out-mid " + q(o) + " > /dev/null 2>&1") == 0);
        CHECK(fs::exists(o) && slurp(o).compare(0, 4, "MThd") == 0 && slurp(o) == mid1);
        for (const auto& e : fs::directory_iterator(dir)) CHECK(e.path().filename().string().rfind(".aimt_tmp_", 0) != 0);
    }
    // Round 4: stdout health is checked BEFORE publishing; a dead stdout never leaves a file and never kills us.
    {
        const fs::path o1 = dir / "pipe_closed.mid", o2 = dir / "ro_stdout.mid", o3 = dir / "repl.mid";
        int pp[2];
        CHECK(::pipe(pp) == 0);
        ::close(pp[0]);   // reader already gone
        CHECK(runCliFd(cli, {in.string(), "--out-mid", o1.string()}, pp[1]) == 2);   // exit 2, not SIGPIPE (1013)
        ::close(pp[1]);
        CHECK(!fs::exists(o1));
        const int ro = ::open("/dev/null", O_RDONLY);
        CHECK(runCliFd(cli, {in.string(), "--out-mid", o2.string()}, ro) == 2);
        ::close(ro);
        CHECK(!fs::exists(o2));
        for (const auto& e : fs::directory_iterator(dir)) CHECK(e.path().filename().string().rfind(".aimt_tmp_", 0) != 0);

        // Codex scenario: stdout pipe is full, so the summary flush blocks after publication. The output name is then
        // renamed aside and replaced by someone else; when the reader goes away the CLI must exit 2 and must NOT
        // delete the replacement.
        int fp[2];
        CHECK(::pipe(fp) == 0);
        ::fcntl(fp[0], F_SETFD, FD_CLOEXEC);   // the child must not keep its own copy of the read end alive
        ::fcntl(fp[1], F_SETFD, FD_CLOEXEC);
        ::fcntl(fp[1], F_SETFL, ::fcntl(fp[1], F_GETFL) | O_NONBLOCK);
        const std::string junk(4096, 'x');
        while (::write(fp[1], junk.data(), junk.size()) > 0) {}
        ::fcntl(fp[1], F_SETFL, ::fcntl(fp[1], F_GETFL) & ~O_NONBLOCK);
        const fs::path aside = dir / "repl.aside";
        bool appeared = false;
        const int rc = runCliFd(cli, {in.string(), "--out-mid", o3.string()}, fp[1], [&] {
            ::close(fp[1]);
            for (int i = 0; i < 1000 && !(appeared = fs::exists(o3)); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            fs::rename(o3, aside);
            std::ofstream(o3) << "REPLACEMENT";
            ::close(fp[0]);   // reader closes: the blocked flush fails with EPIPE
        });
        CHECK(appeared && rc == 2);
        CHECK(fs::exists(o3) && slurp(o3) == "REPLACEMENT");
        CHECK(fs::exists(aside) && slurp(aside).compare(0, 4, "MThd") == 0);
    }
    fs::remove_all(dir);
}

int main(int argc, char** argv) {
    beatTests();
    parserTests();
    ingestTests();
    round2Tests();
    if (argc > 1) cliTests(argv[1]);
    else { std::printf("FAIL missing CLI path argument\n"); ++g_fail; }
    std::printf(g_fail ? "FAILED: %d\n" : "ALL PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
