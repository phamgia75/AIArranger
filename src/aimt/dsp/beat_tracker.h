// AIMT-M2 clean-room zero-ML beat / downbeat / tempo fallback (spectral flux + comb/ACF + DP).
// Thresholds are SYNTHETIC_AUDIO-derived and NOT calibrated on real audio.
#pragma once
#include <cstdint>
#include <vector>

namespace ai_arranger::aimt::dsp {

inline constexpr double kMinTempoBpm = 40.0;
inline constexpr double kMaxTempoBpm = 240.0;
inline constexpr double kPreferredTempoLo = 65.0;   // octave-error prior: arranger groove tempi
inline constexpr double kPreferredTempoHi = 175.0;
inline constexpr double kBeatMinSeconds = 4.0;
inline constexpr double kBeatMaxSeconds = 600.0;    // longer input is truncated, never rejected
inline constexpr double kMinPeriodicity = 0.2;      // below this the input is treated as non-periodic

struct BeatGrid {
    double tempo_bpm = 0;                 // 0 when no grid was found
    uint8_t time_sig_num = 4;             // 3 or 4
    uint8_t time_sig_den = 4;
    std::vector<double> beats_s;          // strictly increasing, in [0, duration_s)
    std::vector<double> downbeats_s;      // subset of beats_s
    double confidence = 0;                // [0,1]; 0 for silent / too short / non-periodic input
};

// Mono float PCM. Never throws on bad input: returns an empty grid with confidence 0.
BeatGrid trackBeats(const std::vector<float>& mono, uint32_t sample_rate);

}  // namespace ai_arranger::aimt::dsp
