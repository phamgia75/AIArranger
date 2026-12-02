// AIMT-M1 clean-room bounded WAV reader (PCM16/24/32, float32; mono/stereo).
// Zero dependencies; fail-closed on every malformed or oversized input.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ai_arranger::aimt::dsp {

inline constexpr std::size_t kMaxWavFileBytes = 64u * 1024u * 1024u;  // hard input cap
inline constexpr double kMaxAudioSeconds = 600.0;
inline constexpr uint32_t kMinSampleRate = 4000;
inline constexpr uint32_t kMaxSampleRate = 192000;
inline constexpr float kMaxFloatSample = 1.0e6f;  // +120 dBFS: keeps squares/FFT sums finite
inline constexpr float kClipThreshold = 0.999f;

struct WavAudio {
    uint32_t sample_rate = 0;
    uint32_t channels = 0;
    std::vector<float> mono;             // (L+R)*0.5 for stereo
    float channel_peak[2] = {0, 0};      // per-channel |x| peak (clipping must not hide in the mix)
    uint64_t clipped_samples = 0;        // channel samples with |x| >= kClipThreshold
    uint64_t total_samples = 0;          // frames * channels
    uint64_t max_clipped_run = 0;        // longest consecutive clipped run in any channel
};

// Fills the per-channel statistics from raw channels (ch1 may be null for mono) and builds `mono`.
void finalizeAudio(WavAudio& a, uint32_t sample_rate, const std::vector<float>& ch0,
                   const std::vector<float>* ch1);

// Returns true on success; otherwise false with a human-readable `error`.
bool readWavBytes(const uint8_t* data, std::size_t size, WavAudio& out, std::string& error);
bool readWavFile(const std::string& path, WavAudio& out, std::string& error);

}  // namespace ai_arranger::aimt::dsp
