#include "dsp/audio_analyzer.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace ai_arranger::aimt::dsp {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr std::size_t kFft = 2048;
constexpr std::size_t kHop = 1024;
constexpr std::size_t kMelBands = 26;

double fin(double v) { return std::isfinite(v) ? (v == 0 ? 0.0 : v) : 0.0; }  // also folds -0 to 0

// In-place iterative radix-2 FFT (size must be a power of two).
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
            std::complex<double> w(1, 0);
            for (std::size_t k = 0; k < len / 2; ++k) {
                const auto u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

double hz2mel(double f) { return 2595.0 * std::log10(1.0 + f / 700.0); }
double mel2hz(double m) { return 700.0 * (std::pow(10.0, m / 2595.0) - 1.0); }

double percentile(std::vector<double> v, double q) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[std::size_t(q * double(v.size() - 1))];
}

struct Spectral {
    std::vector<double> avg_power;  // kFft/2+1 bins, mean over frames
    std::vector<double> frame_noise;  // per-frame noise floor power (median bin * bins)
    std::vector<double> frame_total;  // per-frame total power
    std::array<double, kNumMfcc> mfcc{};
};

Spectral spectrum(const std::vector<float>& x, uint32_t sr) {
    const std::size_t bins = kFft / 2 + 1;
    Spectral s;
    s.avg_power.assign(bins, 0.0);
    std::vector<double> win(kFft);
    for (std::size_t i = 0; i < kFft; ++i) win[i] = 0.5 - 0.5 * std::cos(2.0 * kPi * double(i) / double(kFft));

    // Triangular mel filterbank over 20 Hz .. min(8 kHz, Nyquist).
    const double fhi = std::min(8000.0, sr / 2.0);
    const double mlo = hz2mel(20.0), mhi = hz2mel(fhi);
    std::vector<double> edge_bin(kMelBands + 2);
    for (std::size_t m = 0; m < kMelBands + 2; ++m)
        edge_bin[m] = mel2hz(mlo + (mhi - mlo) * double(m) / double(kMelBands + 1)) * double(kFft) / sr;
    std::vector<std::vector<double>> fb(kMelBands, std::vector<double>(bins, 0.0));
    for (std::size_t m = 0; m < kMelBands; ++m) {
        const double l = edge_bin[m], c = edge_bin[m + 1], r = edge_bin[m + 2];
        for (std::size_t k = 0; k < bins; ++k) {
            const double b = double(k);
            if (b > l && b <= c && c > l) fb[m][k] = (b - l) / (c - l);
            else if (b > c && b < r && r > c) fb[m][k] = (r - b) / (r - c);
        }
    }

    const std::size_t n = x.size();
    // Zero-padded final frame whenever a tail remains, so no sample is silently dropped.
    const std::size_t frames = n <= kFft ? 1 : 1 + (n - kFft + kHop - 1) / kHop;
    std::vector<std::complex<double>> buf(kFft);
    std::vector<double> p(bins), mel(kMelBands);
    for (std::size_t f = 0; f < frames; ++f) {
        const std::size_t off = f * kHop;
        for (std::size_t i = 0; i < kFft; ++i)
            buf[i] = (off + i < n) ? double(x[off + i]) * win[i] : 0.0;
        fft(buf);
        double total = 0;
        for (std::size_t k = 0; k < bins; ++k) {
            p[k] = std::norm(buf[k]) / double(kFft);
            s.avg_power[k] += p[k];
            total += p[k];
        }
        std::vector<double> sorted(p.begin() + 1, p.end());
        std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
        s.frame_noise.push_back(sorted[sorted.size() / 2] * double(sorted.size()));
        s.frame_total.push_back(total);
        for (std::size_t m = 0; m < kMelBands; ++m) {
            double e = 0;
            for (std::size_t k = 0; k < bins; ++k) e += fb[m][k] * p[k];
            mel[m] = std::log(std::max(e, 1e-10));
        }
        for (std::size_t c = 0; c < kNumMfcc; ++c) {  // DCT-II
            double acc = 0;
            for (std::size_t m = 0; m < kMelBands; ++m)
                acc += mel[m] * std::cos(kPi * double(c) * (double(m) + 0.5) / double(kMelBands));
            s.mfcc[c] += acc;
        }
    }
    for (auto& v : s.avg_power) v /= double(frames);
    for (auto& v : s.mfcc) v /= double(frames);
    return s;
}

double bandEnergy(const std::vector<double>& p, uint32_t sr, double lo, double hi) {
    double e = 0;
    const double nyq = sr / 2.0;
    for (std::size_t k = 1; k < p.size(); ++k) {  // bin 0 (DC) excluded
        const double f = double(k) * sr / double(kFft);
        if (f >= lo && f < hi && f <= nyq) e += p[k];
    }
    return e;
}

}  // namespace

std::vector<std::string> flagNames(uint32_t flags) {
    static const char* const names[] = {"TOO_SHORT", "SILENT_OR_DC", "CLIPPING",
                                        "LOOP_WRAP_CLICK", "LOW_SNR", "LOW_MUD_MASKING"};
    std::vector<std::string> out;
    for (uint32_t i = 0; i < 6; ++i)
        if (flags & (1u << i)) out.emplace_back(names[i]);
    return out;
}

AudioQualityReport analyze(const WavAudio& a) {
    AudioQualityReport r;
    const std::vector<float>& x = a.mono;
    const std::size_t n = x.size();
    r.sample_rate = a.sample_rate;
    r.channels = a.channels;
    r.num_frames = n;
    if (n == 0 || a.sample_rate == 0) {  // defensive: reader never produces this
        r.flags = kTooShort | kSilentOrDc;
        r.hard_reject = true;
        return r;
    }
    const double sr = a.sample_rate;
    r.duration_s = double(n) / sr;
    r.peak_abs = std::max(a.channel_peak[0], a.channel_peak[1]);

    double sum = 0, sq = 0;
    std::size_t zc = 0;
    for (std::size_t i = 0; i < n; ++i) {
        sum += x[i];
        sq += double(x[i]) * x[i];
        if (i && ((x[i] >= 0) != (x[i - 1] >= 0))) ++zc;
    }
    const double mean = sum / double(n), rms = std::sqrt(sq / double(n));
    r.dc_offset = mean;
    r.rms_dbfs = std::max(-180.0, 20.0 * std::log10(std::max(rms, 1e-9)));
    r.zero_crossing_rate = n > 1 ? double(zc) / double(n - 1) : 0;
    const double ac_rms = std::sqrt(std::max(0.0, sq / double(n) - mean * mean));
    const double ac_dbfs = 20.0 * std::log10(std::max(ac_rms, 1e-9));

    // Clipping (per channel, from the reader's statistics).
    r.clipped_ratio = a.total_samples ? double(a.clipped_samples) / double(a.total_samples) : 0;
    r.max_clipped_run = a.max_clipped_run;

    // Loop-wrap discontinuity: boundary step vs the typical sample-to-sample step.
    r.loop_boundary_step = std::fabs(double(x[n - 1]) - double(x[0]));
    double dsq = 0;
    for (std::size_t i = 1; i < n; ++i) {
        const double d = double(x[i]) - x[i - 1];
        dsq += d * d;
    }
    const double drms = n > 1 ? std::sqrt(dsq / double(n - 1)) : 0;
    r.loop_wrap_jump = r.loop_boundary_step / std::max(drms, 1e-6);

    // Envelope: 10 ms RMS window, 2.5 ms hop.
    const std::size_t win = std::max<std::size_t>(1, std::size_t(sr * 0.010));
    const std::size_t hop = std::max<std::size_t>(1, std::size_t(sr * 0.0025));
    std::vector<double> env;
    for (std::size_t off = 0; off + win <= n; off += hop) {
        double e = 0;
        for (std::size_t i = 0; i < win; ++i) e += double(x[off + i]) * x[off + i];
        env.push_back(std::sqrt(e / double(win)));
    }
    if (env.empty()) env.push_back(rms);
    const double hop_ms = 1000.0 * double(hop) / sr;
    std::size_t pk = std::size_t(std::max_element(env.begin(), env.end()) - env.begin());
    const double epk = env[pk];
    if (epk > 1e-9) {
        std::size_t t10 = 0, t90 = 0;
        while (t10 < pk && env[t10] < 0.1 * epk) ++t10;
        while (t90 < pk && env[t90] < 0.9 * epk) ++t90;
        r.attack_ms = double(t90 - t10) * hop_ms;
        std::size_t td = pk;  // time to fall 20 dB below peak; censored at end of file
        while (td < env.size() && env[td] > 0.1 * epk) ++td;
        r.decay_ms = double(td - pk) * hop_ms;
        const std::size_t span = env.size() - pk;
        std::vector<double> mid(env.begin() + std::ptrdiff_t(pk + span / 4),
                                env.begin() + std::ptrdiff_t(pk + std::max<std::size_t>(span * 3 / 4, span / 4 + 1)));
        if (mid.empty()) mid.push_back(env.back());
        r.sustain_ratio = std::min(1.0, percentile(mid, 0.5) / epk);
    }

    // Spectral descriptors.
    const Spectral s = spectrum(x, a.sample_rate);
    const double e_bb = bandEnergy(s.avg_power, a.sample_rate, 60, 8000);
    const double e_sub = bandEnergy(s.avg_power, a.sample_rate, 0, 60);
    if (e_bb > 1e-18) {
        r.low_mud_ratio = bandEnergy(s.avg_power, a.sample_rate, 60, 180) / e_bb;
        r.mid_clarity_ratio = bandEnergy(s.avg_power, a.sample_rate, 180, 4000) / e_bb;
    }
    if (e_bb + e_sub > 1e-18) r.sub_bass_ratio = e_sub / (e_bb + e_sub);
    double pw = 0, fw = 0, lsum = 0;
    const std::size_t bins = s.avg_power.size();
    for (std::size_t k = 1; k < bins; ++k) {
        const double pk2 = s.avg_power[k];
        pw += pk2;
        fw += pk2 * double(k) * sr / double(kFft);
        lsum += std::log(std::max(pk2, 1e-20));
    }
    if (pw > 1e-18) {
        r.spectral_centroid_hz = fw / pw;
        r.spectral_flatness = std::exp(lsum / double(bins - 1)) / (pw / double(bins - 1));
    }
    r.mfcc_mean = s.mfcc;

    // SNR: signal = mean frame power; noise = 10th-percentile of per-frame median-bin floor.
    double mean_total = 0;
    for (double t : s.frame_total) mean_total += t;
    mean_total /= double(s.frame_total.size());
    const double noise = percentile(s.frame_noise, 0.10);
    if (mean_total > 1e-12)
        r.snr_db = std::clamp(10.0 * std::log10(std::max(mean_total - noise, 1e-12) / std::max(noise, 1e-12)),
                              0.0, 120.0);

    // Flags.
    if (r.duration_s < kMinDurationS) r.flags |= kTooShort;
    const bool silent = ac_dbfs < kSilentAcRmsDbfs;
    if (silent) r.flags |= kSilentOrDc;
    if (r.clipped_ratio >= kClipRatioThreshold || r.max_clipped_run >= kClipRunThreshold) r.flags |= kClipping;
    if (!silent) {
        if (r.loop_boundary_step >= kWrapStepMin && r.loop_wrap_jump >= kWrapRatioMin) r.flags |= kLoopWrapClick;
        if (r.snr_db < kLowSnrDb) r.flags |= kLowSnr;
        if (r.low_mud_ratio >= kLowMudRatio) r.flags |= kLowMudMasking;
    }
    r.hard_reject = (r.flags & kHardRejectMask) != 0;

    // Never serialize NaN/Inf.
    for (double* v : {&r.duration_s, &r.peak_abs, &r.rms_dbfs, &r.dc_offset, &r.snr_db, &r.clipped_ratio,
                      &r.loop_boundary_step, &r.loop_wrap_jump, &r.attack_ms, &r.decay_ms, &r.sustain_ratio,
                      &r.low_mud_ratio, &r.sub_bass_ratio, &r.mid_clarity_ratio, &r.spectral_centroid_hz,
                      &r.spectral_flatness, &r.zero_crossing_rate})
        *v = fin(*v);
    for (auto& v : r.mfcc_mean) v = fin(v);
    return r;
}

}  // namespace ai_arranger::aimt::dsp
