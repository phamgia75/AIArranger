#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include "exporters/korg/pa5x_smf_validator.h"
#include "media/panative/ccr_canonical_stg_bridge.h"
#include "ui/studio/style_converter_controller.h"

extern char** environ;

namespace {
namespace fs = std::filesystem;
namespace korg = ai_arranger::exporters::korg;
namespace native = ai_arranger::media::panative;
namespace midi = korg::validator::validator_detail;
namespace tree = native::roottree;
namespace publish = ai_arranger::ui::studio::conv_detail;

int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

constexpr uint32_t kSampleRate = 8000;
constexpr uint32_t kBeatSamples = kSampleRate / 2;

void appendLe(std::string& bytes, uint32_t value, unsigned width) {
    for (unsigned i = 0; i < width; ++i) bytes += static_cast<char>(value >> (8 * i));
}

void write(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    CHECK(out.good());
}

std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

void writeWav(const fs::path& path, const std::vector<int16_t>& samples) {
    const auto dataSize = static_cast<uint32_t>(2 * samples.size());
    std::string bytes = "RIFF";
    appendLe(bytes, 36 + dataSize, 4);
    bytes += "WAVEfmt ";
    appendLe(bytes, 16, 4);
    appendLe(bytes, 1, 2);
    appendLe(bytes, 1, 2);
    appendLe(bytes, kSampleRate, 4);
    appendLe(bytes, 2 * kSampleRate, 4);
    appendLe(bytes, 2, 2);
    appendLe(bytes, 16, 2);
    bytes += "data";
    appendLe(bytes, dataSize, 4);
    for (const auto sample : samples) appendLe(bytes, static_cast<uint16_t>(sample), 2);
    write(path, bytes);
}

std::vector<int16_t> clicks(unsigned meter, unsigned beats, unsigned lead = kSampleRate / 4) {
    std::vector<int16_t> samples(lead + beats * kBeatSamples);
    for (unsigned beat = 0; beat < beats; ++beat) {
        // Identical decaying clicks have identical onset shape. Accent every bar's first beat.
        uint32_t noise = 1;
        const auto start = lead + beat * kBeatSamples;
        for (unsigned i = 0; i < 320; ++i) {
            noise = noise * 1664525u + 1013904223u;
            const int signal = static_cast<int>(noise >> 24) - 128;
            samples[start + i] = static_cast<int16_t>(signal * int(320 - i) * (beat % meter == 0 ? 4 : 1) / 8);
        }
    }
    return samples;
}

int run(const fs::path& log, std::vector<std::string> args) {
    std::vector<char*> argv;
    for (auto& arg : args) argv.push_back(arg.data());
    argv.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions) != 0) return -1;
    int result = posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (result == 0) result = posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDERR_FILENO);
    pid_t child = 0;
    if (result == 0) result = posix_spawn(&child, argv.front(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (result != 0) return -1;
    int status = 0;
    pid_t waited;
    do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
    return waited == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

const tree::Node* child(const tree::Node& node, std::string_view name) {
    const auto it = std::find_if(node.children.begin(), node.children.end(),
                                 [&](const auto& entry) { return entry.name == name; });
    return it == node.children.end() ? nullptr : &*it;
}

void inspectMidi(const std::string& bytes, unsigned meter) {
    const auto* data = reinterpret_cast<const uint8_t*>(bytes.data());
    CHECK(bytes.size() >= 30);
    if (bytes.size() < 30) return;
    // The native leaf has exactly two SMF tracks. Feed each to the independent single-track reader.
    const auto second = 22u + midi::be32(data + 18);
    CHECK(second >= 22 && second <= bytes.size() - 8);
    if (second < 22 || second > bytes.size() - 8) return;
    const auto header = midi::parseRaw(data, second);
    const std::string noteTrack = bytes.substr(0, 14) + bytes.substr(second);
    const auto notes = midi::parseRaw(reinterpret_cast<const uint8_t*>(noteTrack.data()), noteTrack.size());
    CHECK(header.header_ok && header.format == 1 && header.ntrks == 2 && header.division == 384);
    CHECK(header.mtrk_count == 1 && notes.mtrk_count == 1 && !header.truncated && !notes.truncated);
    CHECK(header.eot_last && notes.eot_last && header.eot_tick == 384 * meter && notes.eot_tick == 384 * meter);

    std::vector<midi::RawEv> select;
    unsigned timeSignatures = 0;
    for (const auto& event : header.ev) {
        if (event.kind == 0) select.push_back(event);
        if (event.kind == 1 && event.meta_type == 0x58) {
            ++timeSignatures;
            CHECK(event.tick == 0 && event.text == std::string({static_cast<char>(meter), 2, 24, 8}));
        }
    }
    CHECK(timeSignatures == 1);
    CHECK(select.size() == 3);
    if (select.size() == 3) {
        CHECK(select[0].tick == 0 && select[0].status == 0xB0 && select[0].d1 == 0 && select[0].d2 == 120);
        CHECK(select[1].tick == 0 && select[1].status == 0xB0 && select[1].d1 == 32 && select[1].d2 == 0);
        CHECK(select[2].tick == 0 && select[2].status == 0xC0 && select[2].d1 == 100);
    }
    std::vector<midi::RawEv> pulse;
    for (const auto& event : notes.ev) if (event.kind == 0) pulse.push_back(event);
    CHECK(pulse.size() == 2 * meter);
    if (pulse.size() != 2 * meter) return;
    // The input clicks are exactly on the sample grid, but the tracker leads the
    // accent by one extra hop. The export preserves that detected offset (about 4 ticks).
    constexpr uint32_t expectedTicks[] = {0, 388, 772, 1155};
    for (unsigned i = 0; i < meter; ++i) {
        const auto& on = pulse[2 * i];
        const auto& off = pulse[2 * i + 1];
        CHECK(on.tick == expectedTicks[i] && on.status == 0x90 && on.d1 == 36 && on.d2 == (i == 0 ? 100 : 76));
        CHECK(off.tick == expectedTicks[i] + 24 && off.status == 0x80 && off.d1 == 36);
    }
}

void inspectStg(const std::string& bytes, unsigned meter) {
    CHECK(native::validateNativeStg(bytes).ok());
    const auto parsed = tree::parse(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    CHECK(parsed.ok);
    if (!parsed.ok) return;
    std::string again, error;
    CHECK(tree::write(parsed.root, again, error) && again == bytes);
    auto* node = &parsed.root;
    for (const char* name : {"Main.ssn", "SongStyle1.scn", "Synthetic.stc", "Main.ssn", "Var1.scn"}) {
        node = child(*node, name);
        CHECK(node != nullptr);
        if (!node) return;
    }
    CHECK(std::count_if(node->children.begin(), node->children.end(),
                        [](const auto& entry) { return entry.name.ends_with(".pdc"); }) == 1);
    const auto* drum = child(*node, "Drum.pdc");
    const auto* leaf = drum ? child(*drum, "Main.mid") : nullptr;
    CHECK(leaf != nullptr);
    if (leaf) inspectMidi(leaf->payload, meter);
}

void bridgeSeam() {
    native::NativeStgBridgeOptions opts;
    opts.canonical.source = native::SourceKind::AimtInferred;
    opts.canonical.provenance = "AIMT_BEAT_GRID_INFERRED";
    const uint8_t cc = 0xB0 | korg::kDrumCh;
    korg::Style pulse{384, 500000, {{"v1cv1", 4, 4, 1536,
        {{0, cc, 0, 120}, {0, cc, 32, 0}, {0, 0xC0 | korg::kDrumCh, 100, 0},
         {0, 0x90 | korg::kDrumCh, 36, 100}, {24, 0x80 | korg::kDrumCh, 36, 0}}}}};
    const auto valid = native::exportKorgStyleToNativeStg(pulse, {}, opts);
    CHECK(valid.ok() && valid.summary.activeElementCount == 1 && valid.summary.activeTrackCount == 1);
    CHECK(valid.canonicalStyle.source == native::SourceKind::AimtInferred);
    CHECK(valid.canonicalStyle.provenance == "AIMT_BEAT_GRID_INFERRED");
    CHECK(!valid.summary.hardwareVerified && valid.summary.l3Status == "NOT_TESTED" && valid.summary.nativeSoundWriteHoldActive);
    const auto& diagnostics = valid.canonicalStyle.diagnostics;
    CHECK(std::any_of(diagnostics.begin(), diagnostics.end(), [](const auto& line) {
        return line.starts_with("CCR-06 bridge: AIMT_BEAT_GRID_INFERRED");
    }));
    pulse.elements.front().events[1].d2 = 64;
    const auto held = native::exportKorgStyleToNativeStg(pulse, {}, opts);
    CHECK(held.error == native::BridgeError::UserBankRejected && held.stgBytes.empty());
    CHECK(held.message.find("HOLD") != std::string::npos);
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::string scratch = (fs::temp_directory_path() / "aimt_stg_XXXXXX").string();
    if (!::mkdtemp(scratch.data())) return 2;
    const fs::path dir = scratch;
    const auto log = dir / "cli.log";
    const auto exportStg = [&](const fs::path& in, const fs::path& out, std::vector<std::string> flags = {}) {
        std::vector<std::string> args{argv[1], in.string(), "--out-stg", out.string()};
        args.insert(args.end(), flags.begin(), flags.end());
        return run(log, std::move(args));
    };
    const auto rejected = [&](const fs::path& in, const fs::path& out, const std::string& why,
                              std::vector<std::string> flags = {}) {
        CHECK(exportStg(in, out, std::move(flags)) == 2);
        CHECK(!fs::exists(out));
        const auto message = read(log);
        if (message.find(why) == std::string::npos) {
            std::fprintf(stderr, "Expected rejection containing '%s', got '%s'\n", why.c_str(), message.c_str());
            ++failures;
        }
    };

    CHECK(run(log, {argv[1], "--help"}) == 0 && read(log).find("--min-confidence") != std::string::npos);
    const auto wav4 = dir / "click4.wav";
    const auto wav3 = dir / "click3.wav";
    const auto out4 = dir / "four.StG";
    const auto out3 = dir / "three.stg";
    writeWav(wav4, clicks(4, 24));
    writeWav(wav3, clicks(3, 24));
    CHECK(exportStg(wav4, out4) == 0);
    const auto transcript = read(log);
    CHECK(transcript.find("AIMT_BEAT_GRID_INFERRED") != std::string::npos);
    CHECK(transcript.find("STRUCTURALLY VALID - NOT VERIFIED ON A PA5X") != std::string::npos);
    CHECK(transcript.find("hardwareVerified=false, l3Status=NOT_TESTED") != std::string::npos);
    CHECK(transcript.find("NATIVE_SOUND_WRITE_HOLD=ACTIVE") != std::string::npos);
    const auto fourBytes = read(out4);
    inspectStg(fourBytes, 4);
    CHECK(exportStg(wav3, out3) == 0);
    inspectStg(read(out3), 3);

    const auto copiedWav = dir / "same audio, different name.wav";
    const auto repeat = dir / "repeat.stg";
    fs::copy_file(wav4, copiedWav);
    CHECK(exportStg(copiedWav, repeat) == 0 && read(repeat) == fourBytes);
    const auto already = dir / "existing.stg";
    write(already, "existing bytes");
    CHECK(exportStg(wav4, already) == 2 && read(already) == "existing bytes");
    CHECK(exportStg(wav4, already, {"--overwrite"}) == 0 && read(already) == fourBytes);
    const auto alias = dir / "input-alias.stg";
    fs::create_hard_link(wav4, alias);
    const auto originalWav = read(wav4);
    CHECK(exportStg(wav4, alias, {"--overwrite"}) == 2 && read(wav4) == originalWav && read(alias) == originalWav);
    CHECK(read(log).find("protected input") != std::string::npos);

    const auto invalid = dir / "invalid.wav";
    const auto unsupportedEncoding = dir / "unsupported-encoding.wav";
    const auto silent = dir / "silent.wav";
    const auto nonPeriodic = dir / "non-periodic.wav";
    const auto shortBar = dir / "short-bar.wav";
    const auto ambiguous = dir / "uniform.wav";
    const auto unsupported = dir / "click5.wav";
    const auto absent = dir / "absent.stg";
    write(invalid, "RIFF");
    auto unsupportedBytes = originalWav;
    unsupportedBytes.at(20) = 7;  // WAVE_FORMAT_MULAW is outside the supported PCM/float set.
    write(unsupportedEncoding, unsupportedBytes);
    writeWav(silent, std::vector<int16_t>(6 * kSampleRate));
    auto oneClick = clicks(4, 1);
    oneClick.resize(6 * kSampleRate);
    writeWav(nonPeriodic, oneClick);
    writeWav(shortBar, clicks(4, 4, 2 * kSampleRate));
    writeWav(ambiguous, clicks(1, 24));
    writeWav(unsupported, clicks(5, 30));
    rejected(wav4, dir / "wrong.mid", "must end with .stg");
    for (const char* filename : {"z.stg ", "z.stg.", "z.STG .", "z.stg\t"}) {
        rejected(wav4, dir / filename, "must end with .stg");
    }
    rejected(invalid, absent, "RIFF");
    rejected(unsupportedEncoding, absent, "unsupported format tag");
    rejected(silent, absent, "unusable WAV quality");
    rejected(nonPeriodic, absent, "unusable beat grid");
    rejected(shortBar, absent, "no complete bar", {"--min-confidence", "0"});
    rejected(ambiguous, absent, "no complete bar", {"--min-confidence", "0"});
    rejected(unsupported, absent, "no complete bar", {"--min-confidence", "0"});
    rejected(wav4, absent, "beat confidence below", {"--min-confidence", "1"});
    rejected(wav4, absent, "must be in [0,1]", {"--min-confidence", "nan"});
    const auto missingDir = dir / "missing-directory";
    rejected(wav4, missingDir / "out.stg", "output directory must already exist");
    CHECK(!fs::exists(missingDir));

    std::string error;
    CHECK(!publish::publishFilesTransactional({{absent, {'M', 'T', 'h', 'd'}, publish::PublishFileKind::NativeStg}}, false, error));
    CHECK(!fs::exists(absent) && error.find("native .stg validation failed") != std::string::npos);
    std::set<fs::path> expected{log, wav4, wav3, out4, out3, copiedWav, repeat, already, alias,
                                invalid, unsupportedEncoding, silent, nonPeriodic, shortBar, ambiguous, unsupported};
    for (const auto& entry : fs::directory_iterator(dir)) CHECK(expected.erase(entry.path()) == 1);
    CHECK(expected.empty());
    bridgeSeam();
    fs::remove_all(dir);
    return failures == 0 ? 0 : 1;
}
