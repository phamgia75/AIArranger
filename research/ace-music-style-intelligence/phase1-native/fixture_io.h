// Fixture line format shared by the harness and stg_roundtrip (research-only).
#pragma once
#include <algorithm>
#include <fstream>
#include <sstream>
#include <string>
#include "media/panative/canonical_style.h"
using namespace ai_arranger::media::panative;

// ---------- fixtures ----------
// Line format written by make_fixtures.py:
// STYLE <name> <tempo> <num> <den>
// ELEM <index> <bars> <num> <den> <loop 0|1>
// TRACK <role> <msb> <lsb> <program>
// NOTE <tick> <dur> <pitch> <vel>
// CC <tick> <controller> <value>
// PB <tick> <value>
inline bool loadFixture(const std::string& path, CanonicalStyle& s, std::string& err) {
    std::ifstream in(path);
    if (!in) { err = "cannot open"; return false; }
    s = CanonicalStyle{};
    s.provenance = "phase1 synthetic fixture " + path;
    CanonicalElement* el = nullptr;
    CanonicalTrack* tr = nullptr;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream l(line);
        std::string k;
        if (!(l >> k) || k[0] == '#') continue;
        if (k == "STYLE") { l >> s.identity >> s.tempoBpm >> s.defaultMeter.numerator >> s.defaultMeter.denominator; }
        else if (k == "ELEM") {
            int idx, bars, num, den, loop; l >> idx >> bars >> num >> den >> loop;
            el = &s.elements.at(size_t(idx));
            el->present = true; el->bars = bars; el->meter = {num, den}; el->loop = loop; el->oneShot = !loop;
            el->loopStart = 0; el->loopEnd = int64_t(bars) * num * (1536 / den);
            el->cvs.assign(1, CanonicalCv{});
            tr = nullptr;
        } else if (k == "TRACK") {
            CanonicalTrack t; l >> t.role >> t.sound.bankMsb >> t.sound.bankLsb >> t.sound.program; t.sound.selectionKnown = true;
            el->cvs[0].tracks.push_back(t); tr = &el->cvs[0].tracks.back();
        } else if (k == "NOTE") {
            CanonicalEvent e; e.kind = EventKind::Note; l >> e.tick >> e.duration >> e.pitch >> e.velocity; tr->events.push_back(e);
        } else if (k == "CC") {
            CanonicalEvent e; e.kind = EventKind::ControlChange; l >> e.tick >> e.controller >> e.value; tr->events.push_back(e);
        } else if (k == "PB") {
            CanonicalEvent e; e.kind = EventKind::PitchBend; l >> e.tick >> e.value; tr->events.push_back(e);
        } else { err = "bad line: " + line; return false; }
        if (!l) { err = "parse error: " + line; return false; }
    }
    // Present-element meter for absent elements follows the style default.
    for (auto& e : s.elements) if (!e.present) e.meter = s.defaultMeter;
    for (auto& e : s.elements) for (auto& cv : e.cvs) for (auto& t : cv.tracks)
        std::stable_sort(t.events.begin(), t.events.end(), [](const auto& a, const auto& b) { return a.tick < b.tick; });
    return true;
}


// Writes the writer-encodable part of a style in the same line format (inverse of loadFixture for CV1, notes/CC/PB).
inline std::string dumpFixture(const CanonicalStyle& s) {
    std::ostringstream o; o.imbue(std::locale::classic());
    o << "STYLE " << s.identity << " " << s.tempoBpm << " " << s.defaultMeter.numerator << " " << s.defaultMeter.denominator << "\n";
    for (size_t i = 0; i < s.elements.size(); ++i) {
        const auto& e = s.elements[i];
        if (!e.present) continue;
        o << "ELEM " << i << " " << e.bars << " " << e.meter.numerator << " " << e.meter.denominator << " " << (e.loop ? 1 : 0) << "\n";
        for (const auto& t : e.cvs.at(0).tracks) {
            o << "TRACK " << t.role << " " << t.sound.bankMsb << " " << t.sound.bankLsb << " " << t.sound.program << "\n";
            for (const auto& ev : t.events) {
                if (ev.kind == EventKind::Note) o << "NOTE " << ev.tick << " " << ev.duration << " " << ev.pitch << " " << ev.velocity << "\n";
                else if (ev.kind == EventKind::PitchBend) o << "PB " << ev.tick << " " << ev.value << "\n";
                else o << "CC " << ev.tick << " " << ev.controller << " " << ev.value << "\n";
            }
        }
    }
    return o.str();
}
