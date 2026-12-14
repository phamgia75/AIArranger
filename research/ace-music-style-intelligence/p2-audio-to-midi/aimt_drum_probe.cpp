// Research probe (no product change): runs the repo's src/aimt zero-ML percussion decomposer on a WAV file and prints
// its hits as JSON lines {"onset_s":..,"pitch":..}. Grid: the repo's own beat tracker, or, with a second argument, a
// text file "beats: t t t\ndownbeats: t t t" from the P2 tracker.
// Build: g++ -std=c++20 -O2 -I REPO/src/aimt aimt_drum_probe.cpp REPO/src/aimt/dsp/*.cpp -o aimt_drum_probe
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "dsp/beat_tracker.h"
#include "dsp/percussion_decomposer.h"
#include "dsp/wav_reader.h"

using namespace ai_arranger::aimt::dsp;

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: aimt_drum_probe in.wav [grid.txt]\n");
        return 2;
    }
    WavAudio a;
    std::string err;
    if (!readWavFile(argv[1], a, err)) {
        std::fprintf(stderr, "wav: %s\n", err.c_str());
        return 2;
    }
    BeatGrid g;
    if (argc > 2) {
        std::ifstream f(argv[2]);
        std::string line;
        while (std::getline(f, line)) {
            std::istringstream is(line);
            std::string key;
            is >> key;
            double t;
            while (is >> t) (key == "beats:" ? g.beats_s : g.downbeats_s).push_back(t);
        }
        g.time_sig_num = 4;
        g.confidence = 1.0;
        if (g.beats_s.size() > 1) g.tempo_bpm = 60.0 * (g.beats_s.size() - 1) / (g.beats_s.back() - g.beats_s.front());
    } else {
        g = trackBeats(a.mono, a.sample_rate);
    }
    PercussionDecomposition d = decomposePercussion(a.mono, a.sample_rate, g);
    std::printf("{\"ok\":%s,\"grid_beats\":%zu,\"hits\":%zu}\n", d.ok ? "true" : "false", g.beats_s.size(), d.hits.size());
    for (const auto& h : d.hits) std::printf("{\"onset_s\":%.6f,\"pitch\":%u}\n", h.onset_s, unsigned(h.midi_pitch));
    return 0;
}
