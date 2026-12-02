#pragma once

// Original <-> MIDI equal-power crossfade preview (header-only, no JUCE, no other project dependency).
//
// Off-RT: ReferenceAudioBuffer (immutable PCM + precomputed waveform peaks) is built / loaded on a worker thread and
// published with publishReference(). RT: renderBlock() mixes the looping reference with the engine's MIDI bus using one
// atomic balance. renderBlock() takes no lock, allocates nothing, makes no syscall and never emits NaN/Inf.
//
// Publication: single-reader hazard pointer. The audio thread announces the buffer it is reading in hazard_; the
// publisher only frees a retired buffer that is neither current nor hazard_ (sequentially consistent, so no race).
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace ai_arranger::ui::live {

inline constexpr std::size_t kPeakBins = 512;
inline constexpr std::size_t kMaxReferenceFileBytes = 64u * 1024u * 1024u;
inline constexpr double kMaxReferenceSeconds = 600.0;
inline constexpr float kMaxReferenceSample = 1.0e6f;

struct ReferenceAudioBuffer {
    uint32_t sample_rate = 0;
    uint64_t num_frames = 0;
    std::vector<float> left, right;      // equal length; mono is duplicated
    std::vector<float> peaks;            // kPeakBins values in [0,1], normalised to the loudest bin
    uint64_t generation = 0;             // set by the engine at publish

    // Validates (finite samples, sane rate/length) and precomputes peaks. nullptr + error on failure.
    static std::shared_ptr<ReferenceAudioBuffer> fromPcm(uint32_t rate, std::vector<float> l, std::vector<float> r, std::string& err) {
        if (rate < 4000 || rate > 192000) { err = "sample rate outside [4000,192000]"; return nullptr; }
        if (l.empty() || l.size() != r.size()) { err = "empty or mismatched channels"; return nullptr; }
        if (double(l.size()) / rate > kMaxReferenceSeconds) { err = "audio longer than 600 s"; return nullptr; }
        auto b = std::make_shared<ReferenceAudioBuffer>();
        b->sample_rate = rate;
        b->num_frames = l.size();
        b->left = std::move(l);
        b->right = std::move(r);
        b->peaks.assign(kPeakBins, 0.f);
        const std::size_t n = b->left.size();
        float mx = 0.f;
        for (std::size_t i = 0; i < kPeakBins; ++i) {
            const std::size_t s = i * n / kPeakBins;
            const std::size_t e = std::min(n, std::max(s + 1, (i + 1) * n / kPeakBins));
            if (s >= n) break;
            float p = 0.f;
            for (std::size_t k = s; k < e; ++k) {
                const float a = std::fabs(b->left[k]), c = std::fabs(b->right[k]);
                if (!std::isfinite(a) || !std::isfinite(c) || a > kMaxReferenceSample || c > kMaxReferenceSample) { err = "NaN/Inf or absurd-magnitude sample"; return nullptr; }
                p = std::max(p, std::max(a, c));
            }
            b->peaks[i] = p;
            mx = std::max(mx, p);
        }
        if (mx > 0.f) for (auto& p : b->peaks) p /= mx;
        return b;
    }

    // RIFF/WAVE PCM16/24/32 or float32, mono/stereo. Fail-closed on anything malformed.
    static std::shared_ptr<ReferenceAudioBuffer> fromWavBytes(const uint8_t* d, std::size_t size, std::string& err) {
        auto u16 = [&](std::size_t o) { return uint32_t(d[o]) | uint32_t(d[o + 1]) << 8; };
        auto u32 = [&](std::size_t o) { return u16(o) | u16(o + 2) << 16; };
        if (size < 12 || size > kMaxReferenceFileBytes || std::memcmp(d, "RIFF", 4) != 0 || std::memcmp(d + 8, "WAVE", 4) != 0) { err = "not a RIFF/WAVE file"; return nullptr; }
        uint32_t tag = 0, ch = 0, rate = 0, align = 0, bits = 0;
        std::size_t doff = 0, dlen = 0;
        bool fmt = false, data = false;
        for (std::size_t pos = 12; pos + 8 <= size && !(fmt && data);) {
            const std::size_t csz = u32(pos + 4), body = pos + 8;
            if (csz > size - body) { err = "truncated chunk"; return nullptr; }
            if (std::memcmp(d + pos, "fmt ", 4) == 0) {
                if (csz < 16) { err = "short fmt chunk"; return nullptr; }
                tag = u16(body); ch = u16(body + 2); rate = u32(body + 4); align = u16(body + 12); bits = u16(body + 14); fmt = true;
            } else if (std::memcmp(d + pos, "data", 4) == 0) { doff = body; dlen = csz; data = true; }
            pos = body + csz + (csz & 1u);
        }
        if (!fmt || !data) { err = "missing fmt or data chunk"; return nullptr; }
        if ((tag != 1 && tag != 3) || ch < 1 || ch > 2 || !((tag == 1 && (bits == 16 || bits == 24 || bits == 32)) || (tag == 3 && bits == 32))) { err = "unsupported WAV format"; return nullptr; }
        const uint32_t bp = bits / 8;
        if (align != ch * bp || dlen % align != 0 || dlen == 0) { err = "inconsistent block alignment or empty data"; return nullptr; }
        if (rate < 4000 || rate > 192000) { err = "sample rate outside [4000,192000]"; return nullptr; }
        const std::size_t frames = dlen / align;
        if (double(frames) / rate > kMaxReferenceSeconds) { err = "audio longer than 600 s"; return nullptr; }
        std::vector<float> c0(frames), c1(frames);
        const uint8_t* p = d + doff;
        for (std::size_t i = 0; i < frames; ++i) {
            float v[2] = {0.f, 0.f};
            for (uint32_t c = 0; c < ch; ++c, p += bp) {
                const std::size_t o = std::size_t(p - d);
                if (tag == 3) { const uint32_t x = u32(o); std::memcpy(&v[c], &x, 4); }
                else if (bits == 16) v[c] = float(int16_t(u16(o))) / 32768.f;
                else if (bits == 24) v[c] = float(int32_t((uint32_t(d[o]) << 8) | (uint32_t(d[o + 1]) << 16) | (uint32_t(d[o + 2]) << 24)) >> 8) / 8388608.f;
                else v[c] = float(double(int32_t(u32(o))) / 2147483648.0);
            }
            c0[i] = v[0];
            c1[i] = ch == 2 ? v[1] : v[0];
        }
        return fromPcm(rate, std::move(c0), std::move(c1), err);
    }

    // O_RDONLY|O_NONBLOCK|O_CLOEXEC + fstat(S_ISREG): never blocks on a FIFO/device, never reads more than the cap.
    static std::shared_ptr<ReferenceAudioBuffer> loadWav(const std::string& path, std::string& err) {
        const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) { err = "cannot open file"; return nullptr; }
        struct stat st;
        if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { ::close(fd); err = "not a regular file"; return nullptr; }
        if (st.st_size <= 0 || std::size_t(st.st_size) > kMaxReferenceFileBytes) { ::close(fd); err = "file empty or exceeds the 64 MiB cap"; return nullptr; }
        std::vector<uint8_t> buf(std::size_t(st.st_size));
        std::size_t got = 0;
        while (got < buf.size()) {
            const ssize_t r = ::read(fd, buf.data() + got, buf.size() - got);
            if (r <= 0) break;
            got += std::size_t(r);
        }
        ::close(fd);
        if (got != buf.size()) { err = "read error or file changed while reading"; return nullptr; }
        return fromWavBytes(buf.data(), buf.size(), err);
    }
};

class CrossfadePreviewEngine {
public:
    static constexpr double kHalfPi = 1.57079632679489661923;

    // Equal power: orig^2 + midi^2 == 1 for any finite mix (clamped to [0,1]).
    static void gains(float mix, float& orig, float& midi) noexcept {
        const float m = std::isfinite(mix) ? std::min(1.f, std::max(0.f, mix)) : 1.f;
        orig = float(std::cos(double(m) * kHalfPi));
        midi = float(std::sin(double(m) * kHalfPi));
    }

    // Pure mix of one block with a linear ramp of the mix position from `from` to `to`. RT-safe (no state, no alloc).
    static void mixBuffersRT(const float* origL, const float* origR, const float* midiL, const float* midiR,
                             float* outL, float* outR, int n, float from, float to) noexcept {
        for (int i = 0; i < n; ++i) {
            float go, gm;
            gains(from + (to - from) * (float(i + 1) / float(n)), go, gm);
            const float a = origL[i] * go + midiL[i] * gm, b = origR[i] * go + midiR[i] * gm;
            outL[i] = std::isfinite(a) ? a : 0.f;
            outR[i] = std::isfinite(b) ? b : 0.f;
        }
    }

    CrossfadePreviewEngine() = default;
    CrossfadePreviewEngine(const CrossfadePreviewEngine&) = delete;
    CrossfadePreviewEngine& operator=(const CrossfadePreviewEngine&) = delete;

    // ── any thread ───────────────────────────────────────────────────
    void setBalance(float b) noexcept { if (std::isfinite(b)) balance_.store(std::min(1.f, std::max(0.f, b))); }
    float balance() const noexcept { return balance_.load(); }
    void setPlayheadFrame(uint64_t f) noexcept { playheadFrame_.store(f); }
    uint64_t playheadFrame() const noexcept { return playheadFrame_.load(); }

    // ── off-RT (UI / loader threads; serialised by an internal mutex that renderBlock never touches) ──
    void setSampleRate(double sr) noexcept { if (sr >= 4000 && sr <= 192000) sampleRate_.store(sr); }
    // nullptr clears the reference (MIDI-only passthrough). The playhead restarts at 0.
    void publishReference(std::shared_ptr<ReferenceAudioBuffer> b) {
        std::lock_guard<std::mutex> lk(mu_);
        if (b) b->generation = ++nextGen_;
        owned_.push_back(b);
        current_.store(b.get());
        latest_ = b;
        reclaimLocked();
    }
    std::vector<float> peaksSnapshot() const {
        std::lock_guard<std::mutex> lk(mu_);
        return latest_ ? latest_->peaks : std::vector<float>{};
    }
    bool hasReference() const noexcept { return current_.load() != nullptr; }

    // ── RT audio thread ──────────────────────────────────────────────
    // midiL/midiR: the engine's MIDI-rendered bus. out* may alias midi*. n <= 0 is a no-op.
    void renderBlock(const float* midiL, const float* midiR, float* outL, float* outR, int n) noexcept {
        if (n <= 0) return;
        const float target = balance_.load();
        const ReferenceAudioBuffer* ref = acquire();
        if (!ref || ref->sample_rate != uint32_t(sampleRate_.load() + 0.5)) {   // no/mismatched reference: Phase 7.1 MIDI-only passthrough
            for (int i = 0; i < n; ++i) {
                const float a = midiL[i], b = midiR[i];
                outL[i] = std::isfinite(a) ? a : 0.f;
                outR[i] = std::isfinite(b) ? b : 0.f;
            }
            hazard_.store(nullptr);
            lastGen_ = 0;
            rampFrom_ = target;
            return;
        }
        if (ref->generation != lastGen_) { lastGen_ = ref->generation; playheadFrame_.store(0); }
        const uint64_t len = ref->num_frames;
        uint64_t ph = playheadFrame_.load() % len;
        // Process in chunks (<= kChunk) through a stack scratch pair so the ramp/mix code stays allocation-free.
        constexpr int kChunk = 256;
        float oL[kChunk], oR[kChunk];
        int done = 0;
        while (done < n) {
            const int c = std::min(kChunk, n - done);
            for (int i = 0; i < c; ++i) {
                oL[i] = ref->left[ph];
                oR[i] = ref->right[ph];
                if (++ph == len) ph = 0;
            }
            const float f0 = rampFrom_ + (target - rampFrom_) * (float(done) / float(n));
            const float f1 = rampFrom_ + (target - rampFrom_) * (float(done + c) / float(n));
            mixBuffersRT(oL, oR, midiL + done, midiR + done, outL + done, outR + done, c, f0, f1);
            done += c;
        }
        rampFrom_ = target;
        playheadFrame_.store(ph);
        hazard_.store(nullptr);
    }

private:
    // Announce-then-validate; a publish between the two makes us retry once (bounded), then fall back to passthrough.
    const ReferenceAudioBuffer* acquire() noexcept {
        for (int k = 0; k < 2; ++k) {
            const ReferenceAudioBuffer* p = current_.load();
            hazard_.store(p);
            if (current_.load() == p) return p;
        }
        hazard_.store(nullptr);
        return nullptr;
    }
    void reclaimLocked() {
        const ReferenceAudioBuffer* cur = current_.load();
        const ReferenceAudioBuffer* hz = hazard_.load();
        owned_.erase(std::remove_if(owned_.begin(), owned_.end(),
                                    [&](const std::shared_ptr<ReferenceAudioBuffer>& s) { return s.get() != cur && s.get() != hz && s != latest_; }),
                     owned_.end());
        // A retired buffer still announced by the reader is kept until the next publish; `latest_` keeps UI snapshots valid.
    }

    std::atomic<float> balance_{1.0f};                       // 0 = Original, 1 = MIDI (default: MIDI only)
    std::atomic<uint64_t> playheadFrame_{0};
    std::atomic<double> sampleRate_{48000.0};
    std::atomic<const ReferenceAudioBuffer*> current_{nullptr}, hazard_{nullptr};
    mutable std::mutex mu_;                                  // publishers/UI only
    std::vector<std::shared_ptr<ReferenceAudioBuffer>> owned_;
    std::shared_ptr<ReferenceAudioBuffer> latest_;
    uint64_t nextGen_ = 0;
    uint64_t lastGen_ = 0;                                   // audio thread only
    float rampFrom_ = 1.0f;                                  // audio thread only
};

}  // namespace ai_arranger::ui::live
