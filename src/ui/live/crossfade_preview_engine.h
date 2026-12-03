#pragma once

// Original <-> MIDI equal-power crossfade preview (header-only, no JUCE, no other project dependency).
//
// Off-RT: ReferenceAudioBuffer (immutable PCM + precomputed waveform peaks) is built / loaded on a worker thread and
// published with publishBuffer() (by value: the engine validates it and owns an immutable snapshot). RT: renderBlock() mixes the looping reference with the engine's MIDI bus using one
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
#include <optional>
#include <string>
#include <vector>

namespace ai_arranger::ui::live {

inline constexpr std::size_t kPeakBins = 512;
inline constexpr std::size_t kMaxReferenceFileBytes = 64u * 1024u * 1024u;
inline constexpr double kMaxReferenceSeconds = 600.0;
inline constexpr uint64_t kMaxResampledFrames = 32u * 1000u * 1000u;   // 256 MB of stereo float: caps e.g. a 4 kHz -> 192 kHz upsample

// Plain value type: build it anywhere, then hand it BY VALUE to CrossfadePreviewEngine::publishBuffer(), which validates it
// and copies it into an immutable snapshot that only the engine owns. `peaks` is recomputed by the engine, never trusted.
struct ReferenceAudioBuffer {
    uint32_t sample_rate = 0;
    uint64_t num_frames = 0;
    std::vector<float> left, right;      // both exactly num_frames long; mono is duplicated
    std::vector<float> peaks;            // kPeakBins values in [0,1], normalised to the loudest bin

    // Empty string when valid, else the reason. Every sample must be finite and in [-1,1].
    static std::string validate(const ReferenceAudioBuffer& b, const std::atomic<bool>* cancel = nullptr) {
        if (b.sample_rate < 4000 || b.sample_rate > 192000) return "sample rate outside [4000,192000]";
        if (b.num_frames == 0) return "empty audio";
        if (b.left.size() != b.num_frames || b.right.size() != b.num_frames) return "channel length does not match num_frames";
        if (double(b.num_frames) / b.sample_rate > kMaxReferenceSeconds) return "audio longer than 600 s";
        for (std::size_t i = 0; i < b.left.size(); ++i) {
            if ((i & 0xFFFF) == 0 && cancel && cancel->load()) return "cancelled";
            if (!(std::fabs(b.left[i]) <= 1.0f) || !(std::fabs(b.right[i]) <= 1.0f)) return "NaN/Inf or sample outside [-1,1]";   // NaN fails <=
        }
        return {};
    }

    static void computePeaks(ReferenceAudioBuffer& b) {          // requires validate() == ""
        b.peaks.assign(kPeakBins, 0.f);
        const std::size_t n = b.left.size();
        float mx = 0.f;
        for (std::size_t i = 0; i < kPeakBins; ++i) {
            const std::size_t s = i * n / kPeakBins;
            const std::size_t e = std::min(n, std::max(s + 1, (i + 1) * n / kPeakBins));
            float p = 0.f;
            for (std::size_t k = s; k < e; ++k) p = std::max(p, std::max(std::fabs(b.left[k]), std::fabs(b.right[k])));
            b.peaks[i] = p;
            mx = std::max(mx, p);
        }
        if (mx > 0.f) for (auto& p : b.peaks) p /= mx;
    }

    // Off-RT linear-interpolation resample to `dst_rate` (so the RT callback never resamples, allocates or changes pitch).
    // Duration is preserved (frames = round(n*dst/src)); refused if the result would exceed kMaxResampledFrames.
    // shortcut: linear (not sinc) interpolation, mild HF roll-off on upsample/alias on downsample; fine for an A/B preview, upgrade if judged by ear.
    static std::optional<ReferenceAudioBuffer> resampled(const ReferenceAudioBuffer& b, uint32_t dst_rate, std::string& err,
                                                         const std::atomic<bool>* cancel = nullptr) {
        err = validate(b, cancel);
        if (!err.empty()) return std::nullopt;
        if (dst_rate < 4000 || dst_rate > 192000) { err = "target sample rate outside [4000,192000]"; return std::nullopt; }
        if (b.sample_rate == dst_rate) return b;
        const double ratio = double(b.sample_rate) / double(dst_rate);
        const double outd = std::floor(double(b.num_frames) / ratio + 0.5);
        if (outd < 1.0 || outd > double(kMaxResampledFrames)) { err = "resampled audio exceeds the frame cap"; return std::nullopt; }
        const std::size_t m = std::size_t(outd), n = b.left.size();
        std::vector<float> l(m), r(m);
        for (std::size_t i = 0; i < m; ++i) {
            if ((i & 0xFFFF) == 0 && cancel && cancel->load()) { err = "cancelled"; return std::nullopt; }
            const double pos = double(i) * ratio;
            const std::size_t i0 = std::min(n - 1, std::size_t(pos)), i1 = std::min(n - 1, i0 + 1);
            const float f = float(pos - double(i0));
            l[i] = std::min(1.f, std::max(-1.f, b.left[i0] + (b.left[i1] - b.left[i0]) * f));
            r[i] = std::min(1.f, std::max(-1.f, b.right[i0] + (b.right[i1] - b.right[i0]) * f));
        }
        return fromPcm(dst_rate, std::move(l), std::move(r), err, cancel);
    }

    static std::optional<ReferenceAudioBuffer> fromPcm(uint32_t rate, std::vector<float> l, std::vector<float> r, std::string& err,
                                                       const std::atomic<bool>* cancel = nullptr) {
        ReferenceAudioBuffer b;
        b.sample_rate = rate;
        b.num_frames = l.size();
        b.left = std::move(l);
        b.right = std::move(r);
        err = validate(b, cancel);
        if (!err.empty()) return std::nullopt;
        computePeaks(b);
        return b;
    }

    // RIFF/WAVE PCM16/24/32 or float32 (plain or WAVE_FORMAT_EXTENSIBLE), mono/stereo. Fail-closed on anything malformed.
    // Chunk parsing is bounded by the DECLARED RIFF size, not just the file size.
    static std::optional<ReferenceAudioBuffer> fromWavBytes(const uint8_t* d, std::size_t size, std::string& err,
                                                            const std::atomic<bool>* cancel = nullptr) {
        auto u16 = [&](std::size_t o) { return uint32_t(d[o]) | uint32_t(d[o + 1]) << 8; };
        auto u32 = [&](std::size_t o) { return u16(o) | u16(o + 2) << 16; };
        if (size < 12 || size > kMaxReferenceFileBytes || std::memcmp(d, "RIFF", 4) != 0 || std::memcmp(d + 8, "WAVE", 4) != 0) { err = "not a RIFF/WAVE file"; return std::nullopt; }
        const uint64_t riff_size = u32(4);
        if (riff_size < 4 || 8 + riff_size > size) { err = "RIFF size is inconsistent with the file size"; return std::nullopt; }
        const std::size_t end = std::size_t(8 + riff_size);        // container_end: nothing is read past it
        uint32_t tag = 0, ch = 0, rate = 0, align = 0, bits = 0, valid = 0;
        std::size_t doff = 0, dlen = 0;
        bool fmt = false, data = false;
        for (std::size_t pos = 12; pos < end;) {                    // walk the WHOLE declared container, then pos == end
            if (end - pos < 8) { err = "truncated chunk header inside the RIFF container"; return std::nullopt; }
            const std::size_t csz = u32(pos + 4), body = pos + 8;
            if (uint64_t{body} + csz + (csz & 1u) > end) { err = "chunk (with its RIFF pad byte) exceeds the container"; return std::nullopt; }
            if (std::memcmp(d + pos, "fmt ", 4) == 0) {
                if (fmt) { err = "duplicate fmt chunk"; return std::nullopt; }
                if (csz < 16) { err = "short fmt chunk"; return std::nullopt; }
                tag = u16(body); ch = u16(body + 2); rate = u32(body + 4); align = u16(body + 12); bits = u16(body + 14); fmt = true;
                valid = bits;
                if (tag == 0xFFFE) {                                 // WAVE_FORMAT_EXTENSIBLE: only the two standard subformats
                    if (csz < 40) { err = "short extensible fmt chunk"; return std::nullopt; }
                    const uint32_t cb = u16(body + 16);
                    if (cb < 22 || cb > csz - 18) { err = "bad extensible cbSize"; return std::nullopt; }
                    valid = u16(body + 18);
                    const uint32_t sub = u16(body + 24);
                    const uint8_t guid_tail[14]  /* GUID bytes 2..15 */ = {0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};
                    if ((sub != 1 && sub != 3) || std::memcmp(d + body + 26, guid_tail, 14) != 0) { err = "unsupported extensible subformat"; return std::nullopt; }
                    tag = sub;
                    // PCM: 1..container bits (left-aligned, e.g. 24 in 32); float: exactly 32
                    if (valid < 1 || valid > bits || (tag == 3 && valid != 32)) { err = "bad wValidBitsPerSample"; return std::nullopt; }
                }
            } else if (std::memcmp(d + pos, "data", 4) == 0) {
                if (data) { err = "duplicate data chunk"; return std::nullopt; }
                doff = body; dlen = csz; data = true;
            }
            pos = body + csz + (csz & 1u);
        }
        if (!fmt || !data) { err = "missing fmt or data chunk"; return std::nullopt; }
        if ((tag != 1 && tag != 3) || ch < 1 || ch > 2 || !((tag == 1 && (bits == 16 || bits == 24 || bits == 32)) || (tag == 3 && bits == 32))) { err = "unsupported WAV format"; return std::nullopt; }
        const uint32_t bp = bits / 8;
        if (align != ch * bp || dlen % align != 0 || dlen == 0) { err = "inconsistent block alignment or empty data"; return std::nullopt; }
        if (rate < 4000 || rate > 192000) { err = "sample rate outside [4000,192000]"; return std::nullopt; }
        const std::size_t frames = dlen / align;
        if (double(frames) / rate > kMaxReferenceSeconds) { err = "audio longer than 600 s"; return std::nullopt; }
        std::vector<float> c0(frames), c1(frames);
        const uint8_t* p = d + doff;
        for (std::size_t i = 0; i < frames; ++i) {
            if ((i & 0xFFFF) == 0 && cancel && cancel->load()) { err = "cancelled"; return std::nullopt; }
            float v[2] = {0.f, 0.f};
            for (uint32_t c = 0; c < ch; ++c, p += bp) {
                const std::size_t o = std::size_t(p - d);
                if (tag == 3) { const uint32_t x = u32(o); std::memcpy(&v[c], &x, 4); }
                else if (bits == 16) v[c] = float(int16_t(u16(o)) >> (16 - valid)) / float(1u << (valid - 1));
                else if (bits == 24) v[c] = float(int32_t((uint32_t(d[o]) << 8) | (uint32_t(d[o + 1]) << 16) | (uint32_t(d[o + 2]) << 24)) >> (32 - valid)) / float(1u << (valid - 1));
                else v[c] = float(double(int32_t(u32(o)) >> (32 - valid)) / double(1ull << (valid - 1)));   // valid == 32: exact /2^31
            }
            c0[i] = v[0];
            c1[i] = ch == 2 ? v[1] : v[0];
        }
        return fromPcm(rate, std::move(c0), std::move(c1), err, cancel);   // rejects NaN/Inf and |x| > 1 (float WAVs)
    }

    // O_RDONLY|O_NONBLOCK|O_CLOEXEC + fstat(S_ISREG): never blocks on a FIFO/device, never reads more than the cap.
    // `cancel` is polled between 1 MiB reads and during decode, so a superseded load stops promptly.
    static std::optional<ReferenceAudioBuffer> loadWav(const std::string& path, std::string& err, const std::atomic<bool>* cancel = nullptr) {
        const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) { err = "cannot open file"; return std::nullopt; }
        struct stat st;
        if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { ::close(fd); err = "not a regular file"; return std::nullopt; }
        if (st.st_size <= 0 || std::size_t(st.st_size) > kMaxReferenceFileBytes) { ::close(fd); err = "file empty or exceeds the 64 MiB cap"; return std::nullopt; }
        std::vector<uint8_t> buf(std::size_t(st.st_size));
        std::size_t got = 0;
        while (got < buf.size()) {
            if (cancel && cancel->load()) { ::close(fd); err = "cancelled"; return std::nullopt; }
            const ssize_t r = ::read(fd, buf.data() + got, std::min<std::size_t>(buf.size() - got, 1u << 20));
            if (r <= 0) break;
            got += std::size_t(r);
        }
        ::close(fd);
        if (got != buf.size()) { err = "read error or file changed while reading"; return std::nullopt; }
        return fromWavBytes(buf.data(), buf.size(), err, cancel);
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
    static bool isSupportedRate(double sr) noexcept { return std::isfinite(sr) && sr >= 4000.0 && sr <= 192000.0; }
    void setSampleRate(double sr) noexcept { if (isSupportedRate(sr)) sampleRate_.store(sr); }
    double sampleRate() const noexcept { return sampleRate_.load(); }
    // Transport sync: the reference only sounds while playing; every call restarts it from frame 0 (consumed by the RT thread,
    // so the audio thread stays the only writer of the playhead). Default true = standalone engine behaves as before.
    void resetPlayhead() noexcept { resetPending_.store(true); }
    void setPlaying(bool p) noexcept { playing_.store(p); resetPlayhead(); }
    bool playing() const noexcept { return playing_.load(); }
    // nullptr clears the reference (MIDI-only passthrough). The playhead restarts at 0.
    // Validates strictly (see ReferenceAudioBuffer::validate); an invalid buffer is NOT published and `err` says why.
    // The engine copies it into a fresh immutable snapshot with its own generation, so the caller keeps no handle to
    // anything the audio thread can read. The playhead restarts at 0.
    bool publishBuffer(ReferenceAudioBuffer b, std::string* err = nullptr) {
        const std::string e = ReferenceAudioBuffer::validate(b);
        if (!e.empty()) { if (err) *err = e; return false; }
        ReferenceAudioBuffer::computePeaks(b);
        std::lock_guard<std::mutex> lk(mu_);
        auto snap = std::shared_ptr<const PublishedSnapshot>(new PublishedSnapshot{std::move(b), ++nextGen_});
        owned_.push_back(snap);
        current_.store(snap.get());
        latest_ = std::move(snap);
        reclaimLocked();
        return true;
    }
    // MIDI-only passthrough again.
    void clearReference() {
        std::lock_guard<std::mutex> lk(mu_);
        current_.store(nullptr);
        latest_.reset();
        reclaimLocked();
    }
    std::vector<float> peaksSnapshot() const {
        std::lock_guard<std::mutex> lk(mu_);
        return latest_ ? latest_->buffer.peaks : std::vector<float>{};
    }
    bool hasReference() const noexcept { return current_.load() != nullptr; }
    uint32_t referenceRate() const {                         // 0 when none (off-RT)
        std::lock_guard<std::mutex> lk(mu_);
        return latest_ ? latest_->buffer.sample_rate : 0u;
    }

    // ── RT audio thread ──────────────────────────────────────────────
    // midiL/midiR: the engine's MIDI-rendered bus. out* may alias midi*. n <= 0 is a no-op.
    void renderBlock(const float* midiL, const float* midiR, float* outL, float* outR, int n) noexcept {
        renderBlock(midiL, midiR, outL, outR, n, playing_.load());
    }
    // `playing` comes from the caller (the host's single-word transport gate); the engine's own playing_ flag is not consulted.
    void renderBlock(const float* midiL, const float* midiR, float* outL, float* outR, int n, bool playing) noexcept {
        if (n <= 0) return;
        const float target = balance_.load();
        if (resetPending_.exchange(false)) playheadFrame_.store(0);
        const PublishedSnapshot* snap = playing ? acquire() : nullptr;   // stopped: Original bus silent, MIDI bus unchanged
        if (!snap || snap->buffer.num_frames == 0 || snap->buffer.sample_rate != uint32_t(sampleRate_.load() + 0.5)) {   // no/mismatched reference: Phase 7.1 MIDI-only passthrough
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
        const ReferenceAudioBuffer* ref = &snap->buffer;
        if (snap->generation != lastGen_) { lastGen_ = snap->generation; playheadFrame_.store(0); }
        const uint64_t len = ref->num_frames;     // > 0: publishBuffer rejects empty buffers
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
    // Immutable once built; owned only by the engine (publishers hold it via shared_ptr, the audio thread via hazard_).
    struct PublishedSnapshot { const ReferenceAudioBuffer buffer; const uint64_t generation; };

    const PublishedSnapshot* acquire() noexcept {
        for (int k = 0; k < 2; ++k) {
            const PublishedSnapshot* p = current_.load();
            hazard_.store(p);
            if (current_.load() == p) return p;
        }
        hazard_.store(nullptr);
        return nullptr;
    }
    void reclaimLocked() {
        const PublishedSnapshot* cur = current_.load();
        const PublishedSnapshot* hz = hazard_.load();
        owned_.erase(std::remove_if(owned_.begin(), owned_.end(),
                                    [&](const std::shared_ptr<const PublishedSnapshot>& s) { return s.get() != cur && s.get() != hz && s != latest_; }),
                     owned_.end());
        // A retired buffer still announced by the reader is kept until the next publish; `latest_` keeps UI snapshots valid.
    }

    std::atomic<float> balance_{1.0f};                       // 0 = Original, 1 = MIDI (default: MIDI only)
    std::atomic<uint64_t> playheadFrame_{0};
    std::atomic<bool> playing_{true}, resetPending_{false};
    std::atomic<double> sampleRate_{48000.0};
    std::atomic<const PublishedSnapshot*> current_{nullptr}, hazard_{nullptr};
    mutable std::mutex mu_;                                  // publishers/UI only
    std::vector<std::shared_ptr<const PublishedSnapshot>> owned_;
    std::shared_ptr<const PublishedSnapshot> latest_;
    uint64_t nextGen_ = 0;
    uint64_t lastGen_ = 0;                                   // audio thread only
    float rampFrom_ = 1.0f;                                  // audio thread only
};

}  // namespace ai_arranger::ui::live
