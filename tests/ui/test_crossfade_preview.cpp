// Crossfade preview engine: equal-power law, zero-allocation RT render, lock-free publish under TSan, hostile WAV input.
// All audio is SYNTHETIC_AUDIO generated in memory.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <new>
#include <thread>
#include <vector>

#include "ui/live/crossfade_preview_engine.h"

using namespace ai_arranger::ui::live;
namespace fs = std::filesystem;

static thread_local bool t_count = false;
static thread_local long t_allocs = 0;
void* operator new(std::size_t n) { if (t_count) ++t_allocs; if (void* p = std::malloc(n ? n : 1)) return p; throw std::bad_alloc(); }
void* operator new[](std::size_t n) { if (t_count) ++t_allocs; if (void* p = std::malloc(n ? n : 1)) return p; throw std::bad_alloc(); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static std::shared_ptr<ReferenceAudioBuffer> sine(uint32_t rate, std::size_t frames, float amp) {
    std::vector<float> l(frames), r(frames);
    for (std::size_t i = 0; i < frames; ++i) l[i] = r[i] = amp * float(std::sin(2.0 * 3.14159265358979 * 220.0 * double(i) / rate));
    std::string e;
    auto b = ReferenceAudioBuffer::fromPcm(rate, std::move(l), std::move(r), e);
    return b;
}

static std::vector<uint8_t> wav(uint16_t tag, uint16_t ch, uint32_t rate, uint16_t bits, const std::vector<uint8_t>& data, uint32_t data_size_field = 0xFFFFFFFFu) {
    std::vector<uint8_t> v;
    auto p32 = [&](uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i))); };
    auto p16 = [&](uint16_t x) { v.push_back(uint8_t(x)); v.push_back(uint8_t(x >> 8)); };
    v.insert(v.end(), {'R', 'I', 'F', 'F'}); p32(uint32_t(36 + data.size()));
    v.insert(v.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '}); p32(16);
    p16(tag); p16(ch); p32(rate); p32(rate * ch * bits / 8); p16(uint16_t(ch * bits / 8)); p16(bits);
    v.insert(v.end(), {'d', 'a', 't', 'a'}); p32(data_size_field == 0xFFFFFFFFu ? uint32_t(data.size()) : data_size_field);
    v.insert(v.end(), data.begin(), data.end());
    return v;
}

int main() {
    // ── equal power ──
    for (float m : {0.f, 0.1f, 0.25f, 0.5f, 0.75f, 0.9f, 1.f, -3.f, 7.f, std::numeric_limits<float>::quiet_NaN()}) {
        float o, d;
        CrossfadePreviewEngine::gains(m, o, d);
        CHECK(std::fabs(o * o + d * d - 1.f) < 1e-5f);
    }
    { float o, d; CrossfadePreviewEngine::gains(0.f, o, d); CHECK(o == 1.f && d == 0.f); CrossfadePreviewEngine::gains(1.f, o, d); CHECK(std::fabs(o) < 1e-6f && d == 1.f); }

    // ── balance clamping, NaN ignored ──
    { CrossfadePreviewEngine e; CHECK(e.balance() == 1.f); e.setBalance(-1); CHECK(e.balance() == 0.f); e.setBalance(9); CHECK(e.balance() == 1.f);
      e.setBalance(0.4f); e.setBalance(std::numeric_limits<float>::infinity()); e.setBalance(std::nanf("")); CHECK(e.balance() == 0.4f); }

    // ── default (no reference) == bit-exact MIDI passthrough at any balance ──
    {
        CrossfadePreviewEngine e;
        std::vector<float> mL(64), mR(64), oL(64), oR(64);
        for (int i = 0; i < 64; ++i) { mL[i] = 0.01f * float(i); mR[i] = -0.02f * float(i); }
        mL[3] = std::numeric_limits<float>::infinity();
        for (float b : {1.f, 0.f, 0.5f}) {
            e.setBalance(b);
            e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), 64);
            bool same = oL[3] == 0.f;
            for (int i = 0; i < 64; ++i) if (i != 3) same = same && oL[i] == mL[i] && oR[i] == mR[i];
            CHECK(same);
        }
    }

    // ── RT render: zero allocations, finite, correct blend, loop wrap ──
    {
        CrossfadePreviewEngine e;
        e.setSampleRate(48000);
        e.publishReference(sine(48000, 1000, 0.5f));   // short loop => many wraps per block set
        constexpr int N = 512;
        std::vector<float> mL(N, 0.25f), mR(N, 0.25f), oL(N), oR(N);
        long allocs = 0;
        for (float b : {0.f, 0.25f, 0.5f, 0.75f, 1.f, 0.3f, 0.9f, 0.f}) {   // includes slider ramp transitions
            e.setBalance(b);
            t_allocs = 0; t_count = true;
            for (int k = 0; k < 20; ++k) e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), N);
            t_count = false;
            allocs += t_allocs;
            for (int i = 0; i < N; ++i) CHECK(std::isfinite(oL[i]) && std::isfinite(oR[i]));
        }
        CHECK(allocs == 0);
        // settled balance 0: output is the reference alone, 1: MIDI alone
        e.setBalance(0.f); e.setPlayheadFrame(0);
        for (int k = 0; k < 3; ++k) e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), N);
        e.setPlayheadFrame(0);
        e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), N);
        const auto ref = sine(48000, 1000, 0.5f);
        bool orig = true;
        for (int i = 0; i < N; ++i) orig = orig && std::fabs(oL[i] - ref->left[std::size_t(i) % 1000]) < 1e-5f;
        CHECK(orig);                                             // wraps at frame 1000 without a seam
        CHECK(e.playheadFrame() == uint64_t(N));
        e.setBalance(1.f);
        for (int k = 0; k < 3; ++k) e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), N);
        CHECK(std::fabs(oL[N - 1] - 0.25f) < 1e-5f);
        // sample-rate mismatch and clear fall back to passthrough
        e.setSampleRate(44100); e.setBalance(0.f);
        e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), N);
        CHECK(oL[10] == 0.25f);
        e.setSampleRate(48000); e.publishReference(nullptr); CHECK(!e.hasReference());
        e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), N);
        CHECK(oL[10] == 0.25f);
        // playhead beyond the loop (stale seek) is wrapped, never read out of bounds
        e.publishReference(sine(48000, 1000, 0.5f));
        e.setPlayheadFrame(1ull << 40);
        e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), N);
        CHECK(e.playheadFrame() < 1000);
        // alias in-place and n<=0
        e.renderBlock(mL.data(), mR.data(), mL.data(), mR.data(), N);
        e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), 0);
    }

    // ── peaks ──
    {
        auto b = sine(48000, 48000, 0.5f);
        CHECK(b && b->peaks.size() == kPeakBins);
        float mx = 0; bool in = true;
        for (float p : b->peaks) { mx = std::max(mx, p); in = in && p >= 0.f && p <= 1.f; }
        CHECK(in && mx == 1.f);
        auto tiny = sine(48000, 10, 0.5f);                    // fewer frames than bins
        CHECK(tiny && tiny->peaks.size() == kPeakBins);
        auto silent = sine(48000, 100, 0.f);
        CHECK(silent && silent->peaks[0] == 0.f);
        std::string e;
        CHECK(!ReferenceAudioBuffer::fromPcm(48000, {}, {}, e));
        CHECK(!ReferenceAudioBuffer::fromPcm(48000, {0.f, std::nanf("")}, {0.f, 0.f}, e));
        CHECK(!ReferenceAudioBuffer::fromPcm(48000, {0.f, 1e9f}, {0.f, 0.f}, e));
        CHECK(!ReferenceAudioBuffer::fromPcm(100, {0.f}, {0.f}, e));
        CHECK(!ReferenceAudioBuffer::fromPcm(48000, {0.f}, {0.f, 0.f}, e));
    }

    // ── WAV loader: good + hostile ──
    {
        std::string e;
        std::vector<uint8_t> d16;
        for (int i = 0; i < 200; ++i) { const int16_t s = int16_t(i * 100); d16.push_back(uint8_t(s)); d16.push_back(uint8_t(s >> 8)); }
        auto good = wav(1, 1, 44100, 16, d16);
        auto b = ReferenceAudioBuffer::fromWavBytes(good.data(), good.size(), e);
        CHECK(b && b->num_frames == 200 && b->left == b->right);
        auto st = wav(1, 2, 44100, 16, d16);
        b = ReferenceAudioBuffer::fromWavBytes(st.data(), st.size(), e);
        CHECK(b && b->num_frames == 100);
        std::vector<uint8_t> d24(60, 0x40), d32(80, 0x20), df;
        const float one = 0.5f;
        for (int i = 0; i < 10; ++i) for (int k = 0; k < 4; ++k) df.push_back(reinterpret_cast<const uint8_t*>(&one)[k]);
        for (const auto& v : {wav(1, 1, 8000, 24, d24), wav(1, 2, 8000, 32, d32), wav(3, 1, 8000, 32, df)}) CHECK(ReferenceAudioBuffer::fromWavBytes(v.data(), v.size(), e));
        auto trunc = good; trunc.resize(trunc.size() - 3);                       CHECK(!ReferenceAudioBuffer::fromWavBytes(trunc.data(), trunc.size(), e));
        auto badsz = wav(1, 1, 44100, 16, d16, 0x7FFFFFF0u);                    CHECK(!ReferenceAudioBuffer::fromWavBytes(badsz.data(), badsz.size(), e));
        auto hdr = good; hdr.resize(20);                                        CHECK(!ReferenceAudioBuffer::fromWavBytes(hdr.data(), hdr.size(), e));
        auto nodata = wav(1, 1, 44100, 16, {});                                 CHECK(!ReferenceAudioBuffer::fromWavBytes(nodata.data(), nodata.size(), e));
        auto badtag = wav(2, 1, 44100, 16, d16);                                CHECK(!ReferenceAudioBuffer::fromWavBytes(badtag.data(), badtag.size(), e));
        auto ch3 = wav(1, 3, 44100, 16, d16);                                   CHECK(!ReferenceAudioBuffer::fromWavBytes(ch3.data(), ch3.size(), e));
        auto lowrate = wav(1, 1, 100, 16, d16);                                 CHECK(!ReferenceAudioBuffer::fromWavBytes(lowrate.data(), lowrate.size(), e));
        auto odd = d16; odd.pop_back();                                         auto oddw = wav(1, 1, 44100, 16, odd); CHECK(!ReferenceAudioBuffer::fromWavBytes(oddw.data(), oddw.size(), e));
        std::vector<uint8_t> nan4; const float nanv = std::nanf(""); for (int k = 0; k < 4; ++k) nan4.push_back(reinterpret_cast<const uint8_t*>(&nanv)[k]);
        auto nanw = wav(3, 1, 44100, 32, nan4);                                 CHECK(!ReferenceAudioBuffer::fromWavBytes(nanw.data(), nanw.size(), e));
        std::vector<uint8_t> inf4; const float infv = std::numeric_limits<float>::infinity(); for (int k = 0; k < 4; ++k) inf4.push_back(reinterpret_cast<const uint8_t*>(&infv)[k]);
        auto infw = wav(3, 1, 44100, 32, inf4);                                 CHECK(!ReferenceAudioBuffer::fromWavBytes(infw.data(), infw.size(), e));
        std::vector<uint8_t> big(std::size_t(8000) * 601 * 2);                  // 601 s at 8 kHz
        auto longw = wav(1, 1, 8000, 16, big);                                  CHECK(!ReferenceAudioBuffer::fromWavBytes(longw.data(), longw.size(), e));

        const fs::path dir = fs::temp_directory_path() / ("xfade_test_" + std::to_string(::getpid()));
        fs::create_directories(dir);
        { std::ofstream o(dir / "ok.wav", std::ios::binary); o.write(reinterpret_cast<const char*>(good.data()), std::streamsize(good.size())); }
        CHECK(ReferenceAudioBuffer::loadWav((dir / "ok.wav").string(), e));
        CHECK(!ReferenceAudioBuffer::loadWav((dir / "missing.wav").string(), e));
        CHECK(!ReferenceAudioBuffer::loadWav(dir.string(), e));                  // a directory is not a regular file
        { std::ofstream o(dir / "empty.wav"); } CHECK(!ReferenceAudioBuffer::loadWav((dir / "empty.wav").string(), e));
        { std::ofstream o(dir / "junk.wav", std::ios::binary); o << "not a wav file at all, just text"; } CHECK(!ReferenceAudioBuffer::loadWav((dir / "junk.wav").string(), e));
        { std::ofstream o(dir / "huge.wav", std::ios::binary); o.seekp(std::streamoff(kMaxReferenceFileBytes)); o.put('x'); }   // sparse > cap
        CHECK(!ReferenceAudioBuffer::loadWav((dir / "huge.wav").string(), e));
        std::error_code ec;
        fs::remove_all(dir, ec);
    }

    // ── concurrent UI publish/slider/seek vs audio render (run under TSan) ──
    {
        CrossfadePreviewEngine e;
        e.setSampleRate(48000);
        std::atomic<bool> stop{false};
        std::thread ui([&] {
            for (int i = 0; i < 300; ++i) {
                e.publishReference(i % 7 == 6 ? nullptr : sine(48000, 500 + std::size_t(i % 5) * 300, 0.4f));
                e.setBalance(float(i % 11) / 10.f);
                e.setPlayheadFrame(uint64_t(i) * 37);
                (void)e.peaksSnapshot();
            }
            stop = true;
        });
        std::vector<float> mL(256, 0.1f), mR(256, 0.1f), oL(256), oR(256);
        bool finite = true;
        long blocks = 0;
        while (!stop.load() || blocks < 50) {
            e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), 256);
            for (int i = 0; i < 256; ++i) finite = finite && std::isfinite(oL[i]) && std::isfinite(oR[i]);
            ++blocks;
        }
        ui.join();
        CHECK(finite);
    }

    std::printf(g_fail ? "FAILED (%d)\n" : "OK\n", g_fail);
    return g_fail ? 1 : 0;
}
