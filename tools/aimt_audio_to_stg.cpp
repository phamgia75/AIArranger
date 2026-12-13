#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "dsp/audio_analyzer.h"
#include "dsp/beat_tracker.h"
#include "dsp/percussion_decomposer.h"
#include "dsp/wav_reader.h"
#include "ingest/groove_extractor.h"
#include "ingest/style_ingester.h"
#include "media/panative/ccr_canonical_stg_bridge.h"
#include "ui/studio/style_converter_controller.h"

namespace {
namespace dsp = ai_arranger::aimt::dsp;
namespace ingest = ai_arranger::aimt::ingest;
namespace korg = ai_arranger::exporters::korg;
namespace native = ai_arranger::media::panative;
namespace publish = ai_arranger::ui::studio::conv_detail;

constexpr char kUsage[] = "usage: aimt-audio-to-stg <input.wav> --out-stg <file.stg> "
                          "[--mode <pulse|drums, default pulse>] [--bars <1|2|4, default 1>] "
                          "[--overwrite] [--min-confidence <0..1, default 0.5>]\n"
                          "The output directory must already exist.\n";
constexpr char kProvenance[] = "AIMT_BEAT_GRID_INFERRED";
constexpr char kDrumsProvenance[] = "AIMT_MULTIBAND_DRUM_INFERRED";
constexpr uint32_t kPpqn = 384;
constexpr uint32_t kPulseTicks = 24;

enum class ExportMode {
    Pulse,
    Drums,
};

int reject(const std::string& error) {
    std::fprintf(stderr, "aimt-audio-to-stg: %s\n", error.c_str());
    return 2;
}

bool readWav(const char* path, dsp::WavAudio& audio, std::string& error) {
    // Use one descriptor for type check and reading so a FIFO cannot block the command.
    const int fd = ::open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat info{};
    if (fd < 0 || ::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0 ||
        static_cast<uint64_t>(info.st_size) > dsp::kMaxWavFileBytes) {
        if (fd >= 0) ::close(fd);
        error = "WAV input must be a readable regular file no larger than 64 MiB";
        return false;
    }
    std::vector<uint8_t> bytes;
    bytes.reserve(static_cast<std::size_t>(info.st_size));
    uint8_t chunk[65536];
    for (;;) {
        const auto count = ::read(fd, chunk, sizeof chunk);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0 || bytes.size() + static_cast<std::size_t>(count) > dsp::kMaxWavFileBytes) {
            ::close(fd);
            error = "WAV read failed or exceeded the 64 MiB limit";
            return false;
        }
        if (count == 0) break;
        bytes.insert(bytes.end(), chunk, chunk + count);
    }
    ::close(fd);
    return dsp::readWavBytes(bytes.data(), bytes.size(), audio, error);
}

bool validTimes(const std::vector<double>& times, double duration) {
    double previous = -1.0;
    for (double time : times) {
        if (!(time >= 0.0 && time < duration && time > previous)) return false;
        previous = time;
    }
    return true;
}

std::vector<ingest::AimtNote> selectPulse(const dsp::BeatGrid& grid, const dsp::WavAudio& audio) {
    const double ticksPerSecond = grid.tempo_bpm * kPpqn / 60.0;
    const double period = 60.0 / grid.tempo_bpm;
    // The tracker picks a meter even for tied accents. Require a transient at
    // each detected beat and a distinct accent at both ends of the bar.
    const auto peakNear = [&](double beat) {
        const auto begin = static_cast<std::size_t>(std::max(0.0, beat - period / 8.0) * audio.sample_rate);
        const auto end = std::min(audio.mono.size(),
                                  static_cast<std::size_t>((beat + std::min(0.20, 0.7 * period)) * audio.sample_rate));
        float peak = 0;
        for (std::size_t i = begin; i < end; ++i) peak = std::max(peak, std::abs(audio.mono[i]));
        return peak;
    };
    // Require one detected beat at each expected quarter, including the closing downbeat.
    // Allow tracker error of up to one eighth of a beat and preserve the measured offsets.
    for (std::size_t bar = 1; bar < grid.downbeats_s.size(); ++bar) {
        const double start = grid.downbeats_s[bar - 1];
        const auto begin = std::lower_bound(grid.beats_s.begin(), grid.beats_s.end(), start);
        if (grid.beats_s.end() - begin <= grid.time_sig_num || *begin != start ||
            begin[grid.time_sig_num] != grid.downbeats_s[bar]) continue;

        const float accent = std::min(peakNear(start), peakNear(grid.downbeats_s[bar]));
        if (accent <= 0) continue;
        std::vector<ingest::AimtNote> notes;
        for (uint32_t i = 0; i <= grid.time_sig_num; ++i) {
            const double offset = (begin[i] - start) * ticksPerSecond;
            if (std::abs(offset - i * kPpqn) > kPpqn / 8.0) break;
            if (i == grid.time_sig_num) return notes;
            if (i != 0) {
                const float peak = peakNear(begin[i]);
                if (peak < 0.05f * accent || 1.5f * peak >= accent) break;
            }
            // Fixed kick key and downbeat accent are an engineering mapping of the beat grid.
            notes.push_back({static_cast<uint32_t>(std::lround(offset)), kPulseTicks, 36,
                             static_cast<uint8_t>(i == 0 ? 100 : 76), static_cast<float>(grid.confidence)});
        }
    }
    return {};
}
} // namespace

int main(int argc, char** argv) {
    const char* input = nullptr;
    std::filesystem::path output;
    bool overwrite = false;
    double minConfidence = 0.5;
    ExportMode mode = ExportMode::Pulse;
    bool modeSet = false;
    uint32_t requestedBars = 1;
    bool barsSet = false;
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::fputs(kUsage, stdout);
        return 0;
    }
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--overwrite") {
            overwrite = true;
        } else if (arg == "--out-stg" && i + 1 < argc && output.empty() && argv[i + 1][0] != '-') {
            output = argv[++i];
        } else if (arg == "--mode") {
            if (modeSet || i + 1 >= argc) return reject("--mode must be specified once as pulse or drums");
            const std::string_view val = argv[++i];
            if (val == "pulse") {
                mode = ExportMode::Pulse;
            } else if (val == "drums") {
                mode = ExportMode::Drums;
            } else {
                return reject("--mode must be pulse or drums");
            }
            modeSet = true;
        } else if (arg == "--bars") {
            if (barsSet || i + 1 >= argc) return reject("--bars must be specified once as 1, 2, or 4");
            const std::string_view val = argv[++i];
            if (val == "1") {
                requestedBars = 1;
            } else if (val == "2") {
                requestedBars = 2;
            } else if (val == "4") {
                requestedBars = 4;
            } else {
                return reject("--bars must be 1, 2, or 4");
            }
            barsSet = true;
        } else if (arg == "--min-confidence" && i + 1 < argc) {
            const char* value = argv[++i];
            char* end = nullptr;
            errno = 0;
            minConfidence = std::strtod(value, &end);
            if (end == value || *end || errno == ERANGE ||
                std::strspn(value, "0123456789.eE+-") != std::strlen(value) ||
                !(minConfidence >= 0.0 && minConfidence <= 1.0)) {
                return reject("--min-confidence must be in [0,1]");
            }
        } else if (!input && !arg.empty() && arg.front() != '-') {
            input = argv[i];
        } else {
            std::fputs(kUsage, stderr);
            return 2;
        }
    }
    if (!input || output.empty()) {
        std::fputs(kUsage, stderr);
        return 2;
    }
    if (mode == ExportMode::Pulse && requestedBars != 1) {
        return reject("--bars > 1 is only supported with --mode drums");
    }
    if (!publish::hasStgExtension(output)) {
        return reject("--out-stg destination must end with .stg without trailing whitespace or dots");
    }

    dsp::WavAudio audio;
    std::string error;
    if (!readWav(input, audio, error)) return reject(error);
    const auto quality = dsp::analyze(audio);
    if (quality.hard_reject || !std::isfinite(quality.rms_dbfs) || !std::isfinite(quality.duration_s)) {
        return reject("unusable WAV quality report");
    }

    const auto grid = dsp::trackBeats(audio.mono, audio.sample_rate);
    if (!(grid.tempo_bpm >= dsp::kMinTempoBpm && grid.tempo_bpm <= dsp::kMaxTempoBpm) ||
        !(grid.confidence > 0.0 && grid.confidence <= 1.0) ||
        !validTimes(grid.beats_s, quality.duration_s) || !validTimes(grid.downbeats_s, quality.duration_s)) {
        return reject("unusable beat grid (requires periodic audio with enough beats)");
    }
    if (grid.time_sig_den != 4 || (grid.time_sig_num != 3 && grid.time_sig_num != 4)) {
        return reject("unsupported beat-grid meter");
    }
    if (grid.confidence < minConfidence) return reject("beat confidence below --min-confidence");

    korg::Style korgStyle;
    std::string identity;
    const char* provenance = kProvenance;
    uint32_t selectedBars = 1;
    uint32_t selectedKicks = 0;
    uint32_t selectedSnares = 0;
    uint32_t selectedHats = 0;

    if (mode == ExportMode::Pulse) {
        auto notes = selectPulse(grid, audio);
        if (notes.empty()) return reject("no complete bar with distinct consecutive downbeats in a supported meter");
        ingest::AimtTranscription transcription;
        transcription.ppqn = kPpqn;
        transcription.tempo_bpm = grid.tempo_bpm;
        transcription.num = grid.time_sig_num;
        transcription.den = grid.time_sig_den;
        transcription.producer = kProvenance;
        transcription.source_stem = "AIMT Beat Grid Pulse";
        transcription.sections.push_back({"Var 1", 0, 1, 0, "main"});
        transcription.tracks.push_back({"DRUM", korg::kDrumCh, "Var 1", grid.confidence, false, {}, std::move(notes)});
        // ingest validates all aimt_transcription_v1 invariants, including for directly built inputs.
        auto pulse = ingest::ingest(transcription, minConfidence);
        if (!pulse.ok) return reject(pulse.error);
        korgStyle = std::move(pulse.korg_style);
        identity = transcription.source_stem;
    } else {
        dsp::PercussionDecomposeOptions decompOpts;
        decompOpts.max_bars = ingest::kMaxSectionBars;
        decompOpts.snap_tolerance_ratio = 0.35;
        const auto decomp = dsp::decomposePercussion(audio.mono, audio.sample_rate, grid, decompOpts);
        if (!decomp.ok || decomp.complete_bars == 0 || decomp.hits.empty()) {
            return reject("no usable multi-band percussion hits detected in complete downbeat bars");
        }
        std::vector<ingest::AimtNote> notes;
        notes.reserve(decomp.hits.size());
        for (const auto& hit : decomp.hits) {
            notes.push_back({hit.tick, hit.dur_ticks, hit.midi_pitch, hit.velocity, hit.confidence});
        }
        ingest::AimtTranscription transcription;
        transcription.ppqn = kPpqn;
        transcription.tempo_bpm = grid.tempo_bpm;
        transcription.num = grid.time_sig_num;
        transcription.den = grid.time_sig_den;
        transcription.producer = kDrumsProvenance;
        transcription.source_stem = "AIMT Multi-Band Drum Groove";
        transcription.sections.push_back({"Var 1", 0, decomp.complete_bars, 0, "main"});
        transcription.tracks.push_back({"DRUM", korg::kDrumCh, "Var 1", grid.confidence, false, {}, std::move(notes)});

        ingest::GrooveOptions grooveOpts;
        grooveOpts.target_bars = requestedBars;
        grooveOpts.min_reliability = minConfidence;
        auto groove = ingest::extractGroove(transcription, grooveOpts);
        if (!groove.ok || groove.ingest.korg_style.elements.empty() || groove.extracted.sections.empty()) {
            return reject(groove.error.empty() ? "groove extraction failed" : groove.error);
        }
        selectedBars = groove.extracted.sections.front().bars;
        for (const auto& tr : groove.extracted.tracks) {
            for (const auto& n : tr.notes) {
                if (n.pitch == dsp::kKickMidiPitch) ++selectedKicks;
                else if (n.pitch == dsp::kSnareMidiPitch) ++selectedSnares;
                else if (n.pitch == dsp::kClosedHatMidiPitch) ++selectedHats;
            }
        }
        korgStyle = std::move(groove.ingest.korg_style);
        identity = transcription.source_stem;
        provenance = kDrumsProvenance;
    }

    auto& events = korgStyle.elements.front().events;
    // Pa5X MAN5 p.1621 Pop Kit 1 RR (120/0/100), fixed for this export, independent of source sounds.
    events.insert(events.begin(), {{0, 0xB0 | korg::kDrumCh, 0, 120},
                                   {0, 0xB0 | korg::kDrumCh, 32, 0},
                                   {0, 0xC0 | korg::kDrumCh, 100, 0}});

    native::NativeStgBridgeOptions options;
    options.canonical.source = native::SourceKind::AimtInferred;
    options.canonical.identity = identity;
    options.canonical.provenance = provenance;
    const auto result = native::exportKorgStyleToNativeStg(korgStyle, {}, options);
    if (!result.ok()) return reject(result.message);

    if (mode == ExportMode::Drums) {
        const auto val = native::validateNativeStg(result.stgBytes);
        if (!val.ok()) return reject("native .stg validation failed");
        const auto parsed = native::roottree::parse(
            reinterpret_cast<const uint8_t*>(result.stgBytes.data()), result.stgBytes.size());
        std::string roundTrip;
        std::string rtErr;
        if (!parsed.ok || !native::roottree::write(parsed.root, roundTrip, rtErr) ||
            roundTrip != result.stgBytes) {
            return reject("native .stg Root-tree round-trip check failed");
        }
    }

    // The shared publisher can create directories, but its rollback only covers files.
    const auto parent = output.parent_path();
    std::error_code statusError;
    if (!parent.empty() && !std::filesystem::is_directory(parent, statusError)) {
        return reject("the output directory must already exist");
    }
    const publish::PublishFileSpec file{output, {result.stgBytes.begin(), result.stgBytes.end()},
                                        publish::PublishFileKind::NativeStg};
    std::vector<std::string> warnings;
    if (!publish::publishFilesTransactional({file}, overwrite, error, {input}, {}, &warnings)) {
        return reject(error);
    }
    for (const auto& warning : warnings) std::fprintf(stderr, "aimt-audio-to-stg: %s\n", warning.c_str());
    if (mode == ExportMode::Pulse) {
        std::printf("%s: %u/%u beat-grid pulse, fixed Factory DrumKit 120/0/100\n"
                    "%s (hardwareVerified=false, l3Status=%s)\nNATIVE_SOUND_WRITE_HOLD=ACTIVE\n",
                    kProvenance, unsigned(grid.time_sig_num), unsigned(grid.time_sig_den),
                    result.summary.epistemicLabel.c_str(), result.summary.l3Status.c_str());
    } else {
        std::printf("%s: %u/%u %u-bar multi-band drum groove (kick=%u, snare=%u, hat=%u), fixed Factory DrumKit 120/0/100\n"
                    "%s (hardwareVerified=false, l3Status=%s)\nNATIVE_SOUND_WRITE_HOLD=ACTIVE\n",
                    kDrumsProvenance, unsigned(grid.time_sig_num), unsigned(grid.time_sig_den),
                    unsigned(selectedBars), unsigned(selectedKicks), unsigned(selectedSnares), unsigned(selectedHats),
                    result.summary.epistemicLabel.c_str(), result.summary.l3Status.c_str());
    }
    return 0;
}
