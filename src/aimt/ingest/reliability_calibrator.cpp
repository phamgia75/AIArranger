#include "ingest/reliability_calibrator.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace ai_arranger::aimt::ingest {
namespace {

bool validRole(const std::string& r) {
    return r == "DRUM" || r == "PERC" || r == "BASS" ||
           (r.size() == 4 && r.compare(0, 3, "ACC") == 0 && r[3] >= '1' && r[3] <= '5');
}

bool inRange(double v, double lo, double hi) { return std::isfinite(v) && v >= lo && v <= hi; }

std::array<double, kNumCalibFeatures> toArray(const TrackFeatures& f) {
    return {f.mean_note_conf, f.note_density_per_bar, f.pitch_span_semitones, f.velocity_std, f.bleed_ratio, f.snr_db};
}

// Solves A x = b (n x n, partial pivoting). false on a (near-)singular system.
bool solve(std::array<std::array<double, kNumCalibFeatures>, kNumCalibFeatures> A,
           std::array<double, kNumCalibFeatures> b, std::array<double, kNumCalibFeatures>& x) {
    constexpr std::size_t n = kNumCalibFeatures;
    for (std::size_t c = 0; c < n; ++c) {
        std::size_t p = c;
        for (std::size_t r = c + 1; r < n; ++r) if (std::fabs(A[r][c]) > std::fabs(A[p][c])) p = r;
        if (std::fabs(A[p][c]) < 1e-12) return false;
        std::swap(A[p], A[c]);
        std::swap(b[p], b[c]);
        for (std::size_t r = c + 1; r < n; ++r) {
            const double k = A[r][c] / A[c][c];
            for (std::size_t j = c; j < n; ++j) A[r][j] -= k * A[c][j];
            b[r] -= k * b[c];
        }
    }
    for (std::size_t i = n; i-- > 0;) {
        double s = b[i];
        for (std::size_t j = i + 1; j < n; ++j) s -= A[i][j] * x[j];
        x[i] = s / A[i][i];
    }
    return true;
}

}  // namespace

std::string validateFeatures(const TrackFeatures& f) {
    if (!inRange(f.mean_note_conf, 0, 1)) return "mean_note_conf out of [0,1]";
    if (!inRange(f.note_density_per_bar, 0, 512)) return "note_density_per_bar out of [0,512]";
    if (!inRange(f.pitch_span_semitones, 0, 127)) return "pitch_span_semitones out of [0,127]";
    if (!inRange(f.velocity_std, 0, 64)) return "velocity_std out of [0,64]";
    if (!inRange(f.bleed_ratio, 0, 1)) return "bleed_ratio out of [0,1]";
    if (!inRange(f.snr_db, -20, 120)) return "snr_db out of [-20,120]";
    return {};
}

std::string validateSample(const CalibSample& s) {
    if (s.song_id.empty()) return "empty song_id";
    if (!validRole(s.role)) return "unknown role '" + s.role + "'";
    if (!inRange(s.actual_f1, 0, 1)) return "actual_f1 out of [0,1]";
    return validateFeatures(s.features);
}

namespace {
// Standardise, centre y, solve (XtX + lambda I) w = Xty. Needs >= 2 samples.
bool fitModel(const std::vector<const CalibSample*>& v, double lambda, std::array<double, kNumCalibFeatures>& mu,
              std::array<double, kNumCalibFeatures>& sd, std::array<double, kNumCalibFeatures>& w, double& b) {
    constexpr std::size_t n = kNumCalibFeatures;
    if (v.size() < 2) return false;
    const double m = double(v.size());
    mu.fill(0); sd.fill(0); w.fill(0); b = 0;
    for (const auto* s : v) { const auto x = toArray(s->features); for (std::size_t j = 0; j < n; ++j) mu[j] += x[j] / m; b += s->actual_f1 / m; }
    for (const auto* s : v) { const auto x = toArray(s->features); for (std::size_t j = 0; j < n; ++j) sd[j] += (x[j] - mu[j]) * (x[j] - mu[j]) / m; }
    for (std::size_t j = 0; j < n; ++j) sd[j] = sd[j] > 1e-18 ? std::sqrt(sd[j]) : 1.0;   // constant feature: weight stays 0
    std::array<std::array<double, n>, n> A{};
    std::array<double, n> Xty{};
    for (const auto* s : v) {
        const auto x = toArray(s->features);
        std::array<double, n> z;
        for (std::size_t j = 0; j < n; ++j) z[j] = (x[j] - mu[j]) / sd[j];
        for (std::size_t i = 0; i < n; ++i) { Xty[i] += z[i] * (s->actual_f1 - b); for (std::size_t j = 0; j < n; ++j) A[i][j] += z[i] * z[j]; }
    }
    for (std::size_t i = 0; i < n; ++i) A[i][i] += lambda;
    return solve(A, Xty, w);
}
}  // namespace

std::string ReliabilityCalibrator::fit(const std::vector<CalibSample>& samples, double lambda) {
    if (!(std::isfinite(lambda) && lambda > 0 && lambda <= 1e6)) return "ridge_lambda must be in (0, 1e6]";
    if (samples.size() < 2) return "need at least 2 samples";
    for (std::size_t i = 0; i < samples.size(); ++i)
        if (const auto e = validateSample(samples[i]); !e.empty()) return "sample " + std::to_string(i) + ": " + e;
    ReliabilityCalibrator next;
    std::map<std::string, std::vector<const CalibSample*>> by_role;
    std::vector<const CalibSample*> all;
    for (const auto& s : samples) { by_role[s.role].push_back(&s); all.push_back(&s); }
    if (!fitModel(all, lambda, next.pooled_.mu, next.pooled_.sd, next.pooled_.w, next.pooled_.b)) return "pooled fit failed";
    for (const auto& [role, v] : by_role) {
        if (v.size() < kMinRoleSamples) { next.per_role_[role] = next.pooled_; continue; }
        Model m;
        if (!fitModel(v, lambda, m.mu, m.sd, m.w, m.b)) return "fit failed for role " + role;
        next.per_role_[role] = m;
    }
    next.fitted_ = true;
    *this = std::move(next);
    return {};
}

bool ReliabilityCalibrator::predict(const std::string& role, const TrackFeatures& f, double& out) const {
    if (!fitted_ || !validRole(role) || !validateFeatures(f).empty()) return false;
    const auto it = per_role_.find(role);
    const Model& m = it != per_role_.end() ? it->second : pooled_;
    const auto x = toArray(f);
    double y = m.b;
    for (std::size_t j = 0; j < kNumCalibFeatures; ++j) y += m.w[j] * (x[j] - m.mu[j]) / m.sd[j];
    out = std::min(1.0, std::max(0.0, y));
    return std::isfinite(out);
}

LosoReport evaluateLoso(const std::vector<CalibSample>& samples, double lambda, double min_reliability) {
    LosoReport rep;
    auto fail = [&](std::string m) { rep.ok = false; rep.error = std::move(m); return rep; };
    if (!inRange(min_reliability, 0, 1)) return fail("min_reliability must be in [0,1]");
    if (samples.empty()) return fail("no samples");
    for (std::size_t i = 0; i < samples.size(); ++i)
        if (const auto e = validateSample(samples[i]); !e.empty()) return fail("sample " + std::to_string(i) + ": " + e);
    std::set<std::string> songs;
    for (const auto& s : samples) songs.insert(s.song_id);
    if (songs.size() < 2) return fail("need at least 2 distinct song_id values");

    struct Acc { std::size_t n = 0, over = 0, excl = 0; double abs_err = 0; };
    Acc total;
    std::map<std::string, Acc> roles;
    for (const auto& test_song : songs) {
        std::vector<CalibSample> train, test;
        LosoFold fold;
        fold.test_song = test_song;
        for (const auto& s : samples) (s.song_id == test_song ? test : train).push_back(s);
        for (const auto& song : songs) if (song != test_song) fold.train_songs.push_back(song);
        fold.train_samples = train.size();
        fold.test_samples = test.size();
        ReliabilityCalibrator cal;
        if (const auto e = cal.fit(train, lambda); !e.empty()) return fail("fold '" + test_song + "': " + e);
        for (const auto& s : test) {
            double p = 0;
            if (!cal.predict(s.role, s.features, p)) return fail("fold '" + test_song + "': predict failed");
            for (Acc* a : {&total, &roles[s.role]}) {
                ++a->n;
                a->abs_err += std::fabs(p - s.actual_f1);
                if (p - s.actual_f1 > kOverclaimMargin) ++a->over;
                if (p < min_reliability) ++a->excl;
            }
        }
        rep.folds.push_back(std::move(fold));
    }
    auto fin = [](const Acc& a) { return LosoStats{a.n, a.excl, a.n ? a.abs_err / double(a.n) : 0.0, a.n ? double(a.over) / double(a.n) : 0.0}; };
    rep.overall = fin(total);
    for (const auto& [r, a] : roles) rep.per_role[r] = fin(a);
    rep.ok = std::isfinite(rep.overall.mae) && std::isfinite(rep.overall.overclaim_rate);
    if (!rep.ok) rep.error = "non-finite result";
    return rep;
}

}  // namespace ai_arranger::aimt::ingest
