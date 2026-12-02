// AIMT-M1 zero-ML DSP analyzer: deterministic acoustic descriptors + defect flags.
// All thresholds are SYNTHETIC-derived and NOT calibrated on real audio.
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "dsp/wav_reader.h"

namespace ai_arranger::aimt::dsp {

enum DefectFlag : uint32_t {
    kTooShort = 1u << 0,
    kSilentOrDc = 1u << 1,
    kClipping = 1u << 2,
    kLoopWrapClick = 1u << 3,
    kLowSnr = 1u << 4,
    kLowMudMasking = 1u << 5,
};
inline constexpr uint32_t kHardRejectMask = kTooShort | kSilentOrDc | kClipping | kLoopWrapClick;

// Transparent thresholds (see audio_analyzer.cpp for the rationale of each).
inline constexpr double kMinDurationS = 0.100;
inline constexpr double kSilentAcRmsDbfs = -60.0;
inline constexpr double kClipRatioThreshold = 0.002;
inline constexpr uint64_t kClipRunThreshold = 8;
inline constexpr double kWrapStepMin = 0.02;
inline constexpr double kWrapRatioMin = 6.0;
inline constexpr double kLowSnrDb = 20.0;
inline constexpr double kLowMudRatio = 0.80;
inline constexpr std::size_t kNumMfcc = 13;

struct AudioQualityReport {
    uint32_t sample_rate = 0;
    uint32_t channels = 0;
    uint64_t num_frames = 0;
    double duration_s = 0;
    double peak_abs = 0;
    double rms_dbfs = 0;
    double dc_offset = 0;
    double snr_db = 0;
    double clipped_ratio = 0;
    uint64_t max_clipped_run = 0;
    double loop_boundary_step = 0;  // |x[N-1]-x[0]|
    double loop_wrap_jump = 0;      // boundary step / RMS of first difference
    double attack_ms = 0;
    double decay_ms = 0;
    double sustain_ratio = 0;
    double low_mud_ratio = 0;       // 60-180 Hz / 60-8000 Hz energy
    double sub_bass_ratio = 0;      // <60 Hz / (<8000 Hz excl. DC)
    double mid_clarity_ratio = 0;   // 180-4000 Hz / 60-8000 Hz
    double spectral_centroid_hz = 0;
    double spectral_flatness = 0;
    double zero_crossing_rate = 0;
    std::array<double, kNumMfcc> mfcc_mean{};
    uint32_t flags = 0;
    bool hard_reject = false;
};

AudioQualityReport analyze(const WavAudio& audio);

// Flag names in bit order, for those set in `flags`.
std::vector<std::string> flagNames(uint32_t flags);

}  // namespace ai_arranger::aimt::dsp
