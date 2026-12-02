#include "dsp/report_json.h"

#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace ai_arranger::aimt::dsp {
namespace {
std::string num(double v) {
    char b[48];
    std::snprintf(b, sizeof b, "%.9g", v);
    return b;
}
}  // namespace

std::string jsonEscape(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    std::snprintf(b, sizeof b, "\\u%04x", c);
                    o += b;
                } else {
                    o += char(c);
                }
        }
    }
    return o;
}

std::string reportToJson(const AudioQualityReport& r) {
    std::string j = "{\n";
    auto kv = [&](const char* k, const std::string& v, bool last = false) {
        j += "  \"" + std::string(k) + "\": " + v + (last ? "\n" : ",\n");
    };
    kv("schema", "\"aimt_audio_quality_v1\"");
    kv("corpus_warning", "\"SYNTHETIC_THRESHOLDS_NOT_REAL_AUDIO_CALIBRATED\"");
    kv("hardware_verified", "false");
    kv("l3_status", "\"NOT_TESTED\"");
    kv("sample_rate", std::to_string(r.sample_rate));
    kv("channels", std::to_string(r.channels));
    kv("num_frames", std::to_string(r.num_frames));
    kv("duration_s", num(r.duration_s));
    kv("peak_abs", num(r.peak_abs));
    kv("rms_dbfs", num(r.rms_dbfs));
    kv("dc_offset", num(r.dc_offset));
    kv("snr_db", num(r.snr_db));
    kv("clipped_ratio", num(r.clipped_ratio));
    kv("max_clipped_run", std::to_string(r.max_clipped_run));
    kv("loop_boundary_step", num(r.loop_boundary_step));
    kv("loop_wrap_jump", num(r.loop_wrap_jump));
    kv("attack_ms", num(r.attack_ms));
    kv("decay_ms", num(r.decay_ms));
    kv("sustain_ratio", num(r.sustain_ratio));
    kv("low_mud_ratio", num(r.low_mud_ratio));
    kv("sub_bass_ratio", num(r.sub_bass_ratio));
    kv("mid_clarity_ratio", num(r.mid_clarity_ratio));
    kv("spectral_centroid_hz", num(r.spectral_centroid_hz));
    kv("spectral_flatness", num(r.spectral_flatness));
    kv("zero_crossing_rate", num(r.zero_crossing_rate));
    std::string m = "[";
    for (std::size_t i = 0; i < r.mfcc_mean.size(); ++i) m += (i ? ", " : "") + num(r.mfcc_mean[i]);
    kv("mfcc_mean", m + "]");
    std::string f = "[";
    const auto names = flagNames(r.flags);
    for (std::size_t i = 0; i < names.size(); ++i) f += (i ? ", \"" : "\"") + jsonEscape(names[i]) + "\"";
    kv("flags", f + "]");
    kv("hard_reject", r.hard_reject ? "true" : "false", true);
    return j + "}\n";
}

bool writeFileNoClobber(const std::string& path, const std::string& content, std::string& error) {
    if (path.empty()) { error = "empty output path"; return false; }
    if (::access(path.c_str(), F_OK) == 0 || errno != ENOENT) {  // also refuses dangling symlinks / unreadable
        error = "output exists or is inaccessible; refusing to overwrite";
        return false;
    }
    const std::size_t slash = path.find_last_of('/');
    const std::string dir = slash == std::string::npos ? "" : path.substr(0, slash + 1);
    const std::string tmp = dir + ".aimt_tmp_" + std::to_string(::getpid());
    std::FILE* f = std::fopen(tmp.c_str(), "wbx");
    if (!f) { error = "cannot create temp file next to output"; return false; }
    const bool ok = std::fwrite(content.data(), 1, content.size(), f) == content.size() &&
                    std::fflush(f) == 0;
    const bool closed = std::fclose(f) == 0;
    if (!ok || !closed) { ::unlink(tmp.c_str()); error = "write failed"; return false; }
    const int rc = ::link(tmp.c_str(), path.c_str());
    const int saved = errno;
    ::unlink(tmp.c_str());
    if (rc != 0) {
        error = saved == EEXIST ? "output exists; refusing to overwrite" : "cannot publish output file";
        return false;
    }
    return true;
}

}  // namespace ai_arranger::aimt::dsp
