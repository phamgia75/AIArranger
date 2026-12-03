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
#include <optional>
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

static ReferenceAudioBuffer sine(uint32_t rate, std::size_t frames, float amp) {
    std::vector<float> l(frames), r(frames);
    for (std::size_t i = 0; i < frames; ++i) l[i] = r[i] = amp * float(std::sin(2.0 * 3.14159265358979 * 220.0 * double(i) / rate));
    std::string e;
    return ReferenceAudioBuffer::fromPcm(rate, std::move(l), std::move(r), e).value();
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
        e.publishBuffer(sine(48000, 1000, 0.5f));   // short loop => many wraps per block set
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
        const auto ref = std::make_shared<ReferenceAudioBuffer>(sine(48000, 1000, 0.5f));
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
        e.setSampleRate(48000); e.clearReference(); CHECK(!e.hasReference());
        e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), N);
        CHECK(oL[10] == 0.25f);
        // playhead beyond the loop (stale seek) is wrapped, never read out of bounds
        CHECK(e.publishBuffer(sine(48000, 1000, 0.5f)));
        e.setPlayheadFrame(1ull << 40);
        e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), N);
        CHECK(e.playheadFrame() < 1000);
        // alias in-place and n<=0
        e.renderBlock(mL.data(), mR.data(), mL.data(), mR.data(), N);
        e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), 0);
    }

    // ── peaks ──
    {
        auto b = std::make_optional(sine(48000, 48000, 0.5f));
        CHECK(b && b->peaks.size() == kPeakBins);
        float mx = 0; bool in = true;
        for (float p : b->peaks) { mx = std::max(mx, p); in = in && p >= 0.f && p <= 1.f; }
        CHECK(in && mx == 1.f);
        const auto tiny = sine(48000, 10, 0.5f);              // fewer frames than bins
        CHECK(tiny.peaks.size() == kPeakBins);
        const auto silent = sine(48000, 100, 0.f);
        CHECK(silent.peaks[0] == 0.f);
        std::string e;
        CHECK(!ReferenceAudioBuffer::fromPcm(48000, {}, {}, e));
        CHECK(!ReferenceAudioBuffer::fromPcm(48000, {0.f, std::nanf("")}, {0.f, 0.f}, e));
        CHECK(!ReferenceAudioBuffer::fromPcm(48000, {0.f, 1e9f}, {0.f, 0.f}, e));
        CHECK(!ReferenceAudioBuffer::fromPcm(48000, {0.f, 1.5f}, {0.f, 0.f}, e));
        CHECK(!ReferenceAudioBuffer::fromPcm(48000, {0.f, -1.5f}, {0.f, 0.f}, e));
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

        // ---- round 2: container size, WAVE_FORMAT_EXTENSIBLE, float sample range ----
        auto setRiff = [](std::vector<uint8_t> v, uint32_t x) { for (int i = 0; i < 4; ++i) v[4 + std::size_t(i)] = uint8_t(x >> (8 * i)); return v; };
        auto tinyRiff = setRiff(good, 4);                                       CHECK(!ReferenceAudioBuffer::fromWavBytes(tinyRiff.data(), tinyRiff.size(), e));   // fmt/data lie outside the declared container
        auto bigRiff = setRiff(good, uint32_t(good.size()) + 100);              CHECK(!ReferenceAudioBuffer::fromWavBytes(bigRiff.data(), bigRiff.size(), e));
        auto shortRiff = setRiff(good, 30);                                     CHECK(!ReferenceAudioBuffer::fromWavBytes(shortRiff.data(), shortRiff.size(), e)); // data chunk exceeds container
        auto zeroRiff = setRiff(good, 0);                                       CHECK(!ReferenceAudioBuffer::fromWavBytes(zeroRiff.data(), zeroRiff.size(), e));
        auto trailing = good; trailing.insert(trailing.end(), 17, 0x55);        CHECK(ReferenceAudioBuffer::fromWavBytes(trailing.data(), trailing.size(), e)); // bytes after the container are ignored

        auto ext = [&](uint16_t sub, uint16_t bits, uint16_t valid, uint16_t cb, int forge, const std::vector<uint8_t>& data) {
            std::vector<uint8_t> v;
            auto p32 = [&](uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i))); };
            auto p16 = [&](uint16_t x) { v.push_back(uint8_t(x)); v.push_back(uint8_t(x >> 8)); };
            v.insert(v.end(), {'R', 'I', 'F', 'F'}); p32(uint32_t(4 + 8 + 40 + 8 + data.size()));
            v.insert(v.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '}); p32(40);
            p16(0xFFFE); p16(1); p32(48000); p32(48000u * bits / 8); p16(uint16_t(bits / 8)); p16(bits);
            p16(cb); p16(valid); p32(4);
            const uint8_t tail[14] = {0, 0, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};
            p16(sub); v.insert(v.end(), tail, tail + 14);
            if (forge >= 0) v[v.size() - 1 - std::size_t(forge)] ^= 0x01;
            v.insert(v.end(), {'d', 'a', 't', 'a'}); p32(uint32_t(data.size()));
            v.insert(v.end(), data.begin(), data.end());
            return v;
        };
        std::vector<uint8_t> dd(64, 0x10), dfl;
        for (int i = 0; i < 16; ++i) for (int k = 0; k < 4; ++k) dfl.push_back(reinterpret_cast<const uint8_t*>(&one)[k]);
        { auto a = ext(1, 16, 16, 22, -1, dd);  CHECK(ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e)); }
        { auto a = ext(1, 24, 24, 22, -1, std::vector<uint8_t>(60, 0x20)); CHECK(ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e)); }
        { auto a = ext(1, 32, 32, 22, -1, dd);  CHECK(ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e)); }
        { auto a = ext(3, 32, 32, 22, -1, dfl); CHECK(ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e)); }
        { auto a = ext(1, 16, 16, 22, 0, dd);   CHECK(!ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e)); }     // forged GUID, last byte
        { auto a = ext(1, 16, 16, 22, 13, dd);  CHECK(!ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e)); }     // forged GUID, middle byte
        { auto a = ext(1, 16, 17, 22, -1, dd);  CHECK(!ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e)); }     // valid bits > container bits
        { auto a = ext(1, 16, 0, 22, -1, dd);   CHECK(!ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e)); }     // valid bits 0
        { auto a = ext(1, 32, 33, 22, -1, dd);  CHECK(!ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e)); }     // valid bits 33
        { auto a = ext(3, 32, 24, 22, -1, dfl); CHECK(!ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e)); }     // float must be 32 valid bits
        {   // 24-in-32 left-aligned PCM: the 8 unused low bits are ignored, normalisation is exact
            auto le = [](uint32_t x) { return std::vector<uint8_t>{uint8_t(x), uint8_t(x >> 8), uint8_t(x >> 16), uint8_t(x >> 24)}; };
            auto a = ext(1, 32, 24, 22, -1, le(0x4000005Au));  auto r = ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e);
            CHECK(r && r->left[0] == 0.5f);
            auto n = ext(1, 32, 24, 22, -1, le(0xC00000FFu));  r = ReferenceAudioBuffer::fromWavBytes(n.data(), n.size(), e);
            CHECK(r && r->left[0] == -0.5f);
            auto mn = ext(1, 32, 24, 22, -1, le(0x80000013u)); r = ReferenceAudioBuffer::fromWavBytes(mn.data(), mn.size(), e);
            CHECK(r && r->left[0] == -1.0f);
            auto mx = ext(1, 32, 24, 22, -1, le(0x7FFFFFFFu)); r = ReferenceAudioBuffer::fromWavBytes(mx.data(), mx.size(), e);
            CHECK(r && r->left[0] == float(8388607.0 / 8388608.0));
            auto v16 = ext(1, 16, 12, 22, -1, {0x34, 0x12});   r = ReferenceAudioBuffer::fromWavBytes(v16.data(), v16.size(), e);   // 12-in-16: 0x1234 >> 4 = 0x123
            CHECK(r && r->left[0] == float(0x123) / 2048.f);
        }
        {   // the WHOLE declared container is walked: a malformed chunk after fmt/data is still a malformed file
            auto withTail = [&](const std::vector<uint8_t>& tail) { auto v = good; v.insert(v.end(), tail.begin(), tail.end()); return setRiff(v, uint32_t(v.size() - 8)); };
            auto junk = [](uint32_t sz, std::size_t payload_bytes) {
                std::vector<uint8_t> c{'J', 'U', 'N', 'K', uint8_t(sz), uint8_t(sz >> 8), uint8_t(sz >> 16), uint8_t(sz >> 24)};
                c.insert(c.end(), payload_bytes, 0x7E);
                return c;
            };
            auto a = withTail(junk(1, 1));                                         CHECK(!ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e));   // 1-byte payload, no pad
            auto b = withTail({1, 2, 3, 4});                                       CHECK(!ReferenceAudioBuffer::fromWavBytes(b.data(), b.size(), e));   // < 8 bytes left: no chunk header
            auto c = withTail(junk(1, 2));                                         CHECK(ReferenceAudioBuffer::fromWavBytes(c.data(), c.size(), e));    // padded: reaches container_end exactly
            auto d = withTail(junk(0, 0));                                         CHECK(ReferenceAudioBuffer::fromWavBytes(d.data(), d.size(), e));    // empty chunk
            auto f = withTail(junk(100, 10));                                      CHECK(!ReferenceAudioBuffer::fromWavBytes(f.data(), f.size(), e));   // declares more than the container holds
            std::vector<uint8_t> dupd{'d', 'a', 't', 'a', 2, 0, 0, 0, 0, 0};
            auto g = withTail(dupd);                                               CHECK(!ReferenceAudioBuffer::fromWavBytes(g.data(), g.size(), e));   // duplicate data chunk
            auto h = good;                                                          // two VALID 16-byte fmt chunks, then data
            h.insert(h.begin() + 36, good.begin() + 12, good.begin() + 36);          // copy of the 24-byte fmt chunk right after the first
            h = setRiff(h, uint32_t(h.size() - 8));
            CHECK(!ReferenceAudioBuffer::fromWavBytes(h.data(), h.size(), e) && e.find("duplicate fmt") != std::string::npos);
            auto z = good; z.insert(z.begin() + 12, {'f', 'm', 't', ' ', 0, 0, 0, 0});   // zero-length fmt: its own failure, "short fmt"
            z = setRiff(z, uint32_t(z.size() - 8));
            CHECK(!ReferenceAudioBuffer::fromWavBytes(z.data(), z.size(), e) && e.find("short fmt") != std::string::npos);
        }
        {   // RIFF odd-length chunks need their pad byte inside the container
            const std::vector<uint8_t> three{0x00, 0x00, 0x40};
            auto nopad = wav(1, 1, 8000, 24, three);                              CHECK(!ReferenceAudioBuffer::fromWavBytes(nopad.data(), nopad.size(), e));   // data chunk last, pad missing
            auto padded = wav(1, 1, 8000, 24, three); padded.push_back(0);
            padded = setRiff(padded, uint32_t(padded.size() - 8));                CHECK(ReferenceAudioBuffer::fromWavBytes(padded.data(), padded.size(), e));
            auto padOutside = padded; padOutside = setRiff(padOutside, uint32_t(padded.size() - 9));   // pad byte is in the file but outside the container
            CHECK(!ReferenceAudioBuffer::fromWavBytes(padOutside.data(), padOutside.size(), e));
        }
        { auto a = ext(1, 16, 16, 65535, -1, dd); CHECK(!ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e)); }   // cbSize past the fmt chunk
        { auto a = ext(1, 16, 16, 21, -1, dd);  CHECK(!ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e)); }     // cbSize < 22
        { auto a = ext(3, 16, 16, 22, -1, dd);  CHECK(!ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e)); }     // float must be 32-bit
        { auto a = ext(7, 16, 16, 22, -1, dd);  CHECK(!ReferenceAudioBuffer::fromWavBytes(a.data(), a.size(), e)); }     // unknown subformat

        for (float v : {2.0f, -2.0f, 1e6f, -1e6f, 1.0001f}) {
            std::vector<uint8_t> f4(8); for (int k = 0; k < 4; ++k) f4[std::size_t(k)] = reinterpret_cast<const uint8_t*>(&v)[k];
            const float z = 0.f; for (int k = 0; k < 4; ++k) f4[4 + std::size_t(k)] = reinterpret_cast<const uint8_t*>(&z)[k];
            auto w = wav(3, 1, 44100, 32, f4);                                  CHECK(!ReferenceAudioBuffer::fromWavBytes(w.data(), w.size(), e));
        }
        for (float v : {1.0f, -1.0f}) {
            std::vector<uint8_t> f4(4); for (int k = 0; k < 4; ++k) f4[std::size_t(k)] = reinterpret_cast<const uint8_t*>(&v)[k];
            auto w = wav(3, 1, 44100, 32, f4);                                  CHECK(ReferenceAudioBuffer::fromWavBytes(w.data(), w.size(), e));
        }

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
                if (i % 7 == 6) e.clearReference(); else e.publishBuffer(sine(48000, 500 + std::size_t(i % 5) * 300, 0.4f));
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

    // ── publishBuffer: strict validation (nothing invalid is ever published) ──
    {
        CrossfadePreviewEngine e;
        std::string why;
        ReferenceAudioBuffer def;                                             // default-constructed: 0 frames, rate 0
        CHECK(!e.publishBuffer(def, &why) && !why.empty() && !e.hasReference());
        CHECK(!e.publishBuffer(ReferenceAudioBuffer{}) && !e.hasReference());
        auto good = sine(48000, 400, 0.5f);
        auto mism = good; mism.right.pop_back();                              CHECK(!e.publishBuffer(mism) && !e.hasReference());
        auto frames = good; frames.num_frames = 399;                          CHECK(!e.publishBuffer(frames) && !e.hasReference());
        auto zeroF = good; zeroF.num_frames = 0; zeroF.left.clear(); zeroF.right.clear(); CHECK(!e.publishBuffer(zeroF) && !e.hasReference());
        auto lo = good; lo.sample_rate = 3999;                                CHECK(!e.publishBuffer(lo) && !e.hasReference());
        auto hi = good; hi.sample_rate = 192001;                              CHECK(!e.publishBuffer(hi) && !e.hasReference());
        auto zr = good; zr.sample_rate = 0;                                   CHECK(!e.publishBuffer(zr) && !e.hasReference());
        for (float bad : {std::nanf(""), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), 1.0001f, -1.0001f, 2.f, 1e6f}) {
            auto l = good; l.left[7] = bad;                                   CHECK(!e.publishBuffer(l) && !e.hasReference());
            auto r = good; r.right[399] = bad;                                CHECK(!e.publishBuffer(r) && !e.hasReference());
        }
        auto edge = good; edge.left[0] = 1.0f; edge.right[1] = -1.0f;         CHECK(e.publishBuffer(edge) && e.hasReference());
        // a rejected buffer after a good one leaves the good one in place
        auto bad = good; bad.left[3] = std::nanf("");                          CHECK(!e.publishBuffer(bad) && e.hasReference());
        // caller-supplied peaks are never trusted
        auto liar = good; liar.peaks.assign(3, 99.f);                         CHECK(e.publishBuffer(liar));
        const auto pk = e.peaksSnapshot();
        CHECK(pk.size() == kPeakBins);
        for (float p : pk) CHECK(p >= 0.f && p <= 1.f);
        // the published snapshot is a copy: mutating the caller's value afterwards changes nothing audible
        e.setSampleRate(48000); e.setBalance(0.f);
        auto mine = sine(48000, 400, 0.5f);
        CHECK(e.publishBuffer(mine));
        std::fill(mine.left.begin(), mine.left.end(), 0.f);
        std::vector<float> mL(64, 0.f), mR(64, 0.f), oL(64), oR(64);
        e.setPlayheadFrame(0);
        for (int k = 0; k < 3; ++k) e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), 64);
        e.setPlayheadFrame(0); e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), 64);
        float en = 0; for (float x : oL) en += x * x;
        CHECK(en > 0.1f);
    }

    // ── republishing identical buffer VALUES from several threads while renderBlock runs (TSan/ASan) ──
    {
        CrossfadePreviewEngine e;
        e.setSampleRate(48000);
        const ReferenceAudioBuffer same = sine(48000, 700, 0.3f);
        std::atomic<bool> stop{false};
        std::atomic<int> ok{0};
        std::vector<std::thread> pubs;
        for (int t = 0; t < 3; ++t)
            pubs.emplace_back([&, t] {
                for (int i = 0; i < 300; ++i) {
                    ok += e.publishBuffer(same) ? 1 : 0;                       // identical value, fresh snapshot each time
                    if ((i + t) % 50 == 0) e.clearReference();
                    e.setBalance(float((i + t) % 11) / 10.f);
                    e.setPlayheadFrame(uint64_t(i) * 13);
                    (void)e.peaksSnapshot();
                }
            });
        std::thread watcher([&] { for (auto& p : pubs) p.join(); stop = true; });
        std::vector<float> mL(128, 0.1f), mR(128, 0.1f), oL(128), oR(128);
        bool finite = true;
        long blocks = 0;
        while (!stop.load() || blocks < 50) {
            e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), 128);
            for (int i = 0; i < 128; ++i) finite = finite && std::isfinite(oL[i]) && std::isfinite(oR[i]);
            ++blocks;
        }
        watcher.join();
        CHECK(finite && ok.load() == 900);
    }

    // ── cancellation: a pre-set flag stops a load before any decode ──
    {
        std::string e;
        std::atomic<bool> cancel{true};
        std::vector<uint8_t> d16(2000, 0x11);
        const auto w = wav(1, 1, 44100, 16, d16);
        CHECK(!ReferenceAudioBuffer::fromWavBytes(w.data(), w.size(), e, &cancel) && e == "cancelled");
        cancel = false;
        CHECK(ReferenceAudioBuffer::fromWavBytes(w.data(), w.size(), e, &cancel));
        const fs::path dir = fs::temp_directory_path() / ("xfade_cancel_" + std::to_string(::getpid()));
        fs::create_directories(dir);
        { std::ofstream o(dir / "c.wav", std::ios::binary); o.write(reinterpret_cast<const char*>(w.data()), std::streamsize(w.size())); }
        cancel = true;
        CHECK(!ReferenceAudioBuffer::loadWav((dir / "c.wav").string(), e, &cancel) && e == "cancelled");
        std::error_code ec; fs::remove_all(dir, ec);
    }

    // ── AIMT-M4B: off-RT resampling (44.1 kHz -> 48 kHz), frequency/duration preserved, caps ──
    {
        const uint32_t src = 44100;
        const auto in = sine(src, src, 0.8f);                       // 1 s of 220 Hz
        std::string e;
        const auto out = ReferenceAudioBuffer::resampled(in, 48000, e);
        CHECK(out && out->sample_rate == 48000 && out->num_frames == 48000 && out->peaks.size() == kPeakBins);
        if (out) {
            int zc = 0; bool fin = true;
            for (std::size_t i = 1; i < out->left.size(); ++i) {
                zc += (out->left[i - 1] < 0.f) != (out->left[i] < 0.f);
                fin = fin && std::isfinite(out->left[i]) && std::fabs(out->left[i]) <= 1.f;
            }
            CHECK(fin && zc >= 438 && zc <= 442);                   // 220 Hz * 1 s * 2 crossings, unchanged after resampling
        }
        const auto same = ReferenceAudioBuffer::resampled(in, src, e);  CHECK(same && same->left == in.left);   // equal rate: untouched
        CHECK(!ReferenceAudioBuffer::resampled(in, 100, e));            // target outside [4000,192000]
        // extreme upsample 4 kHz -> 192 kHz: 1 s ok (192000 frames), but 30 s would be 5.76 M frames (ok) and 700 s is refused earlier; the frame cap is
        // exercised with a 4 kHz buffer of 700000 frames (175 s) -> 33.6 M frames > kMaxResampledFrames
        const auto small = sine(4000, 4000, 1.0f);
        const auto up = ReferenceAudioBuffer::resampled(small, 192000, e);
        CHECK(up && up->num_frames == 192000);
        const auto big = sine(4000, 700000, 1.0f);
        CHECK(!ReferenceAudioBuffer::resampled(big, 192000, e) && e == "resampled audio exceeds the frame cap");
        std::atomic<bool> cancel{true};
        CHECK(!ReferenceAudioBuffer::resampled(in, 48000, e, &cancel) && e == "cancelled");
        const auto down = ReferenceAudioBuffer::resampled(sine(96000, 96000, 1.0f), 44100, e);   // downsample, full-scale stays within [-1,1]
        CHECK(down && down->num_frames == 44100);
    }

    // ── AIMT-M4B round 2: unsupported / non-finite device rates are rejected, never half-applied ──
    {
        CHECK(CrossfadePreviewEngine::isSupportedRate(48000) && CrossfadePreviewEngine::isSupportedRate(4000) && CrossfadePreviewEngine::isSupportedRate(192000));
        for (double r : {384000.0, 0.0, -48000.0, 3999.0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()})
            CHECK(!CrossfadePreviewEngine::isSupportedRate(r));
        CrossfadePreviewEngine e;
        e.setSampleRate(44100);
        e.setSampleRate(384000); e.setSampleRate(std::numeric_limits<double>::quiet_NaN());
        CHECK(e.sampleRate() == 44100.0);                          // nothing silently applied, so the host must treat these rates as "bus inactive"
        e.publishBuffer(sine(48000, 1000, 0.5f));                   // reference rate != engine rate: pass-through (muted Original), never wrong-speed playback
        std::vector<float> mL(64, 0.25f), mR(64, 0.25f), oL(64), oR(64);
        e.setBalance(0.f);
        for (int k = 0; k < 3; ++k) e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), 64);
        CHECK(oL[63] == 0.25f);
        e.resetPlayhead();                                          // public, atomic
    }

    // ── AIMT-M4B round 4: the host's gate is passed per block; the engine's own playing_ flag is not consulted ──
    {
        CrossfadePreviewEngine e;
        e.setSampleRate(48000);
        e.publishBuffer(sine(48000, 4800, 0.5f));
        e.setBalance(0.f);
        std::vector<float> mL(256, 0.25f), mR(256, 0.25f), oL(256), oR(256);
        e.setPlaying(true);                                        // engine flag says playing...
        e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), 256, false);   // ...but the gate says no: bit-exact MIDI bus
        bool pass = true;
        for (int i = 0; i < 256; ++i) pass = pass && oL[i] == 0.25f && oR[i] == 0.25f;
        CHECK(pass);
        e.setPlaying(false);
        e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), 256, true);    // gate allows: reference sounds even though the flag is false
        CHECK(std::fabs(oL[255]) > 0.f && oL[255] != 0.25f);
        t_allocs = 0; t_count = true;
        for (int k = 0; k < 100; ++k) e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), 256, k & 1);
        t_count = false;
        CHECK(t_allocs == 0);
    }

    // ── AIMT-M4B: production mix callback: balance law, transport gate, zero allocation ──
    {
        CrossfadePreviewEngine e;
        e.setSampleRate(48000);
        const auto ref = sine(48000, 4800, 0.5f);
        e.publishBuffer(ref);
        constexpr int N = 480;
        std::vector<float> mL(N, 0.25f), mR(N, -0.25f), oL(N), oR(N);
        auto settle = [&](float b) { e.setBalance(b); for (int k = 0; k < 3; ++k) e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), N); };
        // stopped transport: MIDI passes bit-exact, Original silent
        e.setPlaying(false);
        settle(0.f);
        bool exact = true;
        for (int i = 0; i < N; ++i) exact = exact && oL[i] == 0.25f && oR[i] == -0.25f;
        CHECK(exact);
        // Play restarts the reference from frame 0
        e.setPlaying(true);
        e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), N);        // balance already settled at 0 -> Original only
        CHECK(e.playheadFrame() == uint64_t(N));
        bool orig = true;
        for (int i = 0; i < N; ++i) orig = orig && std::fabs(oL[i] - ref.left[std::size_t(i)]) < 1e-5f && std::fabs(oR[i] - ref.right[std::size_t(i)]) < 1e-5f;
        CHECK(orig);                                                        // balance 0 = Original WAV only, from frame 0
        settle(1.f);
        bool midi = true;
        for (int i = 0; i < N; ++i) midi = midi && std::fabs(oL[i] - 0.25f) < 1e-5f && std::fabs(oR[i] + 0.25f) < 1e-5f;
        CHECK(midi);                                                        // balance 1 = MIDI bus only
        // balance 0.5: out = (orig + midi) * sin(pi/4) (equal power)
        settle(0.5f);
        e.setPlayheadFrame(0);
        e.setBalance(0.5f);
        e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), N);
        const std::size_t ph0 = std::size_t((e.playheadFrame() + 4800 - N) % 4800);
        const float g = float(std::sqrt(0.5));
        bool eq = true;
        for (int i = 0; i < N; ++i) eq = eq && std::fabs(oL[i] - (ref.left[(ph0 + std::size_t(i)) % 4800] + 0.25f) * g) < 1e-4f;
        CHECK(eq);
        // stop mid-play: back to bit-exact MIDI; new Play restarts at 0
        e.setPlaying(false);
        e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), N);
        CHECK(oL[0] == 0.25f && oL[N - 1] == 0.25f && e.playheadFrame() == 0);
        e.setPlaying(true);
        e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), N);
        CHECK(e.playheadFrame() == uint64_t(N));
        // zero allocations through play/stop/balance/rate-mismatch transitions
        t_allocs = 0; t_count = true;
        for (int k = 0; k < 200; ++k) {
            e.setPlaying(k % 7 != 0); e.setBalance(float(k % 11) / 10.f); e.setSampleRate(k % 50 == 49 ? 44100 : 48000);
            e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), N);
        }
        t_count = false;
        CHECK(t_allocs == 0);
    }

    // ── AIMT-M4B TSan: concurrent transport, balance, sample-rate, re-publication and RT mix ──
    {
        CrossfadePreviewEngine e;
        e.setSampleRate(48000);
        e.publishBuffer(sine(48000, 2000, 0.5f));
        std::atomic<bool> stop{false};
        std::vector<std::thread> ts;
        ts.emplace_back([&] { for (int i = 0; !stop.load(); ++i) e.setPlaying(i & 1); });
        ts.emplace_back([&] { for (int i = 0; !stop.load(); ++i) e.setBalance(float(i % 101) / 100.f); });
        ts.emplace_back([&] { for (int i = 0; !stop.load(); ++i) e.setSampleRate(i % 5 ? 48000 : 44100); });
        ts.emplace_back([&] {
            for (int i = 0; i < 300 && !stop.load(); ++i) { if (i % 10 == 9) e.clearReference(); else e.publishBuffer(sine(i & 1 ? 44100 : 48000, 1500, 0.4f)); }
        });
        std::vector<float> mL(256, 0.1f), mR(256, 0.1f), oL(256), oR(256);
        bool fin = true;
        for (int b = 0; b < 4000; ++b) {
            e.renderBlock(mL.data(), mR.data(), oL.data(), oR.data(), 256);
            for (int i = 0; i < 256; ++i) fin = fin && std::isfinite(oL[i]) && std::isfinite(oR[i]);
        }
        stop = true;
        for (auto& t : ts) t.join();
        CHECK(fin);
    }

    std::printf(g_fail ? "FAILED (%d)\n" : "OK\n", g_fail);
    return g_fail ? 1 : 0;
}
