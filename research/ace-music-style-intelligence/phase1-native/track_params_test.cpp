// track_params_test <fixtureDir>: research check of track_params (not product code). For the three golden Styles
// and 300 random parameter sets: repo writer (parameters cleared) -> writeTrackParams -> repo validator (L1) ->
// research decoder -> every written value comes back; every leaf other than the patched PadClip descriptions is
// byte-identical; and each unwritable input is refused. Prints one JSON object.
#include <functional>
#include <iostream>
#include <map>
#include <random>
#include "fixture_io.h"
#include "media/panative/root_tree.h"
#include "media/panative/stg_native_writer.h"
#include "media/panative/stg_validator.h"
#include "stg_decode.h"
#include "track_params.h"

using research::phase1::writeTrackParams;
namespace rt = ai_arranger::media::panative::roottree;

static void flat(const rt::Node& n, const std::string& p, std::map<std::string, std::string>& out) {
    for (const auto& c : n.children) {
        const std::string q = p + "/" + c.name;
        if (c.kind == rt::Node::Leaf) out[q] = c.payload; else flat(c, q, out);
    }
}
static CanonicalStyle cleared(CanonicalStyle s) {
    for (auto& el : s.elements) for (auto& cv : el.cvs) for (auto& t : cv.tracks)
        t.ntt = t.ntr = t.limitLow = t.limitHigh = t.wrap = t.retrigger = t.chordFollow = t.bassInv = t.guitarMode = Parameter{};
    return s;
}
static void randomParams(CanonicalStyle& s, std::mt19937& r) {
    auto pick = [&](int a, int b) { return std::uniform_int_distribution<int>(a, b)(r); };
    for (auto& el : s.elements) for (auto& cv : el.cvs) for (auto& t : cv.tracks) {
        if (t.role == 2 || t.role == 3 || cv.cvIndex != 1) continue;
        if (pick(0, 3)) t.ntt = {Knowledge::Known, pick(0, 3)};
        if (pick(0, 3)) t.ntr = {Knowledge::Known, pick(0, 1)};
        if (pick(0, 3)) { int lo = pick(0, 100); t.limitLow = {Knowledge::Known, lo}; t.limitHigh = {Knowledge::Known, pick(lo, 127)}; }
        if (pick(0, 3)) t.wrap = {Knowledge::Known, pick(2, 11)};
        if (pick(0, 3)) t.retrigger = {Knowledge::Known, pick(1, 2)};
    }
}
static bool sameParams(const CanonicalStyle& a, const CanonicalStyle& b, std::string& why) {
    for (size_t i = 0; i < a.elements.size(); ++i) {
        if (!a.elements[i].present) continue;
        std::map<int, const CanonicalTrack*> got;
        for (const auto& cv : b.elements[i].cvs) for (const auto& t : cv.tracks) got[t.role] = &t;
        for (const auto& cv : a.elements[i].cvs) for (const auto& t : cv.tracks) {
            const auto* d = got[t.role];
            if (!d) { why = "track missing after decode"; return false; }
            const Parameter* x[] = {&t.ntt, &t.ntr, &t.limitLow, &t.limitHigh, &t.wrap, &t.retrigger};
            const Parameter* y[] = {&d->ntt, &d->ntr, &d->limitLow, &d->limitHigh, &d->wrap, &d->retrigger};
            for (int k = 0; k < 6; ++k)
                if (x[k]->state != y[k]->state || (x[k]->state == Knowledge::Known && x[k]->value != y[k]->value)) {
                    why = std::string(kElementMappings[i].name) + " role " + std::to_string(t.role) + " param " + std::to_string(k); return false; }
        }
    }
    return true;
}

int main(int argc, char** argv) {
    if (argc != 2) { std::cerr << "usage: track_params_test <fixtureDir>\n"; return 2; }
    int cases = 0, built = 0, patched = 0, valid = 0, decoded = 0, equal = 0, untouchedOk = 0, values = 0, failures = 0;
    std::string firstFail;
    std::mt19937 rng(20261214);
    auto run = [&](const CanonicalStyle& g) {
        ++cases;
        auto b = buildStructuralStg(cleared(g));
        if (!b.ok()) { if (firstFail.empty()) firstFail = "build: " + b.message; ++failures; return; }
        ++built;
        auto p = writeTrackParams(b.bytes, g);
        if (!p.ok) { if (firstFail.empty()) firstFail = "patch: " + p.findings.front(); ++failures; return; }
        ++patched; values += p.valuesWritten;
        if (auto v = validateNativeStg(p.bytes, true); !v.ok()) { if (firstFail.empty()) firstFail = "validator: " + v.error; ++failures; return; }
        ++valid;
        auto d = research::phase1::decodeStg(p.bytes);
        if (!d.ok) { if (firstFail.empty()) firstFail = "decode: " + d.error; ++failures; return; }
        ++decoded;
        std::string why;
        if (!sameParams(g, d.style, why)) { if (firstFail.empty()) firstFail = "values: " + why; ++failures; return; }
        ++equal;
        std::map<std::string, std::string> x, y;
        flat(rt::parse(reinterpret_cast<const uint8_t*>(b.bytes.data()), b.bytes.size()).root, "", x);
        flat(rt::parse(reinterpret_cast<const uint8_t*>(p.bytes.data()), p.bytes.size()).root, "", y);
        bool ok = x.size() == y.size();
        for (auto& [k, v] : x) {
            const bool padDesc = k.find(".pdc/ClipDescription.xml") != std::string::npos;
            if (!y.count(k) || (!padDesc && y[k] != v)) ok = false;
        }
        if (ok) ++untouchedOk; else { ++failures; if (firstFail.empty()) firstFail = "a leaf other than a PadClip description changed"; }
    };
    std::vector<CanonicalStyle> golden;
    for (const char* nm : {"bolero", "slow_rock", "rumba"}) {
        CanonicalStyle g; std::string err;
        if (!loadFixture(std::string(argv[1]) + "/" + nm + ".txt", g, err)) { std::cerr << nm << ": " << err << "\n"; return 1; }
        golden.push_back(g);
    }
    for (int i = 0; i < 300; ++i) { CanonicalStyle g = golden[i % 3]; randomParams(g, rng); run(g); }

    // Negatives: each must be refused with a finding, never written.
    int negCases = 0, negRefused = 0;
    std::string negOut;
    auto neg = [&](const char* what, std::function<void(CanonicalStyle&)> f, bool chord = false) {
        CanonicalStyle g = golden[0]; f(g); ++negCases;
        auto b = buildStructuralStg(cleared(g));
        auto p = b.ok() ? writeTrackParams(b.bytes, g, chord) : research::phase1::TrackParamPatch{};
        const bool refused = b.ok() && !p.ok && !p.findings.empty();
        if (refused) ++negRefused; else ++failures;
        negOut += std::string(negCases > 1 ? ", " : "") + "\"" + what + "\": \"" + (refused ? "refused: " + p.findings.front() : "NOT REFUSED") + "\"";
    };
    auto acc = [](CanonicalStyle& s) -> CanonicalTrack& { for (auto& t : s.elements[3].cvs[0].tracks) if (t.role >= 4) return t; return s.elements[3].cvs[0].tracks[0]; };
    auto drum = [](CanonicalStyle& s) -> CanonicalTrack* { for (auto& t : s.elements[3].cvs[0].tracks) if (t.role == 2) return &t; return nullptr; };
    neg("ntt 4", [&](auto& s) { acc(s).ntt = {Knowledge::Known, 4}; });
    neg("ntr 2", [&](auto& s) { acc(s).ntr = {Knowledge::Known, 2}; });
    neg("wrap 12", [&](auto& s) { acc(s).wrap = {Knowledge::Known, 12}; });
    neg("retrigger 0", [&](auto& s) { acc(s).retrigger = {Knowledge::Known, 0}; });
    neg("key range low only", [&](auto& s) { acc(s).limitLow = {Knowledge::Known, 40}; });
    neg("key range low > high", [&](auto& s) { acc(s).limitLow = {Knowledge::Known, 80}; acc(s).limitHigh = {Knowledge::Known, 60}; });
    neg("chord follow known", [&](auto& s) { acc(s).chordFollow = {Knowledge::Known, 1}; });
    neg("drum track ntt", [&](auto& s) { if (auto* d = drum(s)) d->ntt = {Knowledge::Known, 1}; else acc(s).ntt = {Knowledge::Known, 9}; });
    neg("original chord root C#", [&](auto& s) { s.elements[3].cvs[0].referenceRoot = 1; }, true);
    neg("original chord unknown name", [&](auto& s) { s.elements[3].cvs[0].referenceChord = "Add9"; }, true);

    // Opt-in ORIGINAL_CHORD on a verified root/chord must validate.
    int chordOk = 0;
    {
        CanonicalStyle g = golden[2];
        for (auto& el : g.elements) for (auto& cv : el.cvs) { cv.referenceRoot = 6; cv.referenceChord = "Minor7"; }
        auto b = buildStructuralStg(cleared(g));
        auto p = b.ok() ? writeTrackParams(b.bytes, g, true) : research::phase1::TrackParamPatch{};
        if (p.ok && validateNativeStg(p.bytes, true).ok() && p.bytes.find("root=\"Fs\" chord=\"Min7\"") != std::string::npos) chordOk = 1; else ++failures;
    }
    std::cout << "{\"random_param_sets\": {\"cases\": " << cases << ", \"built\": " << built << ", \"patched\": " << patched
              << ", \"repo_validator_ok\": " << valid << ", \"decoded\": " << decoded << ", \"values_round_trip\": " << equal
              << ", \"other_leaves_byte_identical\": " << untouchedOk << ", \"values_written\": " << values << "},\n"
              << " \"negatives\": {" << negOut << "},\n \"negatives_summary\": {\"cases\": " << negCases << ", \"refused\": " << negRefused << "},\n"
              << " \"original_chord_opt_in_validates\": " << chordOk << ",\n \"failures\": " << failures
              << (firstFail.empty() ? "" : ",\n \"first_failure\": \"" + firstFail + "\"") << "}\n";
    return failures ? 1 : 0;
}
