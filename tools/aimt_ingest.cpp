// aimt-ingest <input.json> [--min-reliability <0..1>] [--out-mid <output.mid>]
// Exit: 0 ok, 10 parse/ingest/validation rejected, 2 I/O or CLI error.
#include <sys/stat.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "dsp/report_json.h"
#include "exporters/korg/korg_style_smf.h"
#include "ingest/style_ingester.h"
#include "ingest/transcription_parser.h"

using namespace ai_arranger;
using namespace ai_arranger::aimt;
namespace korg = ai_arranger::exporters::korg;

static std::string summary(bool ok, const std::string& err, const ingest::IngestResult* r) {
    auto esc = [](const std::string& s) { return dsp::jsonEscape(s); };
    std::string j = std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"error\":\"" + esc(err) + "\"";
    if (r) {
        j += ",\"sections\":" + std::to_string(r->korg_style.elements.size()) +
             ",\"included_tracks\":" + std::to_string(r->included_tracks) +
             ",\"emitted_notes\":" + std::to_string(r->emitted_notes) +
             ",\"dropped_notes\":" + std::to_string(r->dropped_notes) + ",\"excluded_tracks\":[";
        for (std::size_t i = 0; i < r->excluded_tracks.size(); ++i) {
            const auto& e = r->excluded_tracks[i];
            j += (i ? "," : "") + std::string("{\"role\":\"") + esc(e.role) + "\",\"section_id\":\"" + esc(e.section_id) +
                 "\",\"reason\":\"" + esc(e.reason) + "\"}";
        }
        j += "],\"validate_errors\":[";
        for (std::size_t i = 0; i < r->validate_errors.size(); ++i) j += (i ? "," : "") + std::string("\"") + esc(r->validate_errors[i]) + "\"";
        j += std::string("],\"hardware_verified\":false,\"l3_status\":\"NOT_TESTED\"");
    }
    return j + "}\n";
}

int main(int argc, char** argv) {
    std::string in, out;
    float minRel = 0.5f;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--min-reliability") && i + 1 < argc) {
            char* end = nullptr;
            const double v = std::strtod(argv[++i], &end);
            if (*end || !(v >= 0.0 && v <= 1.0)) { std::fprintf(stderr, "aimt-ingest: --min-reliability must be in [0,1]\n"); return 2; }
            minRel = float(v);
        } else if (!std::strcmp(argv[i], "--out-mid") && i + 1 < argc && out.empty()) out = argv[++i];
        else if (in.empty() && argv[i][0] != '-') in = argv[i];
        else { in.clear(); break; }
    }
    if (in.empty()) {
        std::fprintf(stderr, "usage: aimt-ingest <input.json> [--min-reliability <0..1>] [--out-mid <output.mid>]\n");
        return 2;
    }
    struct stat st{};
    if (::stat(in.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || std::size_t(st.st_size) > ingest::kMaxJsonBytes) {
        std::fprintf(stderr, "aimt-ingest: input missing, not a regular file, or larger than 16 MiB\n");
        return 2;
    }
    std::string text(std::size_t(st.st_size), '\0');
    std::FILE* f = std::fopen(in.c_str(), "rb");
    if (!f || std::fread(text.data(), 1, text.size(), f) != text.size()) {
        if (f) std::fclose(f);
        std::fprintf(stderr, "aimt-ingest: cannot read input\n");
        return 2;
    }
    std::fclose(f);

    int code = 0;
    std::string json;
    std::string mid;
    auto parsed = ingest::parseAimtTranscriptionV1(text);
    if (auto* err = std::get_if<std::string>(&parsed)) {
        json = summary(false, *err, nullptr);
        code = 10;
    } else {
        const auto r = ingest::ingest(std::get<ingest::AimtTranscription>(parsed), minRel);
        json = summary(r.ok, r.error, &r);
        if (!r.ok || !r.validate_errors.empty()) code = 10;
        else if (!out.empty()) {
            const auto w = korg::write(r.korg_style);
            if (!w.ok) { json = summary(false, w.error, &r); code = 10; }
            else mid.assign(w.bytes.begin(), w.bytes.end());
        }
    }
    if (std::fputs(json.c_str(), stdout) == EOF || std::fflush(stdout) != 0 || std::ferror(stdout)) {
        std::fprintf(stderr, "aimt-ingest: cannot write to stdout\n");
        return 2;
    }
    if (code == 0 && !out.empty()) {
        std::string err;
        if (!dsp::writeFileNoClobber(out, mid, err)) { std::fprintf(stderr, "aimt-ingest: %s\n", err.c_str()); return 2; }
    }
    return code;
}
