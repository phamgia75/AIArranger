#include "dsp/beat_tracker.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace ai_arranger::aimt::dsp {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr std::size_t kFft = 1024;

// Same radix-2 as audio_analyzer.cpp (that one is file-local); kept separate to leave M1 untouched.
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

struct Flux { std::vector<double> all, low; };

// Centered frames (hop = 5 ms), Hann, log-magnitude positive flux. Frame count is ceil(n/hop)+1 and the
// signal is zero-padded on both sides, so neither the head nor the tail is dropped.
Flux spectralFlux(const std::vector<float>& x, std::size_t hop, uint32_t sr) {
    const std::size_t n = x.size(), frames = (n + hop - 1) / hop + 1, bins = kFft / 2 + 1;
    std::vector<double> win(kFft);
    for (std::size_t i = 0; i < kFft; ++i) win[i] = 0.5 - 0.5 * std::cos(2.0 * kPi * double(i) / double(kFft));
    const std::size_t low_hi = std::min<std::size_t>(bins, std::size_t(200.0 * kFft / sr) + 1);
    const std::size_t top = std::min<std::size_t>(bins, std::size_t(10000.0 * kFft / sr) + 1);
    Flux f;
    f.all.assign(frames, 0.0);
    f.low.assign(frames, 0.0);
    std::vector<double> prev(bins, 0.0), cur(bins);
    std::vector<std::complex<double>> buf(kFft);
    for (std::size_t t = 0; t < frames; ++t) {
        const long start = long(t * hop) - long(kFft / 2);
        for (std::size_t i = 0; i < kFft; ++i) {
            const long k = start + long(i);
            buf[i] = (k >= 0 && std::size_t(k) < n) ? win[i] * double(x[std::size_t(k)]) : 0.0;
        }
        fft(buf);
        for (std::size_t b = 0; b < bins; ++b) cur[b] = std::log1p(1000.0 * std::abs(buf[b]) / double(kFft));
        for (std::size_t b = 1; b < top; ++b) {
            const double d = std::max(0.0, cur[b] - prev[b]);
            f.all[t] += d;
            if (b < low_hi) f.low[t] += d;
        }
        prev = cur;
    }
    return f;
}

double mean(const std::vector<double>& v) {
    if (v.empty()) return 0;
    double s = 0;
    for (double d : v) s += d;
    return s / double(v.size());
}

BeatGrid none() { return BeatGrid{}; }

}  // namespace

BeatGrid trackBeats(const std::vector<float>& in, uint32_t sr) {
    if (sr < 4000 || sr > 192000) return none();
    const std::size_t cap = std::size_t(kBeatMaxSeconds * sr);
    std::vector<float> x(in.begin(), in.begin() + std::ptrdiff_t(std::min(in.size(), cap)));
    for (float& v : x) if (!std::isfinite(v)) v = 0.f;
    const double dur = double(x.size()) / sr;
    if (dur < kBeatMinSeconds) return none();

    const std::size_t hop = std::max<std::size_t>(1, sr / 200);
    const double fps = double(sr) / double(hop);
    const Flux fl = spectralFlux(x, hop, sr);
    const std::size_t N = fl.all.size();

    // Onset strength: detrend with a ~0.5 s moving mean, half-wave rectify.
    std::vector<double> o(N, 0.0);
    {
        const std::size_t h = std::max<std::size_t>(1, std::size_t(0.25 * fps));
        std::vector<double> cs(N + 1, 0.0);
        for (std::size_t i = 0; i < N; ++i) cs[i + 1] = cs[i] + fl.all[i];
        for (std::size_t i = 0; i < N; ++i) {
            const std::size_t lo = i > h ? i - h : 0, hi = std::min(N, i + h + 1);
            o[i] = std::max(0.0, fl.all[i] - (cs[hi] - cs[lo]) / double(hi - lo));
        }
    }
    double e0 = 0;
    for (double v : o) e0 += v * v;
    if (!(e0 > 1e-9) || !std::isfinite(e0)) return none();   // silent / featureless

    // Unbiased autocorrelation up to 4x the slowest period (for the comb sum).
    const std::size_t lmin = std::size_t(std::floor(fps * 60.0 / kMaxTempoBpm));
    const std::size_t lmax = std::size_t(std::ceil(fps * 60.0 / kMinTempoBpm));
    const std::size_t acf_len = std::min(N - 1, lmax * 4 + 2);
    std::vector<double> acf(acf_len + 1, 0.0);
    for (std::size_t L = 0; L <= acf_len; ++L) {
        double s = 0;
        for (std::size_t i = 0; i + L < N; ++i) s += o[i] * o[i + L];
        acf[L] = s / double(N - L) / (e0 / double(N));
    }
    // Comb score with octave prior; harmonic terms only where the lag exists in the data.
    auto at = [&](double lag) {   // linear interpolation
        const double c = std::min(lag, double(acf_len));
        const std::size_t i = std::size_t(c);
        const double fr = c - double(i);
        return i + 1 <= acf_len ? acf[i] * (1 - fr) + acf[i + 1] * fr : acf[i];
    };
    auto score = [&](double lag) {
        double s = 0, w = 0, wk = 1.0;
        for (int k = 1; k <= 4; ++k, wk *= 0.5)
            if (lag * k <= double(acf_len) && lag * k < double(N) / 2) { s += wk * at(lag * k); w += wk; }
        const double bpm = 60.0 * fps / lag;
        const bool pref = bpm >= kPreferredTempoLo && bpm <= kPreferredTempoHi;
        // shortcut: log-Gaussian octave prior (centre 115 BPM, sigma 0.6 oct) breaks half/double ties toward groove
        // tempi; a true 8th-note-dense 70 BPM piece may still be read as 140. Re-tune on real audio in a later slice.
        const double z = std::log2(bpm / 115.0) / 0.6;
        return w > 0 ? (pref ? 1.0 : 0.6) * std::exp(-0.5 * z * z) * s / w : 0.0;
    };
    std::size_t bestL = 0;
    double best = -1;
    for (std::size_t L = std::max<std::size_t>(lmin, 2); L <= lmax && L < acf_len; ++L) {
        const double s = score(double(L));
        if (s > best) { best = s; bestL = L; }
    }
    if (bestL == 0) return none();
    double P = double(bestL);   // parabolic refinement on the comb score
    {
        const double a = score(P - 1), b = score(P), c = score(P + 1), d = a - 2 * b + c;
        if (d < 0 && std::isfinite(d)) P += std::clamp(0.5 * (a - c) / d, -0.5, 0.5);
    }
    const double periodicity = std::clamp(at(P), 0.0, 1.0);
    if (!(periodicity >= kMinPeriodicity)) return none();
    const double bpm = std::clamp(60.0 * fps / P, kMinTempoBpm, kMaxTempoBpm);

    // Ellis-style DP beat tracker over the normalised onset envelope.
    double sd = std::sqrt(e0 / double(N));
    std::vector<double> on(N);
    for (std::size_t i = 0; i < N; ++i) on[i] = o[i] / sd;
    const long tlo = std::max(1L, long(std::floor(0.5 * P))), thi = long(std::ceil(2.0 * P));
    constexpr double kTight = 100.0;
    std::vector<double> C(N);
    std::vector<long> back(N, -1);
    for (std::size_t t = 0; t < N; ++t) {
        double bs = 0;
        long bi = -1;
        for (long tau = tlo; tau <= thi && tau <= long(t); ++tau) {
            const double r = std::log(double(tau) / P);
            const double v = C[t - std::size_t(tau)] - kTight * r * r;
            if (bi < 0 || v > bs) { bs = v; bi = long(t) - tau; }
        }
        C[t] = on[t] + (bi >= 0 && bs > 0 ? bs : 0.0);
        if (bi >= 0 && bs > 0) back[t] = bi;
    }
    std::size_t tail = N - 1;
    {
        double bv = -1;
        for (std::size_t t = N > std::size_t(thi) ? N - std::size_t(thi) : 0; t < N; ++t)
            if (C[t] > bv) { bv = C[t]; tail = t; }
    }
    std::vector<std::size_t> bf;
    for (long t = long(tail); t >= 0; t = back[std::size_t(t)]) {
        bf.push_back(std::size_t(t));
        if (back[std::size_t(t)] < 0) break;
    }
    std::reverse(bf.begin(), bf.end());

    BeatGrid g;
    const double lead = double(kFft / 4);   // flux peaks ~N/4 samples before the frame centre
    for (std::size_t t : bf) {
        const double s = std::max(0.0, double(t * hop) - lead) / sr;
        if (s < dur && (g.beats_s.empty() || s > g.beats_s.back())) g.beats_s.push_back(s);
    }
    if (g.beats_s.size() < 4) return none();
    g.tempo_bpm = bpm;

    // Downbeats: accent (broadband + low-band flux) per beat; pick meter and phase by contrast.
    const double ma = std::max(mean(fl.all), 1e-12), ml = std::max(mean(fl.low), 1e-12);
    std::vector<double> acc;
    for (double s : g.beats_s) {
        const long c = long(s * sr / double(hop));
        double m = 0;
        for (long t = std::max(0L, c - 3); t <= std::min(long(N) - 1, c + 3 + long(kFft / 4 / hop)); ++t)
            m = std::max(m, fl.all[std::size_t(t)] / ma + fl.low[std::size_t(t)] / ml);
        acc.push_back(m);
    }
    double bestContrast = -1;
    std::size_t bestNb = 4, bestPhase = 0;
    for (std::size_t nb : {std::size_t(4), std::size_t(3)}) {
        std::vector<double> sum(nb, 0.0), cnt(nb, 0.0);
        for (std::size_t i = 0; i < acc.size(); ++i) { sum[i % nb] += acc[i]; cnt[i % nb] += 1; }
        std::size_t ph = 0;
        double tot = 0;
        for (std::size_t p = 0; p < nb; ++p) {
            sum[p] /= cnt[p];
            tot += sum[p];
            if (sum[p] > sum[ph]) ph = p;
        }
        const double others = (tot - sum[ph]) / double(nb - 1);
        const double contrast = sum[ph] > 0 ? std::clamp((sum[ph] - others) / sum[ph], 0.0, 1.0) : 0.0;
        if (contrast > bestContrast + 1e-9) { bestContrast = contrast; bestNb = nb; bestPhase = ph; }
    }
    g.time_sig_num = uint8_t(bestNb);
    for (std::size_t i = bestPhase; i < g.beats_s.size(); i += bestNb) g.downbeats_s.push_back(g.beats_s[i]);
    g.confidence = std::clamp(0.8 * periodicity + 0.2 * bestContrast, 0.0, 1.0);
    if (!std::isfinite(g.confidence)) return none();
    return g;
}

}  // namespace ai_arranger::aimt::dsp
