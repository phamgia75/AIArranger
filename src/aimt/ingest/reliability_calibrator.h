// AIMT-M4 clean-room per-role reliability calibrator + leave-one-song-out (LOSO) evaluator.
// Pure C++20, double precision, no ML runtime: a ridge-regularised linear model over six numeric track features
// predicts the transcription F1 of a track. Every input is range-checked; NaN/Inf/out-of-range is rejected, never clamped.
#pragma once
#include <array>
#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace ai_arranger::aimt::ingest {

inline constexpr std::size_t kNumCalibFeatures = 6;
inline constexpr double kOverclaimMargin = 0.15;   // pred - actual_f1 above this counts as an overclaim

struct TrackFeatures {
    double mean_note_conf = 0;          // [0,1]
    double note_density_per_bar = 0;    // [0,512]
    double pitch_span_semitones = 0;    // [0,127]
    double velocity_std = 0;            // [0,64]
    double bleed_ratio = 0;             // [0,1]
    double snr_db = 0;                  // [-20,120]
};

struct CalibSample {
    std::string song_id, role;          // role: DRUM|PERC|BASS|ACC1..ACC5
    TrackFeatures features;
    double actual_f1 = 0;               // [0,1]
};

// Empty string when valid, else the first violation.
std::string validateFeatures(const TrackFeatures& f);
std::string validateSample(const CalibSample& s);

class ReliabilityCalibrator {
public:
    // Per-role ridge fit (roles with < kMinRoleSamples samples use the pooled model). lambda in (0, 1e6].
    // Returns an empty string on success, otherwise the reason; the calibrator is unchanged on failure.
    std::string fit(const std::vector<CalibSample>& samples, double ridge_lambda = 1.0);
    // Predicted F1 in [0,1]. false (and `out` untouched) when unfitted, role unknown or features invalid.
    bool predict(const std::string& role, const TrackFeatures& f, double& out) const;
    bool fitted() const { return fitted_; }

    static constexpr std::size_t kMinRoleSamples = 4;

private:
    struct Model {
        std::array<double, kNumCalibFeatures> mu{}, sd{}, w{};
        double b = 0;
    };
    Model pooled_;
    std::map<std::string, Model> per_role_;
    bool fitted_ = false;
};

struct LosoStats { std::size_t n = 0, excluded_count = 0; double mae = 0, overclaim_rate = 0; };
struct LosoFold { std::string test_song; std::vector<std::string> train_songs; std::size_t train_samples = 0, test_samples = 0; };
struct LosoReport {
    bool ok = false;
    std::string error;
    LosoStats overall;
    std::map<std::string, LosoStats> per_role;
    std::vector<LosoFold> folds;        // sorted by test_song; train_songs never contains test_song
};

// Folds are whole songs (every track of a song is in the same fold), so no song is ever in train and test.
// `excluded_count` = test tracks whose predicted reliability is below `min_reliability`.
LosoReport evaluateLoso(const std::vector<CalibSample>& samples, double ridge_lambda, double min_reliability);

}  // namespace ai_arranger::aimt::ingest
