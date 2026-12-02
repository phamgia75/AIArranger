// aimt-analyze <input.wav> [--out <output.json>]
// Exit: 0 analyzed, 10 analyzed with hard_reject, 2 usage/I-O/malformed input.
#include <cstdio>
#include <cstring>
#include <string>

#include "dsp/audio_analyzer.h"
#include "dsp/report_json.h"
#include "dsp/wav_reader.h"

int main(int argc, char** argv) {
    using namespace ai_arranger::aimt::dsp;
    std::string in, out;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc && out.empty()) out = argv[++i];
        else if (in.empty() && argv[i][0] != '-') in = argv[i];
        else in.clear(), out.clear(), i = argc;  // any other shape is a usage error
    }
    if (in.empty()) {
        std::fprintf(stderr, "usage: aimt-analyze <input.wav> [--out <output.json>]\n");
        return 2;
    }
    WavAudio audio;
    std::string err;
    if (!readWavFile(in, audio, err)) {
        std::fprintf(stderr, "aimt-analyze: %s\n", err.c_str());
        return 2;
    }
    const AudioQualityReport rep = analyze(audio);
    const std::string json = reportToJson(rep);
    if (out.empty()) {
        if (std::fputs(json.c_str(), stdout) == EOF || std::fflush(stdout) != 0 || std::ferror(stdout)) {
            std::fprintf(stderr, "aimt-analyze: cannot write to stdout\n");
            return 2;
        }
    } else if (!writeFileNoClobber(out, json, err)) {
        std::fprintf(stderr, "aimt-analyze: %s\n", err.c_str());
        return 2;
    }
    return rep.hard_reject ? 10 : 0;
}
