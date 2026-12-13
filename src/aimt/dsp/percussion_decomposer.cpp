#include "dsp/percussion_decomposer.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <limits>
#include <tuple>
#include <vector>

namespace ai_arranger::aimt::dsp {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kEps = 1e-12;

// Power-of-2 FFT size scaled to sample rate so window duration stays ~21-32 ms
// and bin spacing stays ~31-47 Hz/bin across 8..192 kHz (preserving 30-160 Hz Kick resolution).
std::size_t selectFftSize(uint32_t sample_rate) {
    if (sample_rate <= 12000) return 256;
    if (sample_rate <= 24000) return 512;
    if (sample_rate <= 50000) return 1024;
    if (sample_rate <= 100000) return 2048;
    return 4096;
}

constexpr double kBaselineSeconds = 0.25;
constexpr double kKickRefractoryS = 0.075;
constexpr double kSnareRefractoryS = 0.065;
constexpr double kHatRefractoryS = 0.045;
constexpr double kCoincidenceWindowS = 0.015;
constexpr double kSnareFlatnessMin = 0.15;
constexpr double kKickMinLowToMid = 0.60;
constexpr double kKickSnareLeakRatio = 3.5;
constexpr double kKickSnareLeakMaxFlatness = 0.30;
constexpr double kHatMaxDecayRatio = 0.40;
constexpr double kMadScale = 2.0;
constexpr double kBandEnergyGlobalFloor = 0.0015;  // rejects -28 dB bleed in absent bands
constexpr double kBandEnergyRelP95Floor = 0.020;   // rejects <-17 dB filter skirts relative to voice p95

// Iterative radix-2 FFT matching the proven STFT idiom in beat_tracker.cpp.
void fft(std::vector<std::complex<double>>& a) {
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const double ang = -2.0 * kPi / double(len);
        const std::complex<double> wl(std::cos(ang), std::sin(ang));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (std::size_t k = 0; k < len / 2; ++k) {
                const auto u = a[i + k];
                const auto v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

struct BinRange {
    std::size_t lo = 0;
    std::size_t hi = 0;
    bool empty() const { return lo >= hi; }
    std::size_t count() const { return empty() ? 0 : (hi - lo); }
};

BinRange makeBinRange(double lo_hz, double hi_hz, uint32_t sample_rate, std::size_t fft_size,
                      std::size_t bins, bool round_lo) {
    const double nyquist = 0.5 * double(sample_rate);
    const double hi_cap = std::min(hi_hz, 0.95 * nyquist);
    if (!(lo_hz < hi_cap)) return {};
    const double bin_hz = double(sample_rate) / double(fft_size);
    const long raw_lo = round_lo ? std::lround(lo_hz / bin_hz) : long(std::ceil(lo_hz / bin_hz));
    const std::size_t lo = std::clamp<std::size_t>(raw_lo > 1 ? std::size_t(raw_lo) : 1, 1, bins);
    const std::size_t hi = std::min<std::size_t>(bins, std::size_t(std::floor(hi_cap / bin_hz)) + 1);
    if (lo >= hi) return {};
    return {lo, hi};
}

double medianOf(std::vector<double>& scratch) {
    const std::size_t n = scratch.size();
    if (n == 0) return 0.0;
    const std::size_t mid = n / 2;
    std::nth_element(scratch.begin(), scratch.begin() + std::ptrdiff_t(mid), scratch.end());
    const double hi = scratch[mid];
    if ((n & 1u) != 0u) return hi;
    const double lo = *std::max_element(scratch.begin(), scratch.begin() + std::ptrdiff_t(mid));
    return 0.5 * (lo + hi);
}

double percentileOf(std::vector<double> vals, double q) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    const double pos = std::clamp(q, 0.0, 1.0) * double(vals.size() - 1);
    const std::size_t lo = std::size_t(std::floor(pos));
    const std::size_t hi = std::min(vals.size() - 1, lo + 1);
    const double frac = pos - double(lo);
    return vals[lo] * (1.0 - frac) + vals[hi] * frac;
}

struct CandidatePeak {
    std::size_t local_frame = 0;
    double onset_s = 0.0;
    double strength = 0.0;
    double threshold = 0.0;
    double peak_energy = 0.0;
    double low_to_mid_ratio = 0.0;
    double flatness = 0.0;
};

struct BandFeatures {
    std::vector<double> f_low;
    std::vector<double> f_body;
    std::vector<double> f_wire;
    std::vector<double> f_hi;
    std::vector<double> e_low;
    std::vector<double> e_mid_ref;
    std::vector<double> e_body;
    std::vector<double> e_mid_body;  // 280-2000 Hz: snare body/crack strictly above Kick's 140 Hz Hann sidelobe
    std::vector<double> e_wire;
    std::vector<double> e_hi;
    std::vector<double> e_total;
    std::vector<double> flatness;
    std::vector<double> centroid_hi;
    bool has_hat_band = false;
    double hat_min_centroid_hz = 0.0;
};

double localMax(const std::vector<double>& v, std::size_t idx, std::size_t lookahead) {
    if (v.empty() || idx >= v.size()) return 0.0;
    const std::size_t end = std::min(v.size(), idx + lookahead + 1);
    double m = v[idx];
    for (std::size_t i = idx + 1; i < end; ++i) m = std::max(m, v[i]);
    return m;
}

// Local time-domain transient onset refinement around a centered STFT flux peak.
// Because log-magnitude spectral flux peaks as a transient enters the right half of the
// Hann window, the true acoustic attack lies near [center - fft/4, center + fft/2 + hop].
// A band-appropriate 1-pole filter isolates the voice from simultaneous hits, and 1 ms
// sub-frame energy rise pinpoints the attack within a few milliseconds across 8..192 kHz.
double refineOnsetSeconds(const std::vector<float>& mono,
                          uint32_t sample_rate,
                          std::size_t global_frame,
                          std::size_t hop,
                          std::size_t fft_size,
                          PercussionVoice voice) {
    const std::size_t mono_n = mono.size();
    if (mono_n == 0 || sample_rate == 0) return 0.0;
    const std::size_t center = global_frame * hop;
    const std::size_t fallback_sample = std::min(mono_n - 1, center + fft_size / 4);
    const std::size_t back_pad = fft_size / 2 + hop;
    const std::size_t lo = center > back_pad ? (center - back_pad) : 0;
    const std::size_t tail_pad = std::max<std::size_t>(1, std::size_t(std::llround(0.010 * double(sample_rate))));
    const std::size_t hi = std::min(mono_n, center + fft_size / 2 + hop + tail_pad);
    if (hi <= lo + 2) return double(fallback_sample) / double(sample_rate);

    const std::size_t sub_n = std::max<std::size_t>(1, sample_rate / 1000);  // ~1 ms sub-frames
    const std::size_t num_subs = (hi - lo) / sub_n;
    if (num_subs < 3) return double(fallback_sample) / double(sample_rate);

    const std::size_t warmup = std::min(lo, std::size_t(std::llround(0.010 * double(sample_rate))));
    const std::size_t start_idx = lo - warmup;
    const std::size_t end_idx = lo + num_subs * sub_n;

    const double sr_d = double(sample_rate);
    const bool is_lpf = (voice == PercussionVoice::Kick);
    const double cutoff_hz = (voice == PercussionVoice::Kick)
                                 ? 200.0
                                 : (voice == PercussionVoice::Snare ? 500.0 : std::min(3500.0, 0.42 * sr_d));
    const double a = std::exp(-2.0 * kPi * cutoff_hz / sr_d);

    std::vector<double> sub_e(num_subs, 0.0);
    double y = 0.0;
    double prev_x = double(mono[start_idx]);
    for (std::size_t idx = start_idx; idx < end_idx; ++idx) {
        const double x = double(mono[idx]);
        if (is_lpf) {
            y = (1.0 - a) * x + a * y;
        } else {
            y = a * (y + x - prev_x);
            prev_x = x;
        }
        if (idx >= lo) {
            const std::size_t bin = (idx - lo) / sub_n;
            sub_e[bin] += y * y;
        }
    }
    for (double& e : sub_e) e /= double(sub_n);

    // Smooth 1 ms sub-frame energy slightly (5 ms for Kick to bridge 50-160 Hz zero-crossings;
    // 3 ms for Snare to suppress short-window noise variance at 8-11 kHz; 1 ms raw for crisp Hat).
    const std::size_t smooth_half = (voice == PercussionVoice::Kick) ? 2 : (voice == PercussionVoice::Snare ? 1 : 0);
    if (smooth_half > 0 && num_subs >= 2 * smooth_half + 1) {
        std::vector<double> smooth(num_subs, 0.0);
        for (std::size_t k = 0; k < num_subs; ++k) {
            const std::size_t wlo = k > smooth_half ? k - smooth_half : 0;
            const std::size_t whi = std::min(num_subs, k + smooth_half + 1);
            double s = 0.0;
            for (std::size_t j = wlo; j < whi; ++j) s += sub_e[j];
            smooth[k] = s / double(whi - wlo);
        }
        sub_e.swap(smooth);
    }

    // Track running pre-onset floor while ignoring decaying tails, and pick the FIRST genuine
    // rising crossing above floor + 15% of the local transient peak so mid-body noise spikes
    // can never pull the onset late.
    std::size_t peak_idx = 0;
    for (std::size_t k = 1; k < num_subs; ++k) {
        if (sub_e[k] > sub_e[peak_idx]) peak_idx = k;
    }
    const double peak_e = sub_e[peak_idx];
    if (!(peak_e > kEps)) return double(fallback_sample) / double(sample_rate);

    double run_min = sub_e[0];
    std::size_t onset_sub = peak_idx;
    for (std::size_t k = 1; k <= peak_idx; ++k) {
        if (sub_e[k] < run_min) {
            run_min = sub_e[k];
            continue;
        }
        const double thresh = run_min + 0.15 * (peak_e - run_min);
        if (sub_e[k] >= thresh && sub_e[k] > sub_e[k - 1]) {
            onset_sub = k;
            break;
        }
    }
    const std::size_t onset_sample = std::min(mono_n - 1, lo + onset_sub * sub_n);
    return double(onset_sample) / sr_d;
}

std::vector<CandidatePeak> pickBandPeaks(const std::vector<float>& mono,
                                         const std::vector<double>& flux,
                                         const std::vector<double>& energy,
                                         const std::vector<double>& low_ratio,
                                         const std::vector<double>& flatness,
                                         std::size_t f_begin,
                                         std::size_t hop,
                                         std::size_t fft_size,
                                         uint32_t sample_rate,
                                         double fps,
                                         PercussionVoice voice,
                                         double refractory_s,
                                         double abs_min_flux,
                                         double rel_peak_frac) {
    const std::size_t N = flux.size();
    if (N < 3) return {};

    // Detrend with a ~0.25 s moving median baseline and local median absolute deviation (MAD).
    const std::size_t half = std::max<std::size_t>(1, std::size_t(std::llround(0.5 * kBaselineSeconds * fps)));
    std::vector<double> detrended(N, 0.0);
    std::vector<double> local_mad(N, 0.0);
    std::vector<double> scratch;
    std::vector<double> devs;
    scratch.reserve(2 * half + 1);
    devs.reserve(2 * half + 1);

    for (std::size_t i = 0; i < N; ++i) {
        const std::size_t lo = i > half ? i - half : 0;
        const std::size_t hi = std::min(N, i + half + 1);
        scratch.assign(flux.begin() + std::ptrdiff_t(lo), flux.begin() + std::ptrdiff_t(hi));
        const double med = medianOf(scratch);
        detrended[i] = std::max(0.0, flux[i] - med);
        devs.resize(hi - lo);
        for (std::size_t k = lo; k < hi; ++k) devs[k - lo] = std::abs(flux[k] - med);
        local_mad[i] = medianOf(devs);
    }

    // Collect raw positive local maxima above the absolute noise floor to calibrate delta_thresh.
    std::vector<double> raw_peaks;
    for (std::size_t i = 0; i < N; ++i) {
        const double v = detrended[i];
        if (v < abs_min_flux) continue;
        const bool ge_prev = (i == 0) || (v >= detrended[i - 1]);
        const bool gt_next = (i + 1 == N) || (v > detrended[i + 1]);
        if (ge_prev && gt_next) raw_peaks.push_back(v);
    }
    if (raw_peaks.empty()) return {};

    const double p98 = percentileOf(raw_peaks, 0.98);
    const double delta_thresh = std::max(abs_min_flux, rel_peak_frac * p98);
    const std::size_t refractory_frames = std::max<std::size_t>(1, std::size_t(std::ceil(refractory_s * fps)));

    std::vector<CandidatePeak> peaks;
    for (std::size_t i = 0; i < N; ++i) {
        const double v = detrended[i];
        const double thresh = delta_thresh + kMadScale * local_mad[i];
        if (!(v > thresh)) continue;
        const bool ge_prev = (i == 0) || (v >= detrended[i - 1]);
        const bool gt_next = (i + 1 == N) || (v > detrended[i + 1]);
        if (!(ge_prev && gt_next)) continue;

        const double e_peak = localMax(energy, i, 3);
        if (!(e_peak > kEps) || !std::isfinite(e_peak)) continue;

        const std::size_t global_frame = f_begin + i;
        const double onset_s = refineOnsetSeconds(mono, sample_rate, global_frame, hop, fft_size, voice);
        const CandidatePeak cand{
            i,
            onset_s,
            v,
            thresh,
            e_peak,
            low_ratio.empty() ? 0.0 : localMax(low_ratio, i, 2),
            flatness.empty() ? 0.0 : localMax(flatness, i, 2),
        };

        if (!peaks.empty() && i - peaks.back().local_frame < refractory_frames) {
            if (cand.strength > peaks.back().strength) peaks.back() = cand;
        } else {
            peaks.push_back(cand);
        }
    }
    return peaks;
}

uint8_t midiPitchForVoice(PercussionVoice voice) {
    switch (voice) {
        case PercussionVoice::Kick: return kKickMidiPitch;
        case PercussionVoice::Snare: return kSnareMidiPitch;
        case PercussionVoice::ClosedHat: return kClosedHatMidiPitch;
    }
    return kKickMidiPitch;
}

}  // namespace

PercussionDecomposition decomposePercussion(const std::vector<float>& mono,
                                            uint32_t sample_rate,
                                            const BeatGrid& grid,
                                            const PercussionDecomposeOptions& options) {
    PercussionDecomposition out;
    if (sample_rate < kPercMinSampleRate || sample_rate > kPercMaxSampleRate) return out;
    if (mono.empty()) return out;
    const double duration_s = double(mono.size()) / double(sample_rate);
    if (!std::isfinite(duration_s) || duration_s <= 0.0 || duration_s > kPercMaxSeconds + 1e-6) return out;

    // Reject non-finite samples or completely silent audio cleanly.
    float max_abs = 0.0f;
    for (float s : mono) {
        if (!std::isfinite(s)) return out;
        max_abs = std::max(max_abs, std::abs(s));
    }
    if (!(max_abs > 1e-6f)) return out;

    if (!std::isfinite(grid.tempo_bpm) || grid.tempo_bpm < kMinTempoBpm || grid.tempo_bpm > kMaxTempoBpm) return out;
    if (grid.time_sig_den != 4 || (grid.time_sig_num != 3 && grid.time_sig_num != 4)) return out;
    if (!std::isfinite(grid.confidence) || !(grid.confidence > 0.0 && grid.confidence <= 1.0)) return out;
    if (grid.downbeats_s.size() < 2) return out;
    if (options.max_bars == 0 || !std::isfinite(options.snap_tolerance_ratio) ||
        !(options.snap_tolerance_ratio > 0.0 && options.snap_tolerance_ratio <= 0.5)) {
        return out;
    }

    // Validate strictly increasing downbeat timestamps within [0, duration_s).
    for (std::size_t i = 0; i < grid.downbeats_s.size(); ++i) {
        const double t = grid.downbeats_s[i];
        if (!std::isfinite(t) || t < 0.0 || t >= duration_s) return out;
        if (i > 0 && !(t > grid.downbeats_s[i - 1])) return out;
    }

    // Anchor consecutive complete bars from BeatGrid::downbeats_s.
    const double expected_bar_s = double(grid.time_sig_num) * (60.0 / grid.tempo_bpm);
    std::vector<double> bar_bounds;
    bar_bounds.reserve(std::min<std::size_t>(grid.downbeats_s.size(), std::size_t(options.max_bars) + 1));
    bar_bounds.push_back(grid.downbeats_s[0]);
    for (std::size_t i = 1; i < grid.downbeats_s.size() && bar_bounds.size() - 1 < options.max_bars; ++i) {
        const double dt = grid.downbeats_s[i] - bar_bounds.back();
        if (dt >= 0.65 * expected_bar_s && dt <= 1.35 * expected_bar_s) {
            bar_bounds.push_back(grid.downbeats_s[i]);
        } else if (bar_bounds.size() == 1) {
            bar_bounds[0] = grid.downbeats_s[i];
        } else {
            break;
        }
    }
    if (bar_bounds.size() < 2) return out;
    const uint32_t complete_bars = uint32_t(bar_bounds.size() - 1);

    // Single-pass Hann-windowed STFT (scaled power-of-2 FFT size, hop ~ 5 ms) over the span covering all anchored bars.
    const std::size_t fft_size = selectFftSize(sample_rate);
    const std::size_t hop = std::max<std::size_t>(1, sample_rate / 200);
    const double fps = double(sample_rate) / double(hop);
    const std::size_t total_frames = (mono.size() + hop - 1) / hop + 1;
    const std::size_t bins = fft_size / 2 + 1;
    const std::size_t margin_frames = std::size_t(std::ceil(0.5 * fps)) + 8;

    const std::size_t first_bar_frame = std::size_t(std::max(0.0, bar_bounds.front() * double(sample_rate)) / double(hop));
    const std::size_t last_bar_frame = std::size_t(std::max(0.0, bar_bounds.back() * double(sample_rate)) / double(hop));
    const std::size_t f_begin = first_bar_frame > margin_frames ? (first_bar_frame - margin_frames) : 0;
    const std::size_t f_end = std::min(total_frames, last_bar_frame + margin_frames);
    if (f_end <= f_begin + 2) return out;
    const std::size_t N = f_end - f_begin;

    const BinRange kick_bins = makeBinRange(30.0, 160.0, sample_rate, fft_size, bins, false);
    const BinRange mid_ref_bins = makeBinRange(160.0, 1200.0, sample_rate, fft_size, bins, false);
    const BinRange snare_body_bins = makeBinRange(180.0, 2200.0, sample_rate, fft_size, bins, false);
    const BinRange snare_mid_body_bins = makeBinRange(280.0, 2000.0, sample_rate, fft_size, bins, false);
    const BinRange snare_wire_bins = makeBinRange(2000.0, 5500.0, sample_rate, fft_size, bins, true);
    const BinRange snare_flat_bins = makeBinRange(1800.0, 5500.0, sample_rate, fft_size, bins, true);
    const BinRange hat_bins = makeBinRange(5500.0, 12000.0, sample_rate, fft_size, bins, false);

    BandFeatures feat;
    feat.f_low.assign(N, 0.0);
    feat.f_body.assign(N, 0.0);
    feat.f_wire.assign(N, 0.0);
    feat.f_hi.assign(N, 0.0);
    feat.e_low.assign(N, 0.0);
    feat.e_mid_ref.assign(N, 0.0);
    feat.e_body.assign(N, 0.0);
    feat.e_mid_body.assign(N, 0.0);
    feat.e_wire.assign(N, 0.0);
    feat.e_hi.assign(N, 0.0);
    feat.e_total.assign(N, 0.0);
    feat.flatness.assign(N, 0.0);
    feat.centroid_hi.assign(N, 0.0);
    feat.has_hat_band = !hat_bins.empty();
    if (feat.has_hat_band) {
        const double hi_top = std::min(12000.0, 0.95 * 0.5 * double(sample_rate));
        feat.hat_min_centroid_hz = 5500.0 + 0.25 * std::max(0.0, hi_top - 5500.0);
    }

    std::vector<double> win(fft_size);
    for (std::size_t i = 0; i < fft_size; ++i) {
        win[i] = 0.5 - 0.5 * std::cos(2.0 * kPi * double(i) / double(fft_size));
    }

    const double bin_hz = double(sample_rate) / double(fft_size);
    const std::size_t mono_n = mono.size();
    std::vector<double> prev_log(bins, 0.0);
    std::vector<double> cur_log(bins, 0.0);
    std::vector<double> cur_pow(bins, 0.0);
    std::vector<std::complex<double>> buf(fft_size);

    for (std::size_t lt = 0; lt < N; ++lt) {
        const std::size_t gf = f_begin + lt;
        const long start = long(gf * hop) - long(fft_size / 2);
        for (std::size_t i = 0; i < fft_size; ++i) {
            const long k = start + long(i);
            buf[i] = (k >= 0 && std::size_t(k) < mono_n) ? win[i] * double(mono[std::size_t(k)]) : 0.0;
        }
        fft(buf);
        for (std::size_t b = 0; b < bins; ++b) {
            const double mag = std::abs(buf[b]) / double(fft_size);
            cur_pow[b] = mag * mag;
            cur_log[b] = std::log1p(1000.0 * mag);
            if (b >= 1) feat.e_total[lt] += cur_pow[b];
        }

        if (!kick_bins.empty()) {
            double fl = 0.0;
            double en = 0.0;
            for (std::size_t b = kick_bins.lo; b < kick_bins.hi; ++b) {
                fl += std::max(0.0, cur_log[b] - prev_log[b]);
                en += cur_pow[b];
            }
            feat.f_low[lt] = fl / double(kick_bins.count());
            feat.e_low[lt] = en;
        }
        if (!mid_ref_bins.empty()) {
            double en = 0.0;
            for (std::size_t b = mid_ref_bins.lo; b < mid_ref_bins.hi; ++b) en += cur_pow[b];
            feat.e_mid_ref[lt] = en;
        }
        if (!snare_body_bins.empty()) {
            double fl = 0.0;
            double en = 0.0;
            for (std::size_t b = snare_body_bins.lo; b < snare_body_bins.hi; ++b) {
                fl += std::max(0.0, cur_log[b] - prev_log[b]);
                en += cur_pow[b];
            }
            feat.f_body[lt] = fl / double(snare_body_bins.count());
            feat.e_body[lt] = en;
        }
        if (!snare_mid_body_bins.empty()) {
            double en = 0.0;
            for (std::size_t b = snare_mid_body_bins.lo; b < snare_mid_body_bins.hi; ++b) en += cur_pow[b];
            feat.e_mid_body[lt] = en;
        }
        if (!snare_wire_bins.empty()) {
            double fl = 0.0;
            double en = 0.0;
            for (std::size_t b = snare_wire_bins.lo; b < snare_wire_bins.hi; ++b) {
                fl += std::max(0.0, cur_log[b] - prev_log[b]);
                en += cur_pow[b];
            }
            feat.f_wire[lt] = fl / double(snare_wire_bins.count());
            feat.e_wire[lt] = en;
        }
        if (!snare_flat_bins.empty()) {
            double sum_p = 0.0;
            for (std::size_t b = snare_flat_bins.lo; b < snare_flat_bins.hi; ++b) sum_p += cur_pow[b];
            const double mean_p = sum_p / double(snare_flat_bins.count());
            if (mean_p > kEps) {
                const double floor_p = 1e-12 * mean_p;
                double sum_log = 0.0;
                for (std::size_t b = snare_flat_bins.lo; b < snare_flat_bins.hi; ++b) {
                    sum_log += std::log(std::max(cur_pow[b], floor_p));
                }
                const double geo = std::exp(sum_log / double(snare_flat_bins.count()));
                feat.flatness[lt] = std::clamp(geo / mean_p, 0.0, 1.0);
            }
        }
        if (feat.has_hat_band) {
            double fl = 0.0;
            double en = 0.0;
            double weighted_hz = 0.0;
            for (std::size_t b = hat_bins.lo; b < hat_bins.hi; ++b) {
                fl += std::max(0.0, cur_log[b] - prev_log[b]);
                en += cur_pow[b];
                weighted_hz += (double(b) * bin_hz) * cur_pow[b];
            }
            feat.f_hi[lt] = fl / double(hat_bins.count());
            feat.e_hi[lt] = en;
            if (en > kEps) feat.centroid_hi[lt] = weighted_hz / en;
        }

        prev_log.swap(cur_log);
    }

    const double global_max_e = *std::max_element(feat.e_total.begin(), feat.e_total.end());
    if (!(global_max_e > kEps) || !std::isfinite(global_max_e)) return out;
    const double band_abs_e_floor = kBandEnergyGlobalFloor * global_max_e;

    // Build gated per-band flux & energy curves.
    std::vector<double> kick_flux(N, 0.0);
    std::vector<double> low_ratio(N, 0.0);
    std::vector<double> snare_flux(N, 0.0);
    std::vector<double> snare_energy(N, 0.0);
    std::vector<double> hat_flux(N, 0.0);

    const std::size_t hat_peak_win = std::max<std::size_t>(1, std::size_t(std::llround(0.025 * fps)));
    const std::size_t hat_valley_lo = std::max<std::size_t>(hat_peak_win + 1, std::size_t(std::llround(0.030 * fps)));
    const std::size_t hat_valley_hi = std::max<std::size_t>(hat_valley_lo + 1, std::size_t(std::llround(0.080 * fps)));

    for (std::size_t lt = 0; lt < N; ++lt) {
        const double loc_e_low = localMax(feat.e_low, lt, 2);
        const double loc_e_mid = localMax(feat.e_mid_ref, lt, 2);
        const double r_low = loc_e_low / (loc_e_mid + kEps);
        low_ratio[lt] = r_low;
        if (loc_e_low >= band_abs_e_floor && r_low >= kKickMinLowToMid) {
            const double dominance = r_low / (r_low + 0.50);
            kick_flux[lt] = feat.f_low[lt] * dominance;
        }

        snare_energy[lt] = feat.e_body[lt] + feat.e_wire[lt];
        const double loc_flat = localMax(feat.flatness, lt, 2);
        const double loc_e_body = localMax(feat.e_body, lt, 2);
        const double loc_e_mid_body = localMax(feat.e_mid_body, lt, 2);
        const double loc_e_wire = localMax(feat.e_wire, lt, 2);
        const double loc_e_hi = localMax(feat.e_hi, lt, 2);
        if (loc_flat > kSnareFlatnessMin && loc_e_wire >= 0.4 * band_abs_e_floor &&
            (loc_e_body + loc_e_wire) >= band_abs_e_floor) {
            const bool pure_hat_bleed =
                feat.has_hat_band && (loc_e_hi > kEps) &&
                (loc_e_wire < 0.45 * loc_e_hi) &&
                ((loc_e_body < 0.04 * loc_e_hi) ||
                 (r_low > 1.5 && loc_e_mid_body < 0.03 * loc_e_low && loc_e_mid_body < 0.04 * loc_e_hi));
            if (!pure_hat_bleed) {
                const double flat_w = std::min(1.0, 0.35 + (loc_flat - kSnareFlatnessMin) / 0.35);
                const double combined_flux = 0.45 * feat.f_body[lt] + 0.55 * feat.f_wire[lt];
                snare_flux[lt] = combined_flux * flat_w;
            }
        }

        if (feat.has_hat_band && feat.f_hi[lt] > 0.0) {
            // Find strongest local high-band frame to inspect centroid and short decay ratio.
            std::size_t best_j = lt;
            double peak_hi = feat.e_hi[lt];
            double sum_hi = feat.e_hi[lt];
            double sum_wire = feat.e_wire[lt];
            const std::size_t pk_end = std::min(N, lt + hat_peak_win + 1);
            for (std::size_t j = lt + 1; j < pk_end; ++j) {
                if (feat.e_hi[j] > peak_hi) {
                    peak_hi = feat.e_hi[j];
                    best_j = j;
                }
                sum_hi += feat.e_hi[j];
                sum_wire += feat.e_wire[j];
            }
            const double cent = feat.centroid_hi[best_j];
            const double hi_density = sum_hi / double(hat_bins.count());
            const double wire_density = snare_wire_bins.empty() ? 0.0 : (sum_wire / double(snare_wire_bins.count()));
            if (peak_hi >= 0.35 * band_abs_e_floor && hi_density >= 0.35 * wire_density &&
                cent >= feat.hat_min_centroid_hz) {
                double decay_ratio = 0.0;
                if (lt + hat_valley_lo < N) {
                    const std::size_t v_end = std::min(N, lt + hat_valley_hi + 1);
                    double valley = std::numeric_limits<double>::infinity();
                    for (std::size_t j = lt + hat_valley_lo; j < v_end; ++j) {
                        valley = std::min(valley, feat.e_hi[j]);
                    }
                    decay_ratio = valley / peak_hi;
                }
                if (decay_ratio <= kHatMaxDecayRatio) {
                    hat_flux[lt] = feat.f_hi[lt];
                }
            }
        }
    }

    // Adaptive local peak picking per band, followed by per-band relative energy floor pruning.
    auto pruneWeakBleed = [](std::vector<CandidatePeak>& peaks) {
        if (peaks.size() < 2) return;
        std::vector<double> energies;
        energies.reserve(peaks.size());
        for (const auto& p : peaks) energies.push_back(p.peak_energy);
        const double e_p95 = percentileOf(std::move(energies), 0.95);
        const double min_e = kBandEnergyRelP95Floor * e_p95;
        peaks.erase(std::remove_if(peaks.begin(), peaks.end(),
                                   [min_e](const CandidatePeak& p) { return p.peak_energy < min_e; }),
                    peaks.end());
    };

    auto kick_peaks = pickBandPeaks(mono, kick_flux, feat.e_low, low_ratio, feat.flatness,
                                    f_begin, hop, fft_size, sample_rate, fps, PercussionVoice::Kick,
                                    kKickRefractoryS, 0.15, 0.14);
    auto snare_peaks = pickBandPeaks(mono, snare_flux, snare_energy, low_ratio, feat.flatness,
                                     f_begin, hop, fft_size, sample_rate, fps, PercussionVoice::Snare,
                                     kSnareRefractoryS, 0.12, 0.14);
    auto hat_peaks = feat.has_hat_band
                         ? pickBandPeaks(mono, hat_flux, feat.e_hi, low_ratio, feat.flatness,
                                         f_begin, hop, fft_size, sample_rate, fps, PercussionVoice::ClosedHat,
                                         kHatRefractoryS, 0.12, 0.14)
                         : std::vector<CandidatePeak>{};
    pruneWeakBleed(kick_peaks);
    pruneWeakBleed(snare_peaks);
    pruneWeakBleed(hat_peaks);

    // Cross-band coincidence suppression:
    // 1) Kick-only coincidence: strong Kick within +-15 ms with E_low/E_mid > 3.5 and low flatness
    //    suppresses false snare leak while preserving true simultaneous Kick+Snare hits.
    // 2) Kick+Hat coincidence: a coincident Closed Hi-Hat raises 1800-5500 Hz flatness via its lower
    //    skirt, so require positive Snare evidence (wire exceeding hat skirt OR clean 280-2000 Hz
    //    snare body above Kick's 140 Hz Hann sidelobe) rather than letting hat flatness defeat suppression.
    if (!kick_peaks.empty() && !snare_peaks.empty()) {
        std::vector<CandidatePeak> filtered_snare;
        filtered_snare.reserve(snare_peaks.size());
        for (const auto& sp : snare_peaks) {
            bool suppress = false;
            const CandidatePeak* coin_hat = nullptr;
            for (const auto& hp : hat_peaks) {
                if (std::abs(hp.onset_s - sp.onset_s) <= kCoincidenceWindowS) {
                    if (!coin_hat || hp.peak_energy > coin_hat->peak_energy) coin_hat = &hp;
                }
            }
            for (const auto& kp : kick_peaks) {
                if (std::abs(kp.onset_s - sp.onset_s) <= kCoincidenceWindowS) {
                    const double sp_e_wire = localMax(feat.e_wire, sp.local_frame, 3);
                    const double sp_e_hi = std::max(localMax(feat.e_hi, sp.local_frame, 3),
                                                    coin_hat ? coin_hat->peak_energy : 0.0);
                    const bool has_hat_skirt =
                        coin_hat != nullptr ||
                        (feat.has_hat_band && sp_e_hi >= band_abs_e_floor && sp_e_hi >= 1.5 * sp_e_wire);
                    if (has_hat_skirt) {
                        const double sp_e_mid_body = localMax(feat.e_mid_body, sp.local_frame, 3);
                        const double kp_e_low = std::max(localMax(feat.e_low, sp.local_frame, 3), kp.peak_energy);
                        const bool wire_exceeds_hat_skirt = (sp_e_wire >= 0.50 * sp_e_hi);
                        const bool clean_mid_body_present =
                            (sp_e_mid_body >= 0.03 * kp_e_low) && (sp_e_mid_body >= 0.04 * sp_e_hi);
                        if (!wire_exceeds_hat_skirt && !clean_mid_body_present) {
                            suppress = true;
                            break;
                        }
                    } else {
                        const double ratio = std::max(kp.low_to_mid_ratio, sp.low_to_mid_ratio);
                        if (ratio > kKickSnareLeakRatio && sp.flatness < kKickSnareLeakMaxFlatness) {
                            suppress = true;
                            break;
                        }
                    }
                }
            }
            if (!suppress) filtered_snare.push_back(sp);
        }
        snare_peaks.swap(filtered_snare);
    }

    // Compensate for BeatTracker's fixed 1024-sample STFT early bias at low sample rates (< 24 kHz)
    // ONLY when bar downbeats consistently precede acoustic onsets by a tight constant lag and
    // no acoustic onsets align near 0 ms (exact ground-truth BeatGrids are never shifted).
    const uint32_t steps_per_bar = uint32_t(grid.time_sig_num) * kPercStepsPerBeat;
    if (sample_rate < 24000 && (!kick_peaks.empty() || !snare_peaks.empty())) {
        const double nominal_step_s = (bar_bounds[1] - bar_bounds[0]) / double(steps_per_bar);
        const double near_tol_s = 0.25 * nominal_step_s;
        const double max_tracker_lag_s = std::min(0.95 * nominal_step_s, 0.85 * 1024.0 / double(sample_rate));
        if (max_tracker_lag_s > near_tol_s) {
            std::vector<double> anchor_onsets;
            anchor_onsets.reserve(kick_peaks.size() + snare_peaks.size());
            for (const auto& p : kick_peaks) anchor_onsets.push_back(p.onset_s);
            for (const auto& p : snare_peaks) anchor_onsets.push_back(p.onset_s);
            std::sort(anchor_onsets.begin(), anchor_onsets.end());

            std::size_t near_zero = 0;
            std::vector<double> lags;
            lags.reserve(bar_bounds.size());
            for (double db : bar_bounds) {
                bool has_near = false;
                double best_lag = -1.0;
                for (double o : anchor_onsets) {
                    const double d = o - db;
                    if (std::abs(d) <= near_tol_s) {
                        has_near = true;
                        break;
                    }
                    if (d > near_tol_s && d <= max_tracker_lag_s && (best_lag < 0.0 || d < best_lag)) {
                        best_lag = d;
                    }
                }
                if (has_near) ++near_zero;
                else if (best_lag > 0.0) lags.push_back(best_lag);
            }
            if (near_zero * 4 < bar_bounds.size() && lags.size() * 4 >= bar_bounds.size() * 3) {
                const double med_lag = percentileOf(lags, 0.50);
                const double iqr = percentileOf(lags, 0.75) - percentileOf(lags, 0.25);
                if (iqr <= 0.015 && bar_bounds.back() + med_lag < duration_s) {
                    for (double& db : bar_bounds) db += med_lag;
                }
            }
        }
    }

    // Grid-anchored 16th-note quantization across complete consecutive downbeat bars.
    const uint32_t bar_ticks = uint32_t(grid.time_sig_num) * kPercGridPpqn;
    const uint64_t total_ticks = uint64_t{complete_bars} * uint64_t{bar_ticks};

    auto quantizeVoice = [&](PercussionVoice voice, const std::vector<CandidatePeak>& peaks) {
        std::vector<PercussionHit> hits;
        hits.reserve(peaks.size());
        const uint8_t pitch = midiPitchForVoice(voice);
        const double first_step_s = (bar_bounds[1] - bar_bounds[0]) / double(steps_per_bar);
        const double first_tol_s = options.snap_tolerance_ratio * first_step_s;

        for (const auto& pk : peaks) {
            uint32_t bar = 0;
            uint32_t step = 0;
            if (pk.onset_s < bar_bounds.front()) {
                if (bar_bounds.front() - pk.onset_s > first_tol_s) continue;
                bar = 0;
                step = 0;
            } else {
                const auto it = std::upper_bound(bar_bounds.begin(), bar_bounds.end(), pk.onset_s);
                if (it == bar_bounds.begin() || it == bar_bounds.end()) continue;
                const std::size_t b = std::size_t(it - bar_bounds.begin() - 1);
                if (b >= complete_bars) continue;
                const double bar_start = bar_bounds[b];
                const double bar_end = bar_bounds[b + 1];
                const double step_s = (bar_end - bar_start) / double(steps_per_bar);
                if (!(step_s > 0.0)) continue;
                const double step_f = (pk.onset_s - bar_start) / step_s;
                const long nearest = std::lround(step_f);
                if (std::abs(step_f - double(nearest)) > options.snap_tolerance_ratio) continue;
                if (nearest < 0) continue;
                if (uint32_t(nearest) == steps_per_bar) {
                    bar = uint32_t(b + 1);
                    step = 0;
                } else if (uint32_t(nearest) < steps_per_bar) {
                    bar = uint32_t(b);
                    step = uint32_t(nearest);
                } else {
                    continue;
                }
            }
            if (bar >= complete_bars) continue;

            const uint64_t tick64 = uint64_t{bar} * uint64_t{bar_ticks} + uint64_t{step} * uint64_t{kPercTicksPer16th};
            if (tick64 + 1 >= total_ticks || tick64 > 0xFFFFFFFFull) continue;
            const uint32_t dur = uint32_t(std::min<uint64_t>(kPercNoteDurTicks, total_ticks - tick64));
            if (dur == 0) continue;

            const double ratio_conf = pk.threshold > kEps ? std::clamp(pk.strength / (2.0 * pk.threshold), 0.5, 1.0) : 0.5;
            const float conf = float(std::clamp(grid.confidence * ratio_conf, 0.01, 1.0));

            PercussionHit h;
            h.voice = voice;
            h.midi_pitch = pitch;
            h.bar = bar;
            h.step = step;
            h.tick = uint32_t(tick64);
            h.dur_ticks = dur;
            h.velocity = kPercVelMin;
            h.onset_s = pk.onset_s;
            h.peak_energy = pk.peak_energy;
            h.confidence = conf;
            hits.push_back(h);
        }

        // Deduplicate identical (bar, step, midi_pitch) collisions cleanly (keep strongest hit).
        std::sort(hits.begin(), hits.end(), [](const PercussionHit& a, const PercussionHit& b) {
            return std::tie(a.bar, a.step, a.midi_pitch, a.onset_s) <
                   std::tie(b.bar, b.step, b.midi_pitch, b.onset_s);
        });
        std::vector<PercussionHit> dedup;
        dedup.reserve(hits.size());
        for (const auto& h : hits) {
            if (!dedup.empty() && dedup.back().bar == h.bar && dedup.back().step == h.step &&
                dedup.back().midi_pitch == h.midi_pitch) {
                if (h.peak_energy > dedup.back().peak_energy) dedup.back() = h;
            } else {
                dedup.push_back(h);
            }
        }

        // Monotonic acoustic velocity mapping relative to band 95th-percentile peak energy e_p95.
        if (!dedup.empty()) {
            std::vector<double> energies;
            energies.reserve(dedup.size());
            for (const auto& h : dedup) energies.push_back(h.peak_energy);
            const double e_p95 = percentileOf(std::move(energies), 0.95);
            for (auto& h : dedup) {
                if (e_p95 > kEps && h.peak_energy > 0.0 && std::isfinite(h.peak_energy)) {
                    const double scaled = 38.0 + 82.0 * std::sqrt(h.peak_energy / e_p95);
                    h.velocity = uint8_t(std::clamp(int(std::lround(scaled)), int(kPercVelMin), int(kPercVelMax)));
                } else {
                    h.velocity = kPercVelMin;
                }
            }
        }
        return dedup;
    };

    auto kick_hits = quantizeVoice(PercussionVoice::Kick, kick_peaks);
    auto snare_hits = quantizeVoice(PercussionVoice::Snare, snare_peaks);
    auto hat_hits = quantizeVoice(PercussionVoice::ClosedHat, hat_peaks);

    out.ppqn = kPercGridPpqn;
    out.time_sig_num = grid.time_sig_num;
    out.time_sig_den = grid.time_sig_den;
    out.complete_bars = complete_bars;
    out.kick_count = uint32_t(kick_hits.size());
    out.snare_count = uint32_t(snare_hits.size());
    out.hat_count = uint32_t(hat_hits.size());

    out.hits.reserve(kick_hits.size() + snare_hits.size() + hat_hits.size());
    out.hits.insert(out.hits.end(), kick_hits.begin(), kick_hits.end());
    out.hits.insert(out.hits.end(), snare_hits.begin(), snare_hits.end());
    out.hits.insert(out.hits.end(), hat_hits.begin(), hat_hits.end());

    std::sort(out.hits.begin(), out.hits.end(), [](const PercussionHit& a, const PercussionHit& b) {
        return std::tie(a.tick, a.midi_pitch) < std::tie(b.tick, b.midi_pitch);
    });

    out.ok = !out.hits.empty();
    return out;
}

}  // namespace ai_arranger::aimt::dsp
