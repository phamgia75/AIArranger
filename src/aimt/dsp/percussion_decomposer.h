// AIMT-M3-4 clean-room zero-ML 3-band percussion decomposition (Kick / Snare / Closed Hi-Hat).
// Thresholds are SYNTHETIC_AUDIO-derived and NOT calibrated on real audio.
#pragma once
#include <cstdint>
#include <vector>

#include "dsp/beat_tracker.h"

namespace ai_arranger::aimt::dsp {

inline constexpr uint32_t kPercMinSampleRate = 8000;
inline constexpr uint32_t kPercMaxSampleRate = 192000;
inline constexpr double kPercMaxSeconds = 600.0;
inline constexpr uint32_t kPercGridPpqn = 384;
inline constexpr uint32_t kPercStepsPerBeat = 4;                                 // 16th-note grid
inline constexpr uint32_t kPercTicksPer16th = kPercGridPpqn / kPercStepsPerBeat; // 96 ticks/step
inline constexpr uint32_t kPercNoteDurTicks = 48;                                // fits cleanly before next 16th & bar end

inline constexpr uint8_t kKickMidiPitch = 36;
inline constexpr uint8_t kSnareMidiPitch = 38;
inline constexpr uint8_t kClosedHatMidiPitch = 42;

inline constexpr uint8_t kPercVelMin = 38;
inline constexpr uint8_t kPercVelMax = 120;

enum class PercussionVoice : uint8_t {
    Kick = 0,
    Snare = 1,
    ClosedHat = 2,
};

struct PercussionHit {
    PercussionVoice voice = PercussionVoice::Kick;
    uint8_t midi_pitch = kKickMidiPitch;     // 36 (Kick), 38 (Snare), or 42 (Closed Hi-Hat)
    uint32_t bar = 0;                        // 0-based complete downbeat bar index
    uint32_t step = 0;                       // 0 .. (time_sig_num * 4 - 1)
    uint32_t tick = 0;                       // bar * bar_ticks + step * 96
    uint32_t dur_ticks = kPercNoteDurTicks;  // guaranteed >= 1 and tick + dur_ticks <= section_ticks
    uint8_t velocity = kPercVelMin;          // [38..120] monotonic acoustic peak velocity
    double onset_s = 0.0;                    // detected acoustic onset time (seconds)
    double peak_energy = 0.0;                // local band transient peak energy
    float confidence = 0.0f;                 // [0..1]
};

struct PercussionDecomposeOptions {
    uint32_t max_bars = 64;                  // maximum consecutive complete bars to anchor
    double snap_tolerance_ratio = 0.35;      // maximum snap distance as fraction of a 16th step (0, 0.5]
};

struct PercussionDecomposition {
    bool ok = false;
    uint32_t ppqn = kPercGridPpqn;
    uint8_t time_sig_num = 4;
    uint8_t time_sig_den = 4;
    uint32_t complete_bars = 0;
    uint32_t kick_count = 0;
    uint32_t snare_count = 0;
    uint32_t hat_count = 0;
    std::vector<PercussionHit> hits;         // sorted by (tick, midi_pitch), deduplicated per (bar, step, midi_pitch)
};

// Clean-room zero-ML 3-band percussion decomposition over mono float PCM and a validated BeatGrid.
// Never throws on invalid input: returns PercussionDecomposition{.ok = false}.
PercussionDecomposition decomposePercussion(const std::vector<float>& mono,
                                            uint32_t sample_rate,
                                            const BeatGrid& grid,
                                            const PercussionDecomposeOptions& options = {});

}  // namespace ai_arranger::aimt::dsp
