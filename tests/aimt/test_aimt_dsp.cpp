// AIMT-M1 tests. Every audio fixture is SYNTHETIC_AUDIO generated in memory; nothing is committed.
// Results here say nothing about real audio (PUBLIC_LICENSED_AUDIO / OWNER_REAL_AUDIO: NOT_MEASURED).
#include <sys/wait.h>
#include <unistd.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "dsp/audio_analyzer.h"
#include "dsp/report_json.h"
#include "dsp/wav_reader.h"

using namespace ai_arranger::aimt::dsp;
namespace fs = std::filesystem;

static int g_fail = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } \
    } while (0)

constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kSr = 44100;
using Sig = std::vector<float>;

// ── synthetic generators (deterministic) ────────────────────────────────
struct Rng {
    uint64_t s = 0x9E3779B97F4A7C15ull;
    double next() {  // uniform [-1,1)
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        return double(s >> 11) / double(1ull << 52) - 1.0;
    }
};
static Sig zeros(double sec) { return Sig(size_t(sec * kSr), 0.f); }
static void fade(Sig& x, double ms = 20) {  // raised-cosine in/out so the loop wraps at 0
    const size_t n = std::min(x.size() / 2, size_t(ms * 1e-3 * kSr));
    for (size_t i = 0; i < n; ++i) {
        const float g = float(0.5 - 0.5 * std::cos(kPi * double(i) / double(n)));
        x[i] *= g;
        x[x.size() - 1 - i] *= g;
    }
}
static void addTone(Sig& x, double f, double amp, double attack_s, double tau_s, double start_s = 0) {
    for (size_t i = size_t(start_s * kSr); i < x.size(); ++i) {
        const double t = double(i) / kSr - start_s;
        double env = (attack_s > 0 ? std::min(1.0, t / attack_s) : 1.0) * (tau_s > 0 ? std::exp(-t / tau_s) : 1.0);
        double v = 0;
        for (int h = 1; h <= 6; ++h)  // few harmonics, 1/h rolloff (deterministic additive voice)
            if (f * h < kSr / 2.0) v += std::sin(2 * kPi * f * h * t) / h;
        x[i] += float(amp * env * v);
    }
}
static Sig pluck() { Sig x = zeros(2.0); addTone(x, 196.0, 0.4, 0.001, 0.35); fade(x); return x; }
static Sig pianoChord() {
    Sig x = zeros(2.5);
    for (double f : {261.63, 329.63, 392.0}) addTone(x, f, 0.2, 0.002, 0.8);
    fade(x); return x;
}
static Sig drumLoop() {
    Sig x = zeros(2.0);
    Rng r;
    for (int beat = 0; beat < 4; ++beat) {
        const size_t o = size_t(beat * 0.5 * kSr);
        for (size_t i = 0; o + i < x.size() && i < size_t(0.3 * kSr); ++i) {
            const double t = double(i) / kSr;
            if (beat % 2 == 0)  // kick: pitch-dropping sine
                x[o + i] += float(0.3 * std::exp(-t / 0.08) * std::sin(2 * kPi * (50 + 90 * std::exp(-t / 0.02)) * t));
            else                // snare: noise burst
                x[o + i] += float(0.5 * std::exp(-t / 0.06) * r.next());
        }
        for (size_t i = 0; o + size_t(0.25 * kSr) + i < x.size() && i < size_t(0.03 * kSr); ++i)  // hat
            x[o + size_t(0.25 * kSr) + i] += float(0.15 * std::exp(-double(i) / kSr / 0.008) * r.next());
    }
    fade(x); return x;
}
static Sig pad() { Sig x = zeros(3.0); for (double f : {220.0, 277.18, 329.63}) addTone(x, f, 0.15, 0.35, 0); fade(x, 400); return x; }
static Sig bassMid() {
    Sig x = zeros(2.0);
    addTone(x, 82.4, 0.1, 0.01, 0.0);
    for (double f : {440.0, 660.0, 880.0}) addTone(x, f, 0.06, 0.01, 0.0);
    fade(x, 50); return x;
}
static Sig hardClip() { Sig x = pluck(); for (auto& v : x) v = std::max(-1.f, std::min(1.f, v * 8.f)); return x; }
static Sig loopClick() {  // sustained tone cut at high phase, started at 0: wrap step is large
    Sig x = zeros(1.5);
    for (size_t i = 0; i < x.size(); ++i) x[i] = float(0.5 * std::sin(2 * kPi * 100.0 * double(i) / kSr + 0.0));
    size_t n = x.size();  // trim so the last sample is near the sine's positive peak
    while (n > 1 && std::sin(2 * kPi * 100.0 * double(n - 1) / kSr) < 0.98) --n;
    x.resize(n);
    return x;
}
static Sig mud() {
    Sig x = zeros(2.0);
    for (size_t i = 0; i < x.size(); ++i) {  // pure sines inside 60-180 Hz plus a faint 1 kHz
        const double t = double(i) / kSr;
        x[i] = float(0.15 * (std::sin(2 * kPi * 70 * t) + std::sin(2 * kPi * 100 * t) + std::sin(2 * kPi * 130 * t) +
                             std::sin(2 * kPi * 160 * t)) + 0.01 * std::sin(2 * kPi * 1000 * t));
    }
    fade(x, 50); return x;
}
static Sig noisyPluck() {
    Sig x = pluck(); Rng r;
    for (auto& v : x) v += float(0.25 * r.next());  // broadband floor ~ -17 dBFS
    return x;
}
static Sig dcOnly() { return Sig(size_t(1.0 * kSr), 0.3f); }
static Sig tooShort() { Sig x = zeros(0.05); addTone(x, 196.0, 0.4, 0.001, 0.02); fade(x, 5); return x; }

static WavAudio mk(const Sig& m) { WavAudio a; finalizeAudio(a, kSr, m, nullptr); return a; }

// ── WAV byte builders ────────────────────────────────────────────────────
static void p16(std::vector<uint8_t>& b, uint32_t v) { b.push_back(v & 255); b.push_back((v >> 8) & 255); }
static void p32(std::vector<uint8_t>& b, uint32_t v) { p16(b, v & 0xFFFF); p16(b, v >> 16); }
static std::vector<uint8_t> wavBytes(uint16_t tag, uint16_t ch, uint32_t rate, uint16_t bits,
                                     const std::vector<uint8_t>& data, int64_t claimed = -1) {
    std::vector<uint8_t> b = {'R', 'I', 'F', 'F'};
    p32(b, uint32_t(36 + data.size()));
    for (char c : std::string("WAVEfmt ")) b.push_back(uint8_t(c));
    p32(b, 16); p16(b, tag); p16(b, ch); p32(b, rate);
    p32(b, rate * ch * (bits / 8)); p16(b, uint16_t(ch * (bits / 8))); p16(b, bits);
    for (char c : std::string("data")) b.push_back(uint8_t(c));
    p32(b, claimed < 0 ? uint32_t(data.size()) : uint32_t(claimed));
    b.insert(b.end(), data.begin(), data.end());
    return b;
}
static std::vector<uint8_t> pcm16(const Sig& m, uint32_t rate = kSr) {
    std::vector<uint8_t> d;
    for (float v : m) p16(d, uint16_t(int16_t(std::lrintf(std::max(-1.f, std::min(1.f, v)) * 32767.f))));
    return wavBytes(1, 1, rate, 16, d);
}
static bool rejects(const std::vector<uint8_t>& b) {
    WavAudio a; std::string e;
    const bool ok = readWavBytes(b.data(), b.size(), a, e);
    return !ok && !e.empty();
}

static std::string json(const Sig& m) { return reportToJson(analyze(mk(m))); }
static bool finiteAll(const AudioQualityReport& r) {
    for (double v : {r.duration_s, r.peak_abs, r.rms_dbfs, r.dc_offset, r.snr_db, r.clipped_ratio,
                     r.loop_boundary_step, r.loop_wrap_jump, r.attack_ms, r.decay_ms, r.sustain_ratio,
                     r.low_mud_ratio, r.sub_bass_ratio, r.mid_clarity_ratio, r.spectral_centroid_hz,
                     r.spectral_flatness, r.zero_crossing_rate})
        if (!std::isfinite(v)) return false;
    for (double v : r.mfcc_mean) if (!std::isfinite(v)) return false;
    return true;
}

struct Case { const char* name; Sig sig; uint32_t expect; };  // expect==0: clean control

static int runCliRedir(const std::string& cli, const std::string& args, const std::string& redir) {
    const int rc = std::system((cli + " " + args + " " + redir).c_str());
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
}
static int runCli(const std::string& cli, const std::string& args) {
    return runCliRedir(cli, args, ">/dev/null 2>&1");
}

static const uint8_t kGuidPcm[16] = {1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71};
static const uint8_t kGuidFloat[16] = {3, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71};
// WAVE_FORMAT_EXTENSIBLE with a 40-byte fmt chunk; the extension fields are caller-controlled.
static std::vector<uint8_t> extWav(const uint8_t* guid, uint16_t bits, uint16_t cb, uint16_t valid,
                                   const std::vector<uint8_t>& data, uint16_t ch = 1) {
    std::vector<uint8_t> b = {'R', 'I', 'F', 'F'};
    p32(b, uint32_t(4 + 8 + 40 + 8 + data.size()));
    for (char c : std::string("WAVEfmt ")) b.push_back(uint8_t(c));
    p32(b, 40); p16(b, 0xFFFE); p16(b, ch); p32(b, kSr);
    p32(b, kSr * ch * (bits / 8)); p16(b, uint16_t(ch * (bits / 8))); p16(b, bits);
    p16(b, cb); p16(b, valid); p32(b, 0);
    b.insert(b.end(), guid, guid + 16);
    for (char c : std::string("data")) b.push_back(uint8_t(c));
    p32(b, uint32_t(data.size()));
    b.insert(b.end(), data.begin(), data.end());
    return b;
}

int main(int argc, char** argv) {
    // 1. Defect recall / FPR on labelled synthetic pairs.
    std::vector<Case> cases = {
        {"clean_pluck", pluck(), 0}, {"clean_piano_chord", pianoChord(), 0},
        {"clean_drum_loop", drumLoop(), 0}, {"clean_pad", pad(), 0}, {"clean_bass_mid", bassMid(), 0},
        {"defect_clipping", hardClip(), kClipping}, {"defect_loop_click", loopClick(), kLoopWrapClick},
        {"defect_mud", mud(), kLowMudMasking}, {"defect_low_snr", noisyPluck(), kLowSnr},
        {"defect_silent", zeros(1.0), kSilentOrDc}, {"defect_dc_only", dcOnly(), kSilentOrDc},
        {"defect_too_short", tooShort(), kTooShort},
    };
    int defects = 0, hit = 0, cleans = 0, fp = 0;
    for (const auto& c : cases) {
        const AudioQualityReport r = analyze(mk(c.sig));
        CHECK(finiteAll(r));
        if (c.expect) {
            ++defects;
            const bool ok = (r.flags & c.expect) == c.expect;
            hit += ok;
            if (!ok) std::printf("MISS %s flags=%x snr=%.1f mud=%.2f wrap=%.1f/%.3f clip=%.4f/%llu\n", c.name, r.flags,
                                 r.snr_db, r.low_mud_ratio, r.loop_wrap_jump, r.loop_boundary_step,
                                 r.clipped_ratio, (unsigned long long)r.max_clipped_run);
            const bool hard = (c.expect & kHardRejectMask) != 0;
            CHECK(r.hard_reject == (hard || (r.flags & kHardRejectMask) != 0));
        } else {
            ++cleans;
            const bool bad = r.flags != 0 || r.hard_reject;
            fp += bad;
            if (bad) std::printf("FALSE-POSITIVE %s flags=%x snr=%.1f mud=%.2f wrap=%.1f/%.3f\n", c.name, r.flags,
                                 r.snr_db, r.low_mud_ratio, r.loop_wrap_jump, r.loop_boundary_step);
        }
    }
    const double recall = double(hit) / defects, fpr = double(fp) / cleans;
    std::printf("SYNTHETIC_AUDIO defect recall %d/%d = %.3f, FPR %d/%d = %.3f (n=%zu pairs; synthetic only)\n",
                hit, defects, recall, fp, cleans, fpr, cases.size());
    CHECK(cases.size() >= 12);
    CHECK(recall >= 0.95);
    CHECK(fpr <= 0.05);

    // 2. Envelope separation: pluck (<=25 ms attack) vs slow pad (>=100 ms).
    const AudioQualityReport rp = analyze(mk(pluck())), rd = analyze(mk(pad()));
    CHECK(rp.attack_ms <= 25.0);
    CHECK(rd.attack_ms >= 100.0);
    CHECK(rd.sustain_ratio > rp.sustain_ratio);
    CHECK(rd.sustain_ratio > 0.6);

    // 3. Stereo: clipping on one channel must not hide in the mix; mix is (L+R)/2.
    {
        Sig l = pluck(), r(l.size(), 0.f);
        for (size_t i = 0; i < 2000; ++i) l[10000 + i] = 1.0f;
        WavAudio a; finalizeAudio(a, kSr, l, &r);
        CHECK(a.channels == 2 && a.channel_peak[0] == 1.0f && a.channel_peak[1] == 0.f);
        CHECK(a.mono[10100] == 0.5f);
        CHECK(analyze(a).flags & kClipping);
    }

    // 4. Determinism and formats: identical JSON, reader round-trips every supported encoding.
    {
        const Sig s = pianoChord();
        // Two independent executions: freshly generated buffers, fresh analyzer calls.
        // Scope: byte-identical across repeated runs on the same build/platform. Cross-platform
        // libm rounding of sin/cos/exp/log is NOT claimed to be identical.
        CHECK(json(pianoChord()) == json(pianoChord()));
        CHECK(json(drumLoop()) == json(drumLoop()));
        WavAudio a; std::string e;
        const auto b = pcm16(s);
        CHECK(readWavBytes(b.data(), b.size(), a, e));
        CHECK(a.mono.size() == s.size() && a.sample_rate == kSr && a.channels == 1);
        CHECK(std::fabs(a.mono[5000] - s[5000]) < 1e-4);
        // 24-bit, 32-bit int, float32 stereo
        std::vector<uint8_t> d24, d32, df;
        for (int i = 0; i < 100; ++i) {
            const int32_t v24 = (i - 50) * 1000;
            d24.push_back(uint8_t(v24)); d24.push_back(uint8_t(v24 >> 8)); d24.push_back(uint8_t(v24 >> 16));
            p32(d32, uint32_t(int32_t(i - 50) * 1000000));
            for (float f : {0.25f, -0.75f}) { uint32_t u; std::memcpy(&u, &f, 4); p32(df, u); }
        }
        CHECK(readWavBytes(wavBytes(1, 1, kSr, 24, d24).data(), 44 + d24.size(), a, e) && a.mono[75] == 25000.f / 8388608.f);
        { auto w = wavBytes(1, 1, kSr, 32, d32); CHECK(readWavBytes(w.data(), w.size(), a, e) && a.mono.size() == 100); }
        { auto w = wavBytes(3, 2, kSr, 32, df); CHECK(readWavBytes(w.data(), w.size(), a, e) && a.channels == 2 && a.mono[0] == -0.25f); }
    }

    // 5. Hostile / malformed WAVs: every one is rejected with a message, none crash.
    {
        CHECK(rejects({}));
        CHECK(rejects({'R', 'I', 'F', 'F', 0, 0, 0, 0}));
        const std::vector<uint8_t> riff_fake = {'R', 'I', 'F', 'X', 0, 0, 0, 0, 'W', 'A', 'V', 'E'};
        CHECK(rejects(riff_fake));
        auto good = pcm16(Sig(4410, 0.1f));
        CHECK(!rejects(good));
        CHECK(rejects(std::vector<uint8_t>(good.begin(), good.begin() + 30)));          // truncated header
        { auto b = good; b.resize(b.size() - 3); CHECK(rejects(b)); }                    // truncated data
        { auto b = good; b[16] = b[17] = b[18] = b[19] = 0xFF; CHECK(rejects(b)); }       // fmt size 0xFFFFFFFF
        { auto b = good; for (int i = 40; i < 44; ++i) b[size_t(i)] = 0xFF; CHECK(rejects(b)); }  // data size 0xFFFFFFFF
        CHECK(rejects(wavBytes(1, 1, kSr, 16, std::vector<uint8_t>(40, 0), 1 << 30)));    // 1 GB claim on ~100-byte file
        CHECK(rejects(wavBytes(1, 1, kSr, 16, {})));                                       // zero frames
        CHECK(rejects(wavBytes(1, 1, kSr, 16, std::vector<uint8_t>(3, 0))));               // partial frame
        for (uint32_t bad : {0u, 1u, 3999u, 192001u, 999999u}) CHECK(rejects(wavBytes(1, 1, bad, 16, std::vector<uint8_t>(400, 0))));
        for (uint16_t ch : {0, 3, 99}) CHECK(rejects(wavBytes(1, ch, kSr, 16, std::vector<uint8_t>(400, 0))));
        CHECK(rejects(wavBytes(0x55, 1, kSr, 16, std::vector<uint8_t>(400, 0))));          // MP3 tag
        CHECK(rejects(wavBytes(1, 1, kSr, 8, std::vector<uint8_t>(400, 0))));              // 8-bit
        CHECK(rejects(wavBytes(3, 1, kSr, 16, std::vector<uint8_t>(400, 0))));             // float16
        for (uint32_t bits : {0x7FC00000u, 0x7F800000u, 0xFF800000u}) {                    // NaN, +Inf, -Inf
            std::vector<uint8_t> d; p32(d, 0); p32(d, bits); p32(d, 0);
            CHECK(rejects(wavBytes(3, 1, kSr, 32, d)));
        }
        CHECK(rejects(wavBytes(1, 1, 4000, 16, std::vector<uint8_t>(size_t(4000 * 601 * 2), 0))));  // > 600 s
        CHECK(rejects(std::vector<uint8_t>(kMaxWavFileBytes + 1, 0)));                     // > 64 MiB
        // Unreadable path.
        WavAudio a; std::string e;
        CHECK(!readWavFile("aimt_does_not_exist.wav", a, e) && !e.empty());
    }

    // 6. JSON escaping and finiteness of the serialized report.
    {
        CHECK(jsonEscape("a\"b\\c\n\x01") == "a\\\"b\\\\c\\n\\u0001");
        for (const Sig& s : {zeros(1.0), dcOnly(), tooShort(), Sig(1, 0.5f), Sig(50, 1.f)}) {
            const std::string j = json(s);
            CHECK(j.find("nan") == std::string::npos && j.find("inf") == std::string::npos);
            CHECK(finiteAll(analyze(mk(s))));
        }
        const std::string j = json(pluck());
        CHECK(j.find("\"schema\": \"aimt_audio_quality_v1\"") != std::string::npos);
        CHECK(j.find("\"corpus_warning\": \"SYNTHETIC_THRESHOLDS_NOT_REAL_AUDIO_CALIBRATED\"") != std::string::npos);
        CHECK(j.find("\"hardware_verified\": false") != std::string::npos);
        CHECK(j.find("\"l3_status\": \"NOT_TESTED\"") != std::string::npos);
    }

    // 7. No-clobber output, and the CLI (exit codes, atomic write, identical bytes).
    {
        const fs::path dir = fs::temp_directory_path() / ("aimt_test_" + std::to_string(::getpid()));
        fs::create_directories(dir);
        const std::string out = (dir / "o.json").string();
        std::string e;
        CHECK(writeFileNoClobber(out, "one", e));
        CHECK(!writeFileNoClobber(out, "two", e));
        { std::ifstream f(out); std::string c; std::getline(f, c); CHECK(c == "one"); }
        CHECK(!writeFileNoClobber((dir / "missing_dir" / "x.json").string(), "x", e));
        size_t strays = 0;
        for (auto& de : fs::directory_iterator(dir)) strays += de.path().filename() != "o.json";
        CHECK(strays == 0);

        if (argc > 1) {
            const std::string cli = "'" + std::string(argv[1]) + "'";
            auto wr = [&](const char* n, const std::vector<uint8_t>& b) {
                const std::string p = (dir / n).string();
                std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
                return "'" + p + "'";
            };
            const auto okw = wr("ok.wav", pcm16(pianoChord()));
            const auto badw = wr("clip.wav", pcm16(hardClip()));
            const auto junk = wr("junk.wav", {'n', 'o', 'p', 'e'});
            CHECK(runCli(cli, okw) == 0);
            CHECK(runCli(cli, badw) == 10);
            CHECK(runCli(cli, junk) == 2);
            CHECK(runCli(cli, "") == 2);
            CHECK(runCli(cli, okw + " --out") == 2);
            CHECK(runCli(cli, "'" + (dir / "absent.wav").string() + "'") == 2);
            const std::string o1 = "'" + (dir / "r.json").string() + "'";
            CHECK(runCli(cli, okw + " --out " + o1) == 0);
            CHECK(runCli(cli, okw + " --out " + o1) == 2);   // no clobber
            CHECK(runCli(cli, badw + " --out '" + (dir / "r2.json").string() + "'") == 10);
            std::ifstream f((dir / "r.json").string());
            const std::string got((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            WavAudio a;
            const auto bytes = pcm16(pianoChord());
            CHECK(readWavBytes(bytes.data(), bytes.size(), a, e));
            CHECK(got == reportToJson(analyze(a)));
        } else {
            std::printf("NOTE: CLI path not given; CLI subtests skipped\n");
        }
        fs::remove_all(dir);
    }

    // 8. Round-2 regressions (independent audit findings).
    {
        WavAudio a; std::string e;
        const auto good = pcm16(Sig(4410, 0.1f));
        // P1-1: the declared RIFF container bounds all chunk parsing.
        { auto b = good; b[4] = 4; b[5] = b[6] = b[7] = 0; CHECK(rejects(b)); }            // riff size 4, chunks beyond
        { auto b = good; b[4] = b[5] = b[6] = b[7] = 0xFF; CHECK(rejects(b)); }            // riff size > file
        { auto b = good; b[4] = 0; b[5] = b[6] = b[7] = 0; CHECK(rejects(b)); }            // riff size < 4
        { auto b = good; const uint32_t rs = 4 + 8 + 16; b[4] = rs & 255; b[5] = b[6] = b[7] = 0; CHECK(rejects(b)); }  // data beyond container
        { auto b = good; b.insert(b.end(), {'J', 'U', 'N', 'K', 0xFF, 0xFF, 0xFF, 0xFF}); CHECK(!rejects(b)); }       // trailing bytes outside the container are ignored

        // P1-2: strict WAVE_FORMAT_EXTENSIBLE.
        std::vector<uint8_t> d16, df;
        for (int i = 0; i < 100; ++i) { p16(d16, uint16_t(i * 100)); const float f = 0.1f; uint32_t u; std::memcpy(&u, &f, 4); p32(df, u); }
        { auto w = extWav(kGuidPcm, 16, 22, 16, d16); CHECK(readWavBytes(w.data(), w.size(), a, e) && a.mono.size() == 100); }
        { auto w = extWav(kGuidFloat, 32, 22, 32, df); CHECK(readWavBytes(w.data(), w.size(), a, e) && a.mono.size() == 100); }
        { uint8_t g[16]; std::memcpy(g, kGuidPcm, 16); g[15] = 0x70; CHECK(rejects(extWav(g, 16, 22, 16, d16))); }          // bogus trailing GUID bytes
        { uint8_t g[16] = {1, 0}; CHECK(rejects(extWav(g, 16, 22, 16, d16))); }                                         // only the 2-byte prefix
        { uint8_t g[16] = {3, 0}; CHECK(rejects(extWav(g, 32, 22, 32, df))); }
        { uint8_t g[16]; std::memcpy(g, kGuidPcm, 16); g[2] = 1; CHECK(rejects(extWav(g, 16, 22, 16, d16))); }            // non-zero middle byte
        CHECK(rejects(extWav(kGuidPcm, 16, 65535, 16, d16)));                                                           // cbSize beyond the 40-byte chunk
        CHECK(rejects(extWav(kGuidFloat, 32, 23, 32, df)));                                                             // cbSize 23 > 40-18
        CHECK(rejects(extWav(kGuidPcm, 16, 21, 16, d16)));                                                              // cbSize < 22
        CHECK(rejects(extWav(kGuidPcm, 16, 22, 12, d16)));                                                              // wValidBits != bits
        CHECK(rejects(extWav(kGuidFloat, 32, 22, 24, df)));
        CHECK(rejects(extWav(kGuidFloat, 16, 22, 16, d16)));                                                            // float must be 32-bit
        { auto w = extWav(kGuidPcm, 16, 22, 16, d16); w[16] = 24; w[17] = 0; CHECK(rejects(w)); }                       // fmt chunk shorter than 40

        // P1-3: stereo float overflow and absurd magnitudes are rejected, never turned into Inf.
        auto stereoF = [&](float l, float r) {
            std::vector<uint8_t> d;
            for (int i = 0; i < 800; ++i) for (float f : {l, r}) { uint32_t u; std::memcpy(&u, &f, 4); p32(d, u); }
            return wavBytes(3, 2, kSr, 32, d);
        };
        CHECK(rejects(stereoF(3.4e38f, 3.4e38f)));
        CHECK(rejects(stereoF(3.4e38f, -3.4e38f)));
        CHECK(rejects(stereoF(2e6f, 0.f)));
        { auto w = stereoF(1000.f, 1000.f); CHECK(readWavBytes(w.data(), w.size(), a, e)); CHECK(finiteAll(analyze(a))); }

        // P1-4: energy only in the final <1024 samples must reach the spectral metrics.
        {
            Sig x(2048 + 500, 0.f);
            for (size_t i = 2048; i < x.size(); ++i) x[i] = float(0.5 * std::sin(2 * kPi * 1000.0 * double(i) / kSr));
            const AudioQualityReport r = analyze(mk(x));
            CHECK(r.spectral_centroid_hz > 700.0 && r.spectral_centroid_hz < 1400.0);
            Sig y(2048 + 1023, 0.f);
            for (size_t i = 2048; i < y.size(); ++i) y[i] = float(0.5 * std::sin(2 * kPi * 100.0 * double(i) / kSr));
            CHECK(analyze(mk(y)).low_mud_ratio > 0.5);
            Sig z(2048, 0.f);  // exact multiple: no phantom frame needed, still analyzes
            for (size_t i = 0; i < z.size(); ++i) z[i] = float(0.5 * std::sin(2 * kPi * 1000.0 * double(i) / kSr));
            CHECK(analyze(mk(z)).spectral_centroid_hz > 700.0);
        }
    }

    // 9. CLI: stdout failures and independent-process determinism.
    if (argc > 1) {
        const fs::path dir = fs::temp_directory_path() / ("aimt_test2_" + std::to_string(::getpid()));
        fs::create_directories(dir);
        const std::string cli = "'" + std::string(argv[1]) + "'";
        const std::string wav = (dir / "ok.wav").string();
        const auto bytes = pcm16(pianoChord());
        std::ofstream(wav, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
        const std::string in = "'" + wav + "'";
        CHECK(runCliRedir(cli, in, ">&- 2>/dev/null") == 2);           // stdout closed => I/O error, never 0/10
        const auto clipb = pcm16(hardClip());
        const std::string clipw = (dir / "clip.wav").string();
        std::ofstream(clipw, std::ios::binary).write(reinterpret_cast<const char*>(clipb.data()), std::streamsize(clipb.size()));
        CHECK(runCliRedir(cli, "'" + clipw + "'", ">&- 2>/dev/null") == 2);
        if (fs::exists("/dev/full")) CHECK(runCliRedir(cli, in, ">/dev/full 2>/dev/null") == 2);
        const std::string o1 = (dir / "run1.txt").string(), o2 = (dir / "run2.txt").string();
        CHECK(runCliRedir(cli, in, "> '" + o1 + "' 2>/dev/null") == 0);
        CHECK(runCliRedir(cli, in, "> '" + o2 + "' 2>/dev/null") == 0);
        auto slurp = [](const std::string& p) { std::ifstream f(p, std::ios::binary); return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()); };
        CHECK(!slurp(o1).empty() && slurp(o1) == slurp(o2));
        WavAudio a; std::string e;
        CHECK(readWavBytes(bytes.data(), bytes.size(), a, e) && slurp(o1) == reportToJson(analyze(a)));
        fs::remove_all(dir);
    }

    std::printf(g_fail ? "test_aimt_dsp: %d FAILED\n" : "test_aimt_dsp: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
