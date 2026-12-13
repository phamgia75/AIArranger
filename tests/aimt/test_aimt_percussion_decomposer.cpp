// AIMT-M3-4 unit tests for clean-room zero-ML 3-band percussion decomposition.
// Every audio fixture is SYNTHETIC_AUDIO generated deterministically in memory.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "dsp/beat_tracker.h"
#include "dsp/percussion_decomposer.h"
#include "exporters/korg/korg_style_smf.h"
#include "ingest/groove_extractor.h"

namespace {
namespace dsp = ai_arranger::aimt::dsp;
namespace ingest = ai_arranger::aimt::ingest;
namespace korg = ai_arranger::exporters::korg;

constexpr double kPi = 3.14159265358979323846;

int g_failures = 0;
#define CHECK(c)                                                                           \
    do {                                                                                   \
        if (!(c)) {                                                                        \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);              \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (0)

struct DetRng {
    uint64_t state = 0x9E3779B97F4A7C15ull;
    double next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return double(state >> 11) / double(1ull << 52) * 2.0 - 1.0;
    }
};

// Simple 2-pole resonator/bandpass filter for deterministic drum synthesis (no external libs).
struct Biquad {
    double b0 = 0, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    double z1 = 0, z2 = 0;

    static Biquad bandpass(double sr, double fc, double q) {
        const double w0 = 2.0 * kPi * fc / sr;
        const double alpha = std::sin(w0) / (2.0 * q);
        const double a0 = 1.0 + alpha;
        Biquad f;
        f.b0 = alpha / a0;
        f.b1 = 0.0;
        f.b2 = -alpha / a0;
        f.a1 = (-2.0 * std::cos(w0)) / a0;
        f.a2 = (1.0 - alpha) / a0;
        return f;
    }

    double process(double x) {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

void addKick(std::vector<float>& buf, uint32_t sr, double onset_s, double amp) {
    const std::size_t start = std::size_t(std::llround(onset_s * double(sr)));
    const std::size_t len = std::size_t(0.18 * double(sr));
    double phase = 0.0;
    for (std::size_t i = 0; i < len && start + i < buf.size(); ++i) {
        const double t = double(i) / double(sr);
        const double freq = 52.0 + 88.0 * std::exp(-t / 0.018);
        phase += 2.0 * kPi * freq / double(sr);
        const double env = (t < 0.002 ? t / 0.002 : 1.0) * std::exp(-t / 0.060);
        buf[start + i] += float(amp * env * std::sin(phase));
    }
}

void addSnare(std::vector<float>& buf, uint32_t sr, double onset_s, double amp, uint64_t seed) {
    const std::size_t start = std::size_t(std::llround(onset_s * double(sr)));
    const std::size_t len = std::size_t(0.16 * double(sr));
    DetRng rng{seed};
    const double wire_fc = std::min(3400.0, 0.36 * double(sr));
    Biquad bp = Biquad::bandpass(double(sr), wire_fc, 0.9);
    for (std::size_t i = 0; i < len && start + i < buf.size(); ++i) {
        const double t = double(i) / double(sr);
        const double env_body = std::exp(-t / 0.035);
        const double env_wire = std::exp(-t / 0.050);
        const double body = 0.55 * env_body * std::sin(2.0 * kPi * 205.0 * t);
        const double wire = 1.45 * env_wire * bp.process(rng.next());
        buf[start + i] += float(amp * (body + wire));
    }
}

void addClosedHat(std::vector<float>& buf, uint32_t sr, double onset_s, double amp, uint64_t seed) {
    if (sr < 16000) return;
    const std::size_t start = std::size_t(std::llround(onset_s * double(sr)));
    const std::size_t len = std::size_t(0.065 * double(sr));
    DetRng rng{seed};
    const double fc = std::min(8200.0, 0.41 * double(sr));
    Biquad bp = Biquad::bandpass(double(sr), fc, 1.4);
    for (std::size_t i = 0; i < len && start + i < buf.size(); ++i) {
        const double t = double(i) / double(sr);
        const double env = std::exp(-t / 0.014);
        const double sig = 1.8 * env * bp.process(rng.next());
        buf[start + i] += float(amp * sig);
    }
}

void addCymbalWash(std::vector<float>& buf, uint32_t sr, double onset_s, double amp, uint64_t seed) {
    const std::size_t start = std::size_t(std::llround(onset_s * double(sr)));
    const std::size_t len = std::size_t(0.90 * double(sr));
    DetRng rng{seed};
    Biquad bp = Biquad::bandpass(double(sr), 8000.0, 1.1);
    for (std::size_t i = 0; i < len && start + i < buf.size(); ++i) {
        const double t = double(i) / double(sr);
        const double env = (t < 0.025 ? t / 0.025 : 1.0) * std::exp(-t / 0.35);
        buf[start + i] += float(amp * env * bp.process(rng.next()));
    }
}

void addTonalChord(std::vector<float>& buf, uint32_t sr, double onset_s, double dur_s, double amp) {
    const std::size_t start = std::size_t(std::llround(onset_s * double(sr)));
    const std::size_t len = std::size_t(dur_s * double(sr));
    constexpr double freqs[] = {261.63, 329.63, 392.00, 523.25};
    for (std::size_t i = 0; i < len && start + i < buf.size(); ++i) {
        const double t = double(i) / double(sr);
        const double env = (t < 0.01 ? t / 0.01 : 1.0) * std::exp(-t / 0.45);
        double v = 0.0;
        for (double f : freqs) v += std::sin(2.0 * kPi * f * t);
        buf[start + i] += float(amp * env * v / 4.0);
    }
}

struct ExpectedHit {
    uint8_t pitch = 36;
    uint32_t bar = 0;
    uint32_t step = 0;
    bool accented = true;
};

struct VoiceMetrics {
    double precision = 0.0;
    double recall = 0.0;
    double f1 = 0.0;
    std::size_t tp = 0;
    std::size_t fp = 0;
    std::size_t fn = 0;
};

// Computes 1:1 matched onset F1 within +-1 16th-note grid cell for a given MIDI drum pitch.
VoiceMetrics scoreVoice(const std::vector<dsp::PercussionHit>& pred,
                        const std::vector<ExpectedHit>& truth,
                        uint8_t pitch,
                        uint32_t steps_per_bar,
                        uint32_t max_bars) {
    std::vector<int> p_cells;
    for (const auto& h : pred) {
        if (h.midi_pitch == pitch && h.bar < max_bars) {
            p_cells.push_back(int(h.bar * steps_per_bar + h.step));
        }
    }
    std::vector<int> t_cells;
    for (const auto& e : truth) {
        if (e.pitch == pitch && e.bar < max_bars) {
            t_cells.push_back(int(e.bar * steps_per_bar + e.step));
        }
    }
    std::sort(p_cells.begin(), p_cells.end());
    std::sort(t_cells.begin(), t_cells.end());

    std::vector<bool> used(p_cells.size(), false);
    std::size_t tp = 0;
    for (int tc : t_cells) {
        int best_dist = 2;
        std::size_t best_idx = p_cells.size();
        for (std::size_t j = 0; j < p_cells.size(); ++j) {
            if (used[j]) continue;
            const int d = std::abs(p_cells[j] - tc);
            if (d <= 1 && d < best_dist) {
                best_dist = d;
                best_idx = j;
            }
        }
        if (best_idx < p_cells.size()) {
            used[best_idx] = true;
            ++tp;
        }
    }
    VoiceMetrics m;
    m.tp = tp;
    m.fp = p_cells.size() - tp;
    m.fn = t_cells.size() - tp;
    m.precision = p_cells.empty() ? (t_cells.empty() ? 1.0 : 0.0) : double(tp) / double(p_cells.size());
    m.recall = t_cells.empty() ? 1.0 : double(tp) / double(t_cells.size());
    m.f1 = (m.precision + m.recall > 0.0) ? (2.0 * m.precision * m.recall / (m.precision + m.recall)) : 0.0;
    return m;
}

dsp::BeatGrid makeExactGrid(double bpm, uint8_t num, uint32_t bars, double lead_s) {
    dsp::BeatGrid g;
    g.tempo_bpm = bpm;
    g.time_sig_num = num;
    g.time_sig_den = 4;
    g.confidence = 0.95;
    const double beat_s = 60.0 / bpm;
    for (uint32_t b = 0; b <= bars; ++b) {
        const double db = lead_s + double(b * num) * beat_s;
        g.downbeats_s.push_back(db);
        if (b < bars) {
            for (uint32_t q = 0; q < num; ++q) g.beats_s.push_back(db + double(q) * beat_s);
        } else {
            g.beats_s.push_back(db);
        }
    }
    return g;
}

void testPattern44() {
    constexpr uint32_t kSr = 44100;
    constexpr double kBpm = 120.0;
    constexpr uint32_t kBars = 8;
    constexpr double kLeadS = 0.25;
    const double step_s = (60.0 / kBpm) / 4.0;
    const double bar_s = 16.0 * step_s;
    std::vector<float> audio(std::size_t((kLeadS + (kBars + 1) * bar_s) * double(kSr)), 0.0f);

    std::vector<ExpectedHit> truth;
    uint64_t seed = 1001;
    for (uint32_t b = 0; b < kBars; ++b) {
        const double bar_t = kLeadS + double(b) * bar_s;
        // Kick: accented on step 0 & 8, softer syncopated ghost on step 10.
        addKick(audio, kSr, bar_t + 0 * step_s, 0.72);
        truth.push_back({dsp::kKickMidiPitch, b, 0, true});
        addKick(audio, kSr, bar_t + 8 * step_s, 0.56);
        truth.push_back({dsp::kKickMidiPitch, b, 8, true});
        addKick(audio, kSr, bar_t + 10 * step_s, 0.24);
        truth.push_back({dsp::kKickMidiPitch, b, 10, false});

        // Snare: accented backbeat on 4 & 12, soft ghost hit on 15.
        addSnare(audio, kSr, bar_t + 4 * step_s, 0.50, seed++);
        truth.push_back({dsp::kSnareMidiPitch, b, 4, true});
        addSnare(audio, kSr, bar_t + 12 * step_s, 0.50, seed++);
        truth.push_back({dsp::kSnareMidiPitch, b, 12, true});
        addSnare(audio, kSr, bar_t + 15 * step_s, 0.16, seed++);
        truth.push_back({dsp::kSnareMidiPitch, b, 15, false});

        // Closed Hi-Hat: 8th notes (0, 2, 4, 6, 8, 10, 12, 14), accented on beats vs softer offbeats.
        for (uint32_t s = 0; s < 16; s += 2) {
            const bool acc = (s % 4 == 0);
            addClosedHat(audio, kSr, bar_t + double(s) * step_s, acc ? 0.34 : 0.14, seed++);
            truth.push_back({dsp::kClosedHatMidiPitch, b, s, acc});
        }
    }
    // Closing downbeat anchor for BeatTracker.
    addKick(audio, kSr, kLeadS + double(kBars) * bar_s, 0.72);

    // 1) Exact BeatGrid evaluation.
    const auto exactGrid = makeExactGrid(kBpm, 4, kBars, kLeadS);
    const auto resExact = dsp::decomposePercussion(audio, kSr, exactGrid);
    CHECK(resExact.ok);
    CHECK(resExact.complete_bars == kBars);
    const auto kM = scoreVoice(resExact.hits, truth, dsp::kKickMidiPitch, 16, kBars);
    const auto sM = scoreVoice(resExact.hits, truth, dsp::kSnareMidiPitch, 16, kBars);
    const auto hM = scoreVoice(resExact.hits, truth, dsp::kClosedHatMidiPitch, 16, kBars);
    std::printf("4/4 exact-grid F1: kick=%.3f (tp=%zu fp=%zu fn=%zu) snare=%.3f (tp=%zu fp=%zu fn=%zu) hat=%.3f (tp=%zu fp=%zu fn=%zu)\n",
                kM.f1, kM.tp, kM.fp, kM.fn, sM.f1, sM.tp, sM.fp, sM.fn, hM.f1, hM.tp, hM.fp, hM.fn);
    CHECK(kM.f1 >= 0.95);
    CHECK(sM.f1 >= 0.95);
    CHECK(hM.f1 >= 0.95);

    // Verify velocity bounds and monotonic accent > ghost contrast per voice.
    auto checkContrast = [&](uint8_t pitch, std::set<uint32_t> acc_steps, std::set<uint32_t> ghost_steps) {
        double acc_sum = 0.0, ghost_sum = 0.0;
        int acc_n = 0, ghost_n = 0;
        int acc_min = 127, ghost_max = 0;
        for (const auto& h : resExact.hits) {
            CHECK(h.velocity >= dsp::kPercVelMin && h.velocity <= dsp::kPercVelMax);
            if (h.midi_pitch != pitch) continue;
            if (acc_steps.count(h.step)) {
                acc_sum += h.velocity;
                ++acc_n;
                acc_min = std::min<int>(acc_min, h.velocity);
            } else if (ghost_steps.count(h.step)) {
                ghost_sum += h.velocity;
                ++ghost_n;
                ghost_max = std::max<int>(ghost_max, h.velocity);
            }
        }
        CHECK(acc_n >= 4 && ghost_n >= 4);
        if (acc_n > 0 && ghost_n > 0) {
            const double acc_mean = acc_sum / acc_n;
            const double ghost_mean = ghost_sum / ghost_n;
            std::printf("  voice %u velocity contrast: accent_mean=%.1f (min=%d) vs ghost_mean=%.1f (max=%d)\n",
                        unsigned(pitch), acc_mean, acc_min, ghost_mean, ghost_max);
            CHECK(acc_mean > ghost_mean + 15.0);
            CHECK(acc_min > ghost_max);
        }
    };
    checkContrast(dsp::kKickMidiPitch, {0}, {10});
    checkContrast(dsp::kSnareMidiPitch, {4, 12}, {15});
    checkContrast(dsp::kClosedHatMidiPitch, {0, 4, 8, 12}, {2, 6, 10, 14});

    // 2) End-to-end BeatTracker -> PercussionDecomposer -> extractGroove (1, 2, and 4 bars).
    const auto tracked = dsp::trackBeats(audio, kSr);
    CHECK(tracked.tempo_bpm >= 115.0 && tracked.tempo_bpm <= 125.0);
    CHECK(tracked.time_sig_num == 4 && tracked.time_sig_den == 4);
    CHECK(tracked.downbeats_s.size() >= 5);
    const auto resTracked = dsp::decomposePercussion(audio, kSr, tracked);
    CHECK(resTracked.ok && resTracked.complete_bars >= 4);
    CHECK(resTracked.kick_count >= 12 && resTracked.snare_count >= 12 && resTracked.hat_count >= 24);

    // Determinism check.
    const auto resRepeat = dsp::decomposePercussion(audio, kSr, tracked);
    CHECK(resRepeat.hits.size() == resTracked.hits.size());
    for (std::size_t i = 0; i < std::min(resRepeat.hits.size(), resTracked.hits.size()); ++i) {
        CHECK(resRepeat.hits[i].tick == resTracked.hits[i].tick);
        CHECK(resRepeat.hits[i].midi_pitch == resTracked.hits[i].midi_pitch);
        CHECK(resRepeat.hits[i].velocity == resTracked.hits[i].velocity);
    }

    // 1-bar, 2-bar, and 4-bar groove selection via ingest::extractGroove().
    ingest::AimtTranscription tr;
    tr.ppqn = dsp::kPercGridPpqn;
    tr.tempo_bpm = tracked.tempo_bpm;
    tr.num = tracked.time_sig_num;
    tr.den = tracked.time_sig_den;
    tr.producer = "AIMT_MULTIBAND_DRUM_INFERRED";
    tr.source_stem = "Synthetic 4/4 Drum Groove";
    tr.sections.push_back({"Var 1", 0, resTracked.complete_bars, 0, "main"});
    std::vector<ingest::AimtNote> notes;
    for (const auto& h : resTracked.hits) notes.push_back({h.tick, h.dur_ticks, h.midi_pitch, h.velocity, h.confidence});
    tr.tracks.push_back({"DRUM", korg::kDrumCh, "Var 1", tracked.confidence, false, {}, std::move(notes)});

    for (uint32_t targetBars : {1u, 2u, 4u}) {
        ingest::GrooveOptions gopt;
        gopt.target_bars = targetBars;
        gopt.min_reliability = 0.5;
        const auto gr = ingest::extractGroove(tr, gopt);
        CHECK(gr.ok);
        CHECK(gr.extracted.sections.size() == 1 && gr.extracted.sections.front().bars == targetBars);
        CHECK(gr.ingest.validate_errors.empty());
        CHECK(gr.ingest.korg_style.elements.size() == 1);
        CHECK(gr.ingest.korg_style.elements.front().length == targetBars * 4u * 384u);
        std::set<uint8_t> pitches;
        for (const auto& n : gr.extracted.tracks.front().notes) pitches.insert(n.pitch);
        CHECK(pitches.count(36) == 1 && pitches.count(38) == 1 && pitches.count(42) == 1);
    }

    // Clamping test: only 2 complete bars available while requesting 4 bars.
    dsp::PercussionDecomposeOptions twoBarOpt;
    twoBarOpt.max_bars = 2;
    const auto resTwo = dsp::decomposePercussion(audio, kSr, tracked, twoBarOpt);
    CHECK(resTwo.ok && resTwo.complete_bars == 2);
    ingest::AimtTranscription tr2 = tr;
    tr2.sections.front().bars = resTwo.complete_bars;
    tr2.tracks.front().notes.clear();
    for (const auto& h : resTwo.hits) {
        tr2.tracks.front().notes.push_back({h.tick, h.dur_ticks, h.midi_pitch, h.velocity, h.confidence});
    }
    ingest::GrooveOptions clampOpt;
    clampOpt.target_bars = 4;
    clampOpt.min_reliability = 0.5;
    const auto grClamp = ingest::extractGroove(tr2, clampOpt);
    CHECK(grClamp.ok && grClamp.extracted.sections.front().bars == 2);
}

void testPattern34() {
    constexpr uint32_t kSr = 44100;
    constexpr double kBpm = 114.0;
    constexpr uint32_t kBars = 8;
    constexpr double kLeadS = 0.25;
    const double step_s = (60.0 / kBpm) / 4.0;
    const double bar_s = 12.0 * step_s;
    std::vector<float> audio(std::size_t((kLeadS + (kBars + 1) * bar_s) * double(kSr)), 0.0f);

    std::vector<ExpectedHit> truth;
    uint64_t seed = 2002;
    for (uint32_t b = 0; b < kBars; ++b) {
        const double bar_t = kLeadS + double(b) * bar_s;
        addKick(audio, kSr, bar_t + 0 * step_s, 0.78);
        truth.push_back({dsp::kKickMidiPitch, b, 0, true});

        addSnare(audio, kSr, bar_t + 4 * step_s, 0.48, seed++);
        truth.push_back({dsp::kSnareMidiPitch, b, 4, true});
        addSnare(audio, kSr, bar_t + 8 * step_s, 0.18, seed++);
        truth.push_back({dsp::kSnareMidiPitch, b, 8, false});

        for (uint32_t s = 0; s < 12; s += 2) {
            const bool acc = (s % 4 == 0);
            addClosedHat(audio, kSr, bar_t + double(s) * step_s, acc ? 0.30 : 0.13, seed++);
            truth.push_back({dsp::kClosedHatMidiPitch, b, s, acc});
        }
    }
    addKick(audio, kSr, kLeadS + double(kBars) * bar_s, 0.78);

    const auto exactGrid = makeExactGrid(kBpm, 3, kBars, kLeadS);
    const auto res = dsp::decomposePercussion(audio, kSr, exactGrid);
    CHECK(res.ok && res.complete_bars == kBars && res.time_sig_num == 3 && res.time_sig_den == 4);
    const auto kM = scoreVoice(res.hits, truth, dsp::kKickMidiPitch, 12, kBars);
    const auto sM = scoreVoice(res.hits, truth, dsp::kSnareMidiPitch, 12, kBars);
    const auto hM = scoreVoice(res.hits, truth, dsp::kClosedHatMidiPitch, 12, kBars);
    std::printf("3/4 exact-grid F1: kick=%.3f (tp=%zu fp=%zu fn=%zu) snare=%.3f (tp=%zu fp=%zu fn=%zu) hat=%.3f (tp=%zu fp=%zu fn=%zu)\n",
                kM.f1, kM.tp, kM.fp, kM.fn, sM.f1, sM.tp, sM.fp, sM.fn, hM.f1, hM.tp, hM.fp, hM.fn);
    CHECK(kM.f1 >= 0.95);
    CHECK(sM.f1 >= 0.95);
    CHECK(hM.f1 >= 0.95);

    // End-to-end 3/4 BeatTracker check.
    const auto tracked = dsp::trackBeats(audio, kSr);
    CHECK(tracked.time_sig_num == 3 && tracked.time_sig_den == 4);
    const auto resTracked = dsp::decomposePercussion(audio, kSr, tracked);
    CHECK(resTracked.ok && resTracked.complete_bars >= 4);
    CHECK(resTracked.kick_count >= 4 && resTracked.snare_count >= 8 && resTracked.hat_count >= 20);
}

void testCoincidenceAndBleedRejection() {
    constexpr uint32_t kSr = 44100;
    constexpr double kBpm = 120.0;
    constexpr uint32_t kBars = 4;
    constexpr double kLeadS = 0.25;
    const double step_s = (60.0 / kBpm) / 4.0;
    const double bar_s = 16.0 * step_s;
    const auto grid = makeExactGrid(kBpm, 4, kBars, kLeadS);

    // A) Pure strong Kick + tonal chords: Kick recovered, 0 false snares, 0 false hats.
    {
        std::vector<float> audio(std::size_t((kLeadS + (kBars + 1) * bar_s) * double(kSr)), 0.0f);
        for (uint32_t b = 0; b < kBars; ++b) {
            const double bt = kLeadS + double(b) * bar_s;
            addKick(audio, kSr, bt + 0 * step_s, 0.85);
            addKick(audio, kSr, bt + 8 * step_s, 0.85);
            // Tonal chord bleed between kicks should not trigger kicks or snares.
            addTonalChord(audio, kSr, bt + 4 * step_s, 0.45, 0.22);
        }
        const auto res = dsp::decomposePercussion(audio, kSr, grid);
        CHECK(res.ok && res.kick_count == 2 * kBars);
        CHECK(res.snare_count == 0);
        CHECK(res.hat_count == 0);
    }

    // B) Simultaneous Kick + Snare on step 0 and Kick + Hat on step 8: BOTH preserved!
    {
        std::vector<float> audio(std::size_t((kLeadS + (kBars + 1) * bar_s) * double(kSr)), 0.0f);
        uint64_t seed = 3003;
        for (uint32_t b = 0; b < kBars; ++b) {
            const double bt = kLeadS + double(b) * bar_s;
            addKick(audio, kSr, bt + 0 * step_s, 0.70);
            addSnare(audio, kSr, bt + 0 * step_s, 0.50, seed++);
            addKick(audio, kSr, bt + 8 * step_s, 0.70);
            addClosedHat(audio, kSr, bt + 8 * step_s, 0.34, seed++);
        }
        const auto res = dsp::decomposePercussion(audio, kSr, grid);
        CHECK(res.ok);
        CHECK(res.kick_count == 2 * kBars);
        CHECK(res.snare_count == kBars);
        CHECK(res.hat_count == kBars);
    }

    // C) Sustained cymbal wash should be rejected by the closed hi-hat short-decay gate.
    {
        std::vector<float> audio(std::size_t((kLeadS + (kBars + 1) * bar_s) * double(kSr)), 0.0f);
        uint64_t seed = 4004;
        for (uint32_t b = 0; b < kBars; ++b) {
            const double bt = kLeadS + double(b) * bar_s;
            addKick(audio, kSr, bt + 0 * step_s, 0.75);
            addCymbalWash(audio, kSr, bt + 4 * step_s, 0.35, seed++);
        }
        const auto res = dsp::decomposePercussion(audio, kSr, grid);
        CHECK(res.ok && res.kick_count == kBars);
        CHECK(res.hat_count == 0);
    }
}

void testMultiSampleRateExactGrid() {
    constexpr double kBpm = 120.0;
    constexpr uint32_t kBars = 4;
    constexpr double kLeadS = 0.25;
    const double step_s = (60.0 / kBpm) / 4.0;
    const double bar_s = 16.0 * step_s;
    const auto exactGrid = makeExactGrid(kBpm, 4, kBars, kLeadS);

    constexpr uint32_t kRates[] = {8000, 11025, 16000, 44100, 48000, 96000, 192000};
    for (uint32_t sr : kRates) {
        const bool expectHat = (0.95 * 0.5 * double(sr) > 5500.0);
        std::vector<float> audio(std::size_t((kLeadS + (kBars + 1) * bar_s) * double(sr)), 0.0f);
        std::vector<ExpectedHit> truth;
        uint64_t seed = 6000 + sr;

        for (uint32_t b = 0; b < kBars; ++b) {
            const double bt = kLeadS + double(b) * bar_s;
            addKick(audio, sr, bt + 0 * step_s, 0.74);
            truth.push_back({dsp::kKickMidiPitch, b, 0, true});
            addKick(audio, sr, bt + 8 * step_s, 0.56);
            truth.push_back({dsp::kKickMidiPitch, b, 8, true});
            addKick(audio, sr, bt + 10 * step_s, 0.26);
            truth.push_back({dsp::kKickMidiPitch, b, 10, false});

            addSnare(audio, sr, bt + 4 * step_s, 0.50, seed++);
            truth.push_back({dsp::kSnareMidiPitch, b, 4, true});
            addSnare(audio, sr, bt + 12 * step_s, 0.50, seed++);
            truth.push_back({dsp::kSnareMidiPitch, b, 12, true});

            if (expectHat) {
                for (uint32_t s = 0; s < 16; s += 2) {
                    const bool acc = (s % 4 == 0);
                    addClosedHat(audio, sr, bt + double(s) * step_s, acc ? 0.34 : 0.15, seed++);
                    truth.push_back({dsp::kClosedHatMidiPitch, b, s, acc});
                }
            }
        }
        addKick(audio, sr, kLeadS + double(kBars) * bar_s, 0.74);

        const auto res = dsp::decomposePercussion(audio, sr, exactGrid);
        CHECK(res.ok && res.complete_bars == kBars);
        const auto kM = scoreVoice(res.hits, truth, dsp::kKickMidiPitch, 16, kBars);
        const auto sM = scoreVoice(res.hits, truth, dsp::kSnareMidiPitch, 16, kBars);
        const auto hM = scoreVoice(res.hits, truth, dsp::kClosedHatMidiPitch, 16, kBars);

        // Verify exact-grid 0-cell lock and |onset_s - ground_truth_s| <= 10 ms across all matched hits.
        double maxErrMs = 0.0;
        double worstSignedMs = 0.0;
        uint8_t worstPitch = 0;
        uint32_t worstStep = 0;
        std::size_t exactCellMatches = 0;
        for (const auto& e : truth) {
            const double trueOnset = kLeadS + double(e.bar) * bar_s + double(e.step) * step_s;
            for (const auto& h : res.hits) {
                if (h.midi_pitch == e.pitch && h.bar == e.bar && h.step == e.step) {
                    ++exactCellMatches;
                    const double errMs = (h.onset_s - trueOnset) * 1000.0;
                    if (std::abs(errMs) > maxErrMs) {
                        maxErrMs = std::abs(errMs);
                        worstSignedMs = errMs;
                        worstPitch = e.pitch;
                        worstStep = e.step;
                    }
                    break;
                }
            }
        }
        std::printf("sr=%6u exact-grid F1: kick=%.3f snare=%.3f hat=%.3f (expectHat=%d) exactCells=%zu/%zu maxOnsetErr=%.2f ms (signed=%.2f pitch=%u step=%u)\n",
                    sr, kM.f1, sM.f1, hM.f1, int(expectHat), exactCellMatches, truth.size(), maxErrMs, worstSignedMs, unsigned(worstPitch), worstStep);
        CHECK(kM.f1 >= 0.95);
        CHECK(sM.f1 >= 0.95);
        if (expectHat) {
            CHECK(hM.f1 >= 0.95);
        } else {
            CHECK(res.hat_count == 0);
        }
        CHECK(exactCellMatches * 100 >= truth.size() * 95);
        CHECK(maxErrMs <= 10.0);
    }

    // Explicit 192 kHz Kick-vs-Snare separation check (0 kicks misclassified as snares).
    for (uint32_t hiSr : {96000u, 192000u}) {
        std::vector<float> audio(std::size_t((kLeadS + (kBars + 1) * bar_s) * double(hiSr)), 0.0f);
        for (uint32_t b = 0; b < kBars; ++b) {
            const double bt = kLeadS + double(b) * bar_s;
            addKick(audio, hiSr, bt + 0 * step_s, 0.80);
            addKick(audio, hiSr, bt + 8 * step_s, 0.80);
            addTonalChord(audio, hiSr, bt + 4 * step_s, 0.45, 0.22);
        }
        const auto res = dsp::decomposePercussion(audio, hiSr, exactGrid);
        CHECK(res.ok);
        CHECK(res.kick_count == 2 * kBars);
        CHECK(res.snare_count == 0);
        CHECK(res.hat_count == 0);
    }
}

void testHighRateTempoKickHatNoSnareLeak() {
    // Regression test for PR #111 R2 P1: at 48/96/192 kHz (46.875 Hz/bin) across 90/110/130 BPM,
    // coincident Kick + Closed Hi-Hat must produce 0 false snare leaks while preserving simultaneous
    // Kick + Snare and Kick + Snare + Closed Hi-Hat hits.
    constexpr uint32_t kBars = 6;
    constexpr double kLeadS = 0.25;
    constexpr uint32_t kRates[] = {48000, 96000, 192000};
    constexpr double kBpms[] = {90.0, 110.0, 130.0};

    for (uint32_t sr : kRates) {
        for (double bpm : kBpms) {
            const double step_s = (60.0 / bpm) / 4.0;
            const double bar_s = 16.0 * step_s;
            const auto exactGrid = makeExactGrid(bpm, 4, kBars, kLeadS);
            std::vector<float> audio(std::size_t((kLeadS + (kBars + 1) * bar_s) * double(sr)), 0.0f);
            std::vector<ExpectedHit> truth;
            uint64_t seed = 9000 + sr + uint64_t(bpm);

            for (uint32_t b = 0; b < kBars; ++b) {
                const double bt = kLeadS + double(b) * bar_s;
                // Coincident Kick + Hat on steps 0, 8, 10 (no snare!).
                addKick(audio, sr, bt + 0 * step_s, 0.72);
                truth.push_back({dsp::kKickMidiPitch, b, 0, true});
                addKick(audio, sr, bt + 8 * step_s, 0.56);
                truth.push_back({dsp::kKickMidiPitch, b, 8, true});
                addKick(audio, sr, bt + 10 * step_s, 0.24);
                truth.push_back({dsp::kKickMidiPitch, b, 10, false});

                // Backbeat Snare on steps 4 & 12 (12 total snares in 6 bars).
                addSnare(audio, sr, bt + 4 * step_s, 0.50, seed++);
                truth.push_back({dsp::kSnareMidiPitch, b, 4, true});
                addSnare(audio, sr, bt + 12 * step_s, 0.50, seed++);
                truth.push_back({dsp::kSnareMidiPitch, b, 12, true});

                for (uint32_t s = 0; s < 16; s += 2) {
                    const bool acc = (s % 4 == 0);
                    addClosedHat(audio, sr, bt + double(s) * step_s, acc ? 0.34 : 0.14, seed++);
                    truth.push_back({dsp::kClosedHatMidiPitch, b, s, acc});
                }
            }
            addKick(audio, sr, kLeadS + double(kBars) * bar_s, 0.72);

            const auto res = dsp::decomposePercussion(audio, sr, exactGrid);
            CHECK(res.ok && res.complete_bars == kBars);
            const auto kM = scoreVoice(res.hits, truth, dsp::kKickMidiPitch, 16, kBars);
            const auto sM = scoreVoice(res.hits, truth, dsp::kSnareMidiPitch, 16, kBars);
            const auto hM = scoreVoice(res.hits, truth, dsp::kClosedHatMidiPitch, 16, kBars);
            std::printf("sr=%6u bpm=%5.1f F1: kick=%.3f snare=%.3f (count=%u fp=%zu) hat=%.3f\n",
                        sr, bpm, kM.f1, sM.f1, res.snare_count, sM.fp, hM.f1);
            CHECK(kM.f1 >= 0.95);
            CHECK(sM.f1 >= 0.95);
            CHECK(hM.f1 >= 0.95);
            CHECK(sM.fp == 0);
            CHECK(res.snare_count == 2 * kBars);
        }

        // Verify simultaneous Kick+Snare (step 0) and Kick+Snare+Hat (step 8) are preserved at 48/96/192 kHz,
        // while Kick+Hat (step 4, step 12) produces 0 false snares.
        const double step_s = (60.0 / 110.0) / 4.0;
        const double bar_s = 16.0 * step_s;
        const auto exactGrid = makeExactGrid(110.0, 4, 4, kLeadS);
        std::vector<float> audio(std::size_t((kLeadS + 5.0 * bar_s) * double(sr)), 0.0f);
        uint64_t seed = 11000 + sr;
        for (uint32_t b = 0; b < 4; ++b) {
            const double bt = kLeadS + double(b) * bar_s;
            addKick(audio, sr, bt + 0 * step_s, 0.70);
            addSnare(audio, sr, bt + 0 * step_s, 0.50, seed++);
            addKick(audio, sr, bt + 4 * step_s, 0.72);
            addClosedHat(audio, sr, bt + 4 * step_s, 0.34, seed++);
            addKick(audio, sr, bt + 8 * step_s, 0.70);
            addSnare(audio, sr, bt + 8 * step_s, 0.50, seed++);
            addClosedHat(audio, sr, bt + 8 * step_s, 0.34, seed++);
            addKick(audio, sr, bt + 12 * step_s, 0.72);
            addClosedHat(audio, sr, bt + 12 * step_s, 0.14, seed++);
        }
        const auto res = dsp::decomposePercussion(audio, sr, exactGrid);
        CHECK(res.ok);
        CHECK(res.kick_count == 16);
        CHECK(res.snare_count == 8);  // strictly steps 0 and 8 only; 0 leaks on Kick+Hat steps 4 and 12
        CHECK(res.hat_count == 12);
    }
}

void testLowSampleRate8kHz() {
    constexpr uint32_t kSr = 8000;
    constexpr double kBpm = 120.0;
    constexpr uint32_t kBars = 6;
    constexpr double kLeadS = 0.25;
    const double step_s = (60.0 / kBpm) / 4.0;
    const double bar_s = 16.0 * step_s;
    std::vector<float> audio(std::size_t((kLeadS + (kBars + 1) * bar_s) * double(kSr)), 0.0f);

    uint64_t seed = 5005;
    for (uint32_t b = 0; b < kBars; ++b) {
        const double bt = kLeadS + double(b) * bar_s;
        addKick(audio, kSr, bt + 0 * step_s, 0.75);
        addSnare(audio, kSr, bt + 4 * step_s, 0.50, seed++);
        addKick(audio, kSr, bt + 8 * step_s, 0.65);
        addSnare(audio, kSr, bt + 12 * step_s, 0.50, seed++);
    }
    addKick(audio, kSr, kLeadS + double(kBars) * bar_s, 0.75);

    const auto tracked = dsp::trackBeats(audio, kSr);
    CHECK(tracked.tempo_bpm >= 115.0 && tracked.tempo_bpm <= 125.0);
    CHECK(tracked.confidence > 0.2 && tracked.downbeats_s.size() >= 3);
    const auto res = dsp::decomposePercussion(audio, kSr, tracked);
    CHECK(res.ok);
    CHECK(res.kick_count >= 4);
    CHECK(res.snare_count >= 4);
    CHECK(res.hat_count == 0);  // 0.95 * 4000 Hz = 3800 Hz < 5500 Hz: safely empty, zero NaN/div0.
    for (const auto& h : res.hits) {
        CHECK(std::isfinite(h.onset_s) && std::isfinite(h.peak_energy) && std::isfinite(h.confidence));
        CHECK(h.velocity >= dsp::kPercVelMin && h.velocity <= dsp::kPercVelMax);
    }
}

void testAdversarialBounds() {
    const auto validGrid = makeExactGrid(120.0, 4, 2, 0.25);
    std::vector<float> shortValid(4 * 44100, 0.0f);
    addKick(shortValid, 44100, 0.25, 0.7);
    addKick(shortValid, 44100, 2.25, 0.7);

    // Invalid sample rates.
    CHECK(!dsp::decomposePercussion(shortValid, 0, validGrid).ok);
    CHECK(!dsp::decomposePercussion(shortValid, 4000, validGrid).ok);
    CHECK(!dsp::decomposePercussion(shortValid, 7999, validGrid).ok);
    CHECK(!dsp::decomposePercussion(shortValid, 192001, validGrid).ok);

    // Empty and silent audio.
    CHECK(!dsp::decomposePercussion({}, 44100, validGrid).ok);
    CHECK(!dsp::decomposePercussion(std::vector<float>(44100 * 4, 0.0f), 44100, validGrid).ok);

    // NaN / Inf samples.
    {
        auto nanAudio = shortValid;
        nanAudio[100] = std::numeric_limits<float>::quiet_NaN();
        CHECK(!dsp::decomposePercussion(nanAudio, 44100, validGrid).ok);
        auto infAudio = shortValid;
        infAudio[100] = std::numeric_limits<float>::infinity();
        CHECK(!dsp::decomposePercussion(infAudio, 44100, validGrid).ok);
    }

    // Excessive duration (> 600 s).
    {
        std::vector<float> tooLong(601 * 8000, 0.01f);
        CHECK(!dsp::decomposePercussion(tooLong, 8000, validGrid).ok);
    }

    // Bad BeatGrid inputs.
    {
        auto badMeter = validGrid;
        badMeter.time_sig_num = 5;
        CHECK(!dsp::decomposePercussion(shortValid, 44100, badMeter).ok);

        auto badTempo = validGrid;
        badTempo.tempo_bpm = 10.0;
        CHECK(!dsp::decomposePercussion(shortValid, 44100, badTempo).ok);

        auto oneDownbeat = validGrid;
        oneDownbeat.downbeats_s.resize(1);
        CHECK(!dsp::decomposePercussion(shortValid, 44100, oneDownbeat).ok);

        auto nonMono = validGrid;
        nonMono.downbeats_s = {2.0, 1.0};
        CHECK(!dsp::decomposePercussion(shortValid, 44100, nonMono).ok);

        auto zeroConf = validGrid;
        zeroConf.confidence = 0.0;
        CHECK(!dsp::decomposePercussion(shortValid, 44100, zeroConf).ok);
    }

    // Bad options.
    CHECK(!dsp::decomposePercussion(shortValid, 44100, validGrid, {0, 0.35}).ok);
    CHECK(!dsp::decomposePercussion(shortValid, 44100, validGrid, {4, 0.0}).ok);
    CHECK(!dsp::decomposePercussion(shortValid, 44100, validGrid, {4, 0.60}).ok);
    CHECK(!dsp::decomposePercussion(shortValid, 44100, validGrid, {4, std::numeric_limits<double>::quiet_NaN()}).ok);
}

}  // namespace

int main() {
    testPattern44();
    testPattern34();
    testCoincidenceAndBleedRejection();
    testMultiSampleRateExactGrid();
    testHighRateTempoKickHatNoSnareLeak();
    testLowSampleRate8kHz();
    testAdversarialBounds();
    if (g_failures != 0) {
        std::fprintf(stderr, "test_aimt_percussion_decomposer: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_aimt_percussion_decomposer: ALL PASSED\n");
    return 0;
}
