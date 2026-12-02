#include "dsp/wav_reader.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ai_arranger::aimt::dsp {
namespace {

uint32_t rd32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
uint16_t rd16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }

bool fail(std::string& e, const char* m) {
    e = m;
    return false;
}

void clipStats(WavAudio& a, const std::vector<float>& ch, int idx) {
    uint64_t run = 0;
    float peak = 0;
    for (float v : ch) {
        const float m = std::fabs(v);
        peak = std::max(peak, m);
        if (m >= kClipThreshold) {
            ++a.clipped_samples;
            a.max_clipped_run = std::max(a.max_clipped_run, ++run);
        } else {
            run = 0;
        }
    }
    a.channel_peak[idx] = peak;
}

}  // namespace

void finalizeAudio(WavAudio& a, uint32_t sample_rate, const std::vector<float>& ch0,
                   const std::vector<float>* ch1) {
    a = WavAudio{};
    a.sample_rate = sample_rate;
    a.channels = ch1 ? 2 : 1;
    a.total_samples = uint64_t(ch0.size()) * a.channels;
    clipStats(a, ch0, 0);
    if (ch1) {
        clipStats(a, *ch1, 1);
        a.mono.resize(ch0.size());
        for (std::size_t i = 0; i < ch0.size(); ++i) a.mono[i] = (ch0[i] + (*ch1)[i]) * 0.5f;
    } else {
        a.mono = ch0;
    }
}

bool readWavBytes(const uint8_t* d, std::size_t size, WavAudio& out, std::string& err) {
    if (size > kMaxWavFileBytes) return fail(err, "file exceeds the 64 MiB safety cap");
    if (size < 12) return fail(err, "truncated: shorter than a RIFF header");
    if (std::memcmp(d, "RIFF", 4) != 0 || std::memcmp(d + 8, "WAVE", 4) != 0)
        return fail(err, "not a RIFF/WAVE file");

    bool have_fmt = false;
    uint16_t tag = 0, bits = 0, block_align = 0;
    uint32_t channels = 0, rate = 0;
    std::size_t data_off = 0, data_len = 0;
    bool have_data = false;

    // All offset arithmetic is in size_t (64-bit) and checked against `size` before use,
    // so a 0xFFFFFFFF chunk size can neither wrap nor drive an allocation.
    std::size_t pos = 12;
    while (pos + 8 <= size) {
        const uint32_t csz = rd32(d + pos + 4);
        const std::size_t body = pos + 8;
        if (csz > size - body) return fail(err, "truncated or oversized chunk");
        if (std::memcmp(d + pos, "fmt ", 4) == 0 && !have_fmt) {
            if (csz < 16) return fail(err, "fmt chunk too small");
            tag = rd16(d + body);
            channels = rd16(d + body + 2);
            rate = rd32(d + body + 4);
            block_align = rd16(d + body + 12);
            bits = rd16(d + body + 14);
            if (tag == 0xFFFE) {  // WAVE_FORMAT_EXTENSIBLE: real format = first 2 bytes of SubFormat GUID
                if (csz < 40) return fail(err, "extensible fmt chunk too small");
                tag = rd16(d + body + 24);
            }
            have_fmt = true;
        } else if (std::memcmp(d + pos, "data", 4) == 0 && !have_data) {
            data_off = body;
            data_len = csz;
            have_data = true;
        }
        const std::size_t next = body + csz + (csz & 1u);
        if (next > size) break;  // odd-size pad byte missing at EOF: tolerated for the last chunk
        pos = next;
    }
    if (!have_fmt) return fail(err, "missing fmt chunk");
    if (!have_data) return fail(err, "missing data chunk");
    if (tag != 1 && tag != 3) return fail(err, "unsupported format tag (only PCM and IEEE float)");
    if (channels < 1 || channels > 2) return fail(err, "channel count outside [1,2]");
    if (rate < kMinSampleRate || rate > kMaxSampleRate) return fail(err, "sample rate outside [4000,192000]");
    const bool ok_fmt = (tag == 1 && (bits == 16 || bits == 24 || bits == 32)) || (tag == 3 && bits == 32);
    if (!ok_fmt) return fail(err, "unsupported bit depth");
    const uint32_t bytes_per = bits / 8u;
    if (block_align != channels * bytes_per) return fail(err, "inconsistent block alignment");
    if (data_len % block_align != 0) return fail(err, "data size is not a whole number of frames");
    const std::size_t frames = data_len / block_align;
    if (frames == 0) return fail(err, "empty audio");
    if (double(frames) / double(rate) > kMaxAudioSeconds) return fail(err, "audio longer than 600 s");

    std::vector<float> ch[2];
    for (uint32_t c = 0; c < channels; ++c) ch[c].resize(frames);
    const uint8_t* p = d + data_off;
    for (std::size_t i = 0; i < frames; ++i) {
        for (uint32_t c = 0; c < channels; ++c, p += bytes_per) {
            float v;
            if (tag == 3) {
                const uint32_t u = rd32(p);
                std::memcpy(&v, &u, 4);
                if (!std::isfinite(v)) return fail(err, "NaN/Inf float sample");
            } else if (bits == 16) {
                v = float(int16_t(rd16(p))) / 32768.0f;
            } else if (bits == 24) {
                int32_t s = int32_t(uint32_t(p[0]) << 8 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 24) >> 8;
                v = float(s) / 8388608.0f;
            } else {
                v = float(double(int32_t(rd32(p))) / 2147483648.0);
            }
            ch[c][i] = v;
        }
    }
    finalizeAudio(out, rate, ch[0], channels == 2 ? &ch[1] : nullptr);
    return true;
}

bool readWavFile(const std::string& path, WavAudio& out, std::string& err) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return fail(err, "cannot open input file");
    std::vector<uint8_t> buf;
    uint8_t chunk[65536];
    for (;;) {
        const std::size_t n = std::fread(chunk, 1, sizeof chunk, f);
        if (n == 0) break;
        if (buf.size() + n > kMaxWavFileBytes) {  // never buffer more than cap
            std::fclose(f);
            return fail(err, "file exceeds the 64 MiB safety cap");
        }
        buf.insert(buf.end(), chunk, chunk + n);
    }
    const bool io_err = std::ferror(f) != 0;
    std::fclose(f);
    if (io_err) return fail(err, "read error");
    return readWavBytes(buf.data(), buf.size(), out, err);
}

}  // namespace ai_arranger::aimt::dsp
