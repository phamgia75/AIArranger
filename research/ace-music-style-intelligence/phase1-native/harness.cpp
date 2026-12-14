// Phase 1 (L1, synthetic only) harness: CanonicalStyle -> repo writer -> repo validator -> research decoder.
// Research-only. Links against the repo's built libraries; changes nothing in src/.
#include <algorithm>
#include <functional>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <sstream>
#include <tuple>

#include "media/panative/canonical_style.h"
#include "media/panative/stg_native_writer.h"
#include "media/panative/stg_validator.h"
#include "stg_decode.h"
#include "strict_preflight.h"

#include <cmath>
#include <iomanip>
using namespace ai_arranger::media::panative;
// Copy of the writer's internal tempo formatter (stg_native_writer.cpp:26-36; not exported).
static std::string formatCanonicalTempoBpm(double bpm) {
    std::ostringstream o; o.imbue(std::locale::classic());
    const double r = std::round(bpm);
    if (std::fabs(bpm - r) < 1e-6) o << static_cast<long long>(r); else o << std::fixed << std::setprecision(2) << bpm;
    return o.str();
}
using research::phase1::decodeStg;

static const int kGm2Kits[] = {0, 8, 16, 24, 25, 32, 40, 48, 56};

// ---------- fixtures ----------
// Line format written by make_fixtures.py:
// STYLE <name> <tempo> <num> <den>
// ELEM <index> <bars> <num> <den> <loop 0|1>
// TRACK <role> <msb> <lsb> <program>
// NOTE <tick> <dur> <pitch> <vel>
// CC <tick> <controller> <value>
// PB <tick> <value>
bool loadFixture(const std::string& path, CanonicalStyle& s, std::string& err) {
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

// Seeded random style within the writer's documented envelope (CV1, factory GM2, notes/CC/PB only).
CanonicalStyle randomStyle(std::mt19937& rng, int id, bool allowSamePitchOverlap) {
    auto U = [&](int a, int b) { return std::uniform_int_distribution<int>(a, b)(rng); };
    CanonicalStyle s;
    s.identity = "Random" + std::to_string(id);
    s.provenance = "phase1 seeded random";
    const int meters[][2] = {{4, 4}, {3, 4}, {6, 8}, {12, 8}, {2, 4}, {5, 4}, {7, 8}};
    const auto& dm = meters[U(0, 6)];
    s.defaultMeter = {dm[0], dm[1]};
    s.tempoBpm = U(0, 1) ? double(U(40, 240)) : U(4000, 24000) / 100.0;  // writer resolution: 2 decimals
    for (size_t i = 0; i < s.elements.size(); ++i) {
        auto& el = s.elements[i];
        el.meter = s.defaultMeter;
        if (U(0, 3) == 0) continue;
        const auto& m = U(0, 4) == 0 ? meters[U(0, 6)] : dm;
        el.present = true; el.meter = {m[0], m[1]}; el.bars = U(1, 8);
        el.loop = (i >= 3 && i <= 6) ? true : U(0, 3) == 0; el.oneShot = !el.loop;
        el.loopEnd = int64_t(el.bars) * m[0] * (1536 / m[1]);
        CanonicalCv cv;
        std::vector<int> roles = {1, 2, 3, 4, 5, 6, 7, 8};
        std::shuffle(roles.begin(), roles.end(), rng);
        roles.resize(size_t(U(1, 8)));
        for (int role : roles) {
            CanonicalTrack t; t.role = role; t.sound.selectionKnown = true;
            if (role == 2 || role == 3) { t.sound.bankMsb = 120; t.sound.bankLsb = 0; t.sound.program = kGm2Kits[U(0, 8)]; }
            else { t.sound.bankMsb = 121; t.sound.bankLsb = U(0, 3); t.sound.program = U(0, 127); }
            std::map<int, int64_t> busyUntil;
            const int n = U(0, 60);
            std::vector<CanonicalEvent> evs;
            for (int k = 0; k < n; ++k) {
                CanonicalEvent e;
                e.tick = U(0, int(el.loopEnd - 1));
                const int kind = U(0, 9);
                if (kind < 7) {
                    e.kind = EventKind::Note; e.pitch = U(0, 127); e.velocity = U(1, 127);
                    e.duration = U(1, int(std::min<int64_t>(el.loopEnd - e.tick, 1536)));
                } else if (kind < 9) {
                    e.kind = EventKind::ControlChange; e.controller = U(1, 127); if (e.controller == 32) e.controller = 7; e.value = U(0, 127);
                } else { e.kind = EventKind::PitchBend; e.value = U(0, 16383); }
                evs.push_back(e);
            }
            std::stable_sort(evs.begin(), evs.end(), [](const auto& a, const auto& b) { return a.tick < b.tick; });
            for (auto& e : evs) {
                if (e.kind == EventKind::Note && !allowSamePitchOverlap) {
                    auto it = busyUntil.find(e.pitch);
                    if (it != busyUntil.end() && e.tick < it->second) continue;  // keep same-pitch notes disjoint
                    busyUntil[e.pitch] = e.tick + e.duration;
                }
                t.events.push_back(e);
            }
            cv.tracks.push_back(t);
        }
        el.cvs.push_back(cv);
    }
    return s;
}

// ---------- projection: what the writer can carry ----------
using Key = std::tuple<int64_t, int, int, int, int, int64_t, int>;
Key key(const CanonicalEvent& e) { return {e.tick, int(e.kind), e.pitch, e.controller, e.value, e.duration, e.velocity}; }

std::string describe(const CanonicalStyle& s) {
    std::ostringstream o;
    o << "tempo=" << formatCanonicalTempoBpm(s.tempoBpm) << " meter=" << s.defaultMeter.numerator << "/" << s.defaultMeter.denominator << "\n";
    for (size_t i = 0; i < s.elements.size(); ++i) {
        const auto& e = s.elements[i];
        o << kElementMappings[i].name << " present=" << e.present;
        if (!e.present) { o << "\n"; continue; }
        o << " meter=" << e.meter.numerator << "/" << e.meter.denominator << " bars=" << e.bars << " loop=" << e.loop
          << " len=" << (e.loopEnd - e.loopStart) << " cvs=" << e.cvs.size() << "\n";
        std::vector<const CanonicalTrack*> ts;
        for (const auto& cv : e.cvs) for (const auto& t : cv.tracks) ts.push_back(&t);
        std::sort(ts.begin(), ts.end(), [](auto a, auto b) { return a->role < b->role; });
        for (const auto* t : ts) {
            o << " role=" << t->role << " sel=" << t->sound.bankMsb << "/" << t->sound.bankLsb << "/" << t->sound.program << "\n";
            std::vector<Key> ks;
            for (const auto& ev : t->events) {
                CanonicalEvent p = ev; p.tick -= e.loopStart;
                if (p.kind == EventKind::Sustain || p.kind == EventKind::Expression || p.kind == EventKind::Mix) p.kind = EventKind::ControlChange;
                if (p.kind != EventKind::Note) { p.duration = 0; p.velocity = 0; p.pitch = 0; }
                if (p.kind != EventKind::ControlChange) p.controller = 0;
                if (p.kind == EventKind::Note) p.value = 0;
                ks.push_back(key(p));
            }
            std::sort(ks.begin(), ks.end());
            for (const auto& k : ks)
                o << "  " << std::get<0>(k) << " k" << std::get<1>(k) << " p" << std::get<2>(k) << " c" << std::get<3>(k) << " v" << std::get<4>(k)
                  << " d" << std::get<5>(k) << " vel" << std::get<6>(k) << "\n";
        }
    }
    return o.str();
}

struct Stats { int cases = 0, built = 0, valid = 0, decoded = 0, equal = 0, fixedPoint = 0; };

bool roundTrip(const CanonicalStyle& g, Stats& st, std::string* firstDiff, std::string* bytesOut = nullptr) {
    ++st.cases;
    auto b = buildStructuralStg(g);
    if (!b.ok()) { if (firstDiff) *firstDiff = "build failed: " + b.message; return false; }
    ++st.built;
    if (bytesOut) *bytesOut = b.bytes;
    auto v = validateNativeStg(b.bytes, true);
    if (!v.ok()) { if (firstDiff) *firstDiff = "validator rejected writer output: " + v.error; return false; }
    ++st.valid;
    auto d = decodeStg(b.bytes);
    if (!d.ok) { if (firstDiff) *firstDiff = "decode failed: " + d.error; return false; }
    ++st.decoded;
    const std::string a = describe(g), c = describe(d.style);
    if (a != c) {
        if (firstDiff) {
            std::istringstream x(a), y(c); std::string lx, ly; int line = 0;
            while (true) { bool gx = bool(std::getline(x, lx)), gy = bool(std::getline(y, ly)); ++line;
                if (!gx && !gy) break; if (lx != ly || gx != gy) { *firstDiff = "line " + std::to_string(line) + ": want [" + lx + "] got [" + ly + "]"; break; } }
        }
        return false;
    }
    ++st.equal;
    // fixed point: write(decode(write(G))) == write(G)
    CanonicalStyle d2 = d.style;
    d2.provenance = "decoded";
    auto b2 = buildStructuralStg(d2);
    if (b2.ok() && b2.bytes == b.bytes) ++st.fixedPoint;
    else if (firstDiff) *firstDiff = "not a fixed point" + (b2.ok() ? std::string() : ": " + b2.message);
    return true;
}

int main(int argc, char** argv) {
    std::string fixtureDir = argc > 1 ? argv[1] : "fixtures";
    int failures = 0;
    std::cout << "{\n";
    // 1. golden fixtures from P3 genres
    {
        Stats st; std::string bytes;
        const char* names[] = {"bolero", "slow_rock", "rumba"};
        for (const char* n : names) {
            CanonicalStyle g; std::string err;
            if (!loadFixture(fixtureDir + "/" + n + ".txt", g, err)) { std::cerr << n << ": " << err << "\n"; ++failures; continue; }
            auto ve = validateCanonicalStyle(g);
            if (!ve.empty()) { std::cerr << n << ": canonical invalid: " << ve.front() << "\n"; ++failures; continue; }
            std::string diff;
            if (!roundTrip(g, st, &diff, &bytes) || !diff.empty()) { std::cerr << n << ": " << diff << "\n"; ++failures; }
            std::ofstream(std::string("out/") + n + ".stg", std::ios::binary) << bytes;
        }
        std::cout << "  \"golden\": {\"cases\": " << st.cases << ", \"built\": " << st.built << ", \"valid\": " << st.valid << ", \"decoded\": " << st.decoded
                  << ", \"equal\": " << st.equal << ", \"fixed_point\": " << st.fixedPoint << "},\n";
    }
    // 2. seeded random styles
    std::mt19937 rng(20261214);
    {
        Stats st; int shown = 0;
        for (int i = 0; i < 500; ++i) {
            auto g = randomStyle(rng, i, false);
            if (!validateCanonicalStyle(g).empty()) { std::cerr << "random " << i << " invalid: " << validateCanonicalStyle(g).front() << "\n"; ++failures; continue; }
            std::string diff;
            roundTrip(g, st, &diff);
            if (!diff.empty() && diff != "not a fixed point" && shown++ < 8) std::cerr << "random " << i << ": " << diff << "\n";
        }
        failures += st.cases - st.fixedPoint;
        std::cout << "  \"random\": {\"cases\": " << st.cases << ", \"built\": " << st.built << ", \"valid\": " << st.valid << ", \"decoded\": " << st.decoded
                  << ", \"equal\": " << st.equal << ", \"fixed_point\": " << st.fixedPoint << "},\n";
    }
    // 2b. tempo precision probe: tempos with more than 2 decimals
    {
        int n = 0, stageEqualsSmf = 0, fixed = 0;
        for (int i = 0; i < 200; ++i) {
            CanonicalStyle g; std::string err; loadFixture(fixtureDir + "/bolero.txt", g, err);
            g.tempoBpm = 40.0 + i * 0.7531;  // most have >2 decimals
            auto b = buildStructuralStg(g); if (!b.ok()) continue; ++n;
            auto d = decodeStg(b.bytes);
            const uint32_t usStage = uint32_t(60000000.0 / d.style.tempoBpm), usSmf = uint32_t(60000000.0 / g.tempoBpm);
            if (usStage == usSmf) ++stageEqualsSmf;
            d.style.provenance = "decoded"; auto b2 = buildStructuralStg(d.style);
            if (b2.ok() && b2.bytes == b.bytes) ++fixed;
        }
        std::cout << "  \"tempo_precision_probe\": {\"cases\": " << n << ", \"stage_tempo_matches_smf_tempo\": " << stageEqualsSmf << ", \"fixed_point\": " << fixed << "},\n";
    }
    // 2c. research preflight false positives on accepted inputs (golden + the same 500 random seeds)
    {
        int n = 0, flagged = 0; std::map<std::string, int> why;
        for (const char* nm : {"bolero", "slow_rock", "rumba"}) { CanonicalStyle g; std::string e; loadFixture(fixtureDir + "/" + std::string(nm) + ".txt", g, e); ++n; auto sp = research::phase1::strictPreflight(g); if (!sp.empty()) { ++flagged; ++why[sp.front().substr(0, 2)]; } }
        std::mt19937 r3(20261214);
        for (int i = 0; i < 500; ++i) { auto g = randomStyle(r3, i, false); ++n; auto sp = research::phase1::strictPreflight(g); if (!sp.empty()) { ++flagged; ++why[sp.front().substr(0, 2)]; } }
        std::cout << "  \"research_preflight_on_valid_inputs\": {\"cases\": " << n << ", \"flagged\": " << flagged;
        for (auto& [k, v] : why) std::cout << ", \"" << k << "\": " << v;
        std::cout << "},\n";
    }
    // 3. known-lossy probe: same-pitch overlapping notes (not counted as failures; measures ambiguity)
    {
        Stats st; int overlapCases = 0; std::map<std::string, int> overlapRefused;
        for (int i = 0; i < 200; ++i) {
            auto g = randomStyle(rng, 1000 + i, true);
            if (!validateCanonicalStyle(g).empty()) continue;
            ++overlapCases;
            std::string diff;
            roundTrip(g, st, &diff);
            if (diff.rfind("decode failed", 0) == 0) ++overlapRefused[diff];
        }
        std::cout << "  \"overlap_probe\": {\"cases\": " << overlapCases << ", \"built\": " << st.built << ", \"decoded\": " << st.decoded << ", \"equal\": " << st.equal << ", \"refusals\": {";
        bool first = true; for (auto& [k, v] : overlapRefused) { std::cout << (first ? "" : ", ") << "\"" << k << "\": " << v; first = false; }
        std::cout << "}},\n";
    }
    // 4. negative: byte mutations of a valid file must be rejected by the validator or the decoder, never crash
    {
        std::ifstream f("out/bolero.stg", std::ios::binary); std::string base((std::istreambuf_iterator<char>(f)), {});
        int n = 0, valRejected = 0, decRejected = 0, bothAccepted = 0, acceptedAndChanged = 0;
        std::mt19937 r2(7);
        const auto ref = decodeStg(base);
        const std::string refDesc = describe(ref.style);
        for (int i = 0; i < 10000 && !base.empty(); ++i) {
            std::string m = base;
            const int kind = int(r2() % 4);
            const size_t pos = r2() % m.size();
            if (kind == 0) m[pos] = char(m[pos] ^ (1 << (r2() % 8)));
            else if (kind == 1) m[pos] = char(r2());
            else if (kind == 2) m.erase(pos, 1 + r2() % 8);
            else m.insert(pos, std::string(1 + r2() % 8, char(r2())));
            ++n;
            const bool v = validateNativeStg(m, true).ok();
            const auto d = decodeStg(m);
            if (!v) ++valRejected;
            if (!d.ok) ++decRejected;
            if (v && d.ok) { ++bothAccepted; if (describe(d.style) != refDesc) ++acceptedAndChanged; }
        }
        std::cout << "  \"byte_mutation\": {\"cases\": " << n << ", \"validator_rejected\": " << valRejected << ", \"decoder_rejected\": " << decRejected
                  << ", \"both_accepted\": " << bothAccepted << ", \"both_accepted_semantics_changed\": " << acceptedAndChanged << "},\n";
    }
    // 5. semantic mutants: each change to G must change the decoded result
    {
        CanonicalStyle g; std::string err; loadFixture(fixtureDir + "/rumba.txt", g, err);
        int n = 0, detected = 0;
        auto check = [&](const char* what, auto mutate) {
            CanonicalStyle m = g; mutate(m); ++n;
            if (!validateCanonicalStyle(m).empty()) { std::cerr << "mutant invalid: " << what << "\n"; return; }
            auto b = buildStructuralStg(m); auto b0 = buildStructuralStg(g);
            auto d = decodeStg(b.bytes), d0 = decodeStg(b0.bytes);
            if (b.ok() && d.ok && describe(d.style) != describe(d0.style)) ++detected; else std::cerr << "mutant NOT detected: " << what << "\n";
        };
        auto firstNote = [](CanonicalStyle& s) -> CanonicalEvent& { for (auto& e : s.elements) if (e.present) for (auto& t : e.cvs[0].tracks) for (auto& ev : t.events) if (ev.kind == EventKind::Note) return ev; throw 0; };
        check("note pitch +1", [&](auto& s) { firstNote(s).pitch += 1; });
        check("note velocity -1", [&](auto& s) { firstNote(s).velocity -= 1; });
        check("note duration -1", [&](auto& s) { firstNote(s).duration -= 1; });
        check("note tick +1", [&](auto& s) { auto& e = firstNote(s); e.tick += 1; e.duration -= 1; });
        check("tempo +1", [&](auto& s) { s.tempoBpm += 1; });
        check("tempo +0.01", [&](auto& s) { s.tempoBpm += 0.01; });
        check("program +1", [&](auto& s) { for (auto& e : s.elements) if (e.present) { e.cvs[0].tracks.back().sound.program ^= 1; return; } });
        check("drop a track", [&](auto& s) { for (auto& e : s.elements) if (e.present && e.cvs[0].tracks.size() > 1) { e.cvs[0].tracks.pop_back(); return; } });
        check("drop an element", [&](auto& s) { for (auto& e : s.elements) if (e.present) { e.present = false; e.cvs.clear(); e.bars = 0; e.loopEnd = 0; e.loop = e.oneShot = false; e.meter = s.defaultMeter; return; } });
        check("loop -> one-shot", [&](auto& s) { for (auto& e : s.elements) if (e.present && e.loop) { e.loop = false; e.oneShot = true; return; } });
        check("role swap", [&](auto& s) { for (auto& e : s.elements) if (e.present) for (auto& t : e.cvs[0].tracks) if (t.role == 4) { t.role = 5; return; } });
        check("drop one note", [&](auto& s) { for (auto& e : s.elements) if (e.present) for (auto& t : e.cvs[0].tracks) if (!t.events.empty()) { t.events.pop_back(); return; } });
        std::cout << "  \"semantic_mutants\": {\"cases\": " << n << ", \"detected\": " << detected << "},\n";
        failures += n - detected;
    }
    // 5b. negative tests from PHASE1_TEST_DESIGN §3.3: each must be rejected (canonical validator or writer), never silently written
    {
        CanonicalStyle g; std::string err; loadFixture(fixtureDir + "/bolero.txt", g, err);
        auto var1 = [](CanonicalStyle& s) -> CanonicalElement& { return s.elements[3]; };
        int n = 0, rejected = 0, rejectedStrict = 0;
        std::cout << "  \"design_negatives\": {";
        auto neg = [&](const char* what, std::function<void(CanonicalStyle&)> f) {
            CanonicalStyle m = g; f(m); ++n;
            std::string verdict;
            auto ve = validateCanonicalStyle(m);
            if (!ve.empty()) verdict = "rejected (canonical): " + ve.front();
            else { auto b = buildStructuralStg(m); verdict = b.ok() ? "WRITTEN SILENTLY" : "rejected (writer): " + b.message; }
            if (verdict.rfind("rejected", 0) == 0) { ++rejected; ++rejectedStrict; }
            else { const auto sp = research::phase1::strictPreflight(m); if (!sp.empty()) { ++rejectedStrict; verdict += "; research preflight: " + sp.front(); } else ++failures; }
            std::cout << (n > 1 ? ", " : "") << "\"" << what << "\": \"" << verdict << "\"";
        };
        neg("user-bank sound", [&](auto& s) { auto& t = var1(s).cvs[0].tracks[0]; t.sound.bankMsb = 121; t.sound.bankLsb = 64; t.sound.isUserBank = true; });
        neg("missing Var1", [&](auto& s) { auto& e = var1(s); e = CanonicalElement{}; e.meter = s.defaultMeter; });
        neg("same-key overlapping notes", [&](auto& s) { auto& t = var1(s).cvs[0].tracks[0]; auto e = t.events[0]; e.kind = EventKind::Note; e.duration = 200; e.pitch = 40; e.velocity = 90; auto e2 = e; e2.tick += 50;
            t.events.insert(t.events.begin(), {e, e2}); std::stable_sort(t.events.begin(), t.events.end(), [](auto& a, auto& b) { return a.tick < b.tick; }); });
        neg("element length 0", [&](auto& s) { auto& e = var1(s); e.bars = 0; e.loopEnd = 0; for (auto& t : e.cvs[0].tracks) t.events.clear(); });
        neg("tempo 2 BPM", [](auto& s) { s.tempoBpm = 2; });
        neg("tempo 1200 BPM", [](auto& s) { s.tempoBpm = 1200; });
        neg("meter 4/3", [&](auto& s) { var1(s).meter = {4, 3}; });
        neg("meter 0/4", [&](auto& s) { var1(s).meter = {0, 4}; });
        neg("CV2 request", [&](auto& s) { auto cv = var1(s).cvs[0]; cv.cvIndex = 2; var1(s).cvs.push_back(cv); });
        neg("chord following requested", [&](auto& s) { var1(s).cvs[0].tracks[0].chordFollow = {Knowledge::Known, 1}; });
        std::cout << "},\n";
        std::cout << "  \"design_negatives_summary\": {\"cases\": " << n << ", \"rejected_by_repo\": " << rejected << ", \"rejected_with_research_preflight\": " << rejectedStrict << "},\n";
    }
    // 6. information-loss audit: set one canonical field, write, decode, see whether it survives
    {
        CanonicalStyle g; std::string err; loadFixture(fixtureDir + "/rumba.txt", g, err);
        auto var1 = [](CanonicalStyle& s) -> CanonicalElement& { return s.elements[3]; };
        struct Probe { const char* field; std::function<void(CanonicalStyle&)> set; std::function<bool(const CanonicalStyle&, const CanonicalStyle&)> kept; };
        std::vector<Probe> probes = {
            {"identity", [](auto& s) { s.identity = "BoleroTest"; }, [](auto& a, auto& b) { return a.identity == b.identity; }},
            {"provenance", [](auto& s) { s.provenance = "owner-supplied"; }, [](auto& a, auto& b) { return a.provenance == b.provenance; }},
            {"loopStart>0", [&](auto& s) { auto& e = var1(s); e.loopStart = 384; e.loopEnd += 384; for (auto& t : e.cvs[0].tracks) for (auto& ev : t.events) ev.tick += 384; },
                [&](auto& a, auto& b) { return var1(const_cast<CanonicalStyle&>(a)).loopStart == var1(const_cast<CanonicalStyle&>(b)).loopStart; }},
            {"event channel", [&](auto& s) { for (auto& ev : var1(s).cvs[0].tracks[0].events) ev.channel = 10; },
                [&](auto& a, auto& b) { return var1(const_cast<CanonicalStyle&>(b)).cvs[0].tracks[0].events[0].channel == 10; }},
            {"track chordFollow/NTR/limits", [&](auto& s) { auto& t = var1(s).cvs[0].tracks[0]; t.chordFollow = {Knowledge::Known, 1}; t.ntr = {Knowledge::Known, 2}; t.limitLow = {Knowledge::Known, 30}; t.limitHigh = {Knowledge::Known, 60}; },
                [&](auto& a, auto& b) { return var1(const_cast<CanonicalStyle&>(b)).cvs[0].tracks[0].ntr.state == Knowledge::Known; }},
            {"referenceRoot/Chord", [&](auto& s) { var1(s).cvs[0].referenceRoot = 9; var1(s).cvs[0].referenceChord = "Minor"; },
                [&](auto& a, auto& b) { return var1(const_cast<CanonicalStyle&>(b)).cvs[0].referenceRoot == 9; }},
            {"Sustain kind", [&](auto& s) { auto& t = var1(s).cvs[0].tracks[0]; CanonicalEvent e; e.kind = EventKind::Sustain; e.controller = 64; e.value = 127; e.tick = 0; t.events.insert(t.events.begin(), e); },
                [&](auto& a, auto& b) { for (auto& ev : var1(const_cast<CanonicalStyle&>(b)).cvs[0].tracks[0].events) if (ev.kind == EventKind::Sustain) return true; return false; }},
            {"tempo 3 decimals", [](auto& s) { s.tempoBpm = 104.125; }, [](auto& a, auto& b) { return a.tempoBpm == b.tempoBpm; }},
        };
        std::vector<std::pair<std::string, std::string>> refused;
        std::cout << "  \"loss_audit\": {";
        bool first = true;
        for (auto& p : probes) {
            CanonicalStyle m = g; p.set(m);
            std::string verdict;
            if (!validateCanonicalStyle(m).empty()) verdict = "canonical-invalid: " + validateCanonicalStyle(m).front();
            else { auto b = buildStructuralStg(m); if (!b.ok()) verdict = "writer refuses: " + b.message;
                else { auto d = decodeStg(b.bytes); verdict = !d.ok ? "decode failed" : p.kept(m, d.style) ? "kept" : "dropped silently"; } }
            std::cout << (first ? "" : ", ") << "\"" << p.field << "\": \"" << verdict << "\""; first = false;
        }
        // writer refusals
        auto refuse = [&](const char* what, std::function<void(CanonicalStyle&)> f) {
            CanonicalStyle m = g; f(m); auto b = buildStructuralStg(m);
            std::cout << ", \"" << what << "\": \"" << (b.ok() ? std::string("accepted") : "writer refuses: " + b.message) << "\"";
        };
        refuse("second CV", [&](auto& s) { auto cv = var1(s).cvs[0]; cv.cvIndex = 2; var1(s).cvs.push_back(cv); });
        refuse("user bank sound", [&](auto& s) { auto& t = var1(s).cvs[0].tracks[0]; t.sound.bankMsb = 121; t.sound.bankLsb = 64; t.sound.isUserBank = true; });
        refuse("unknown sound selection", [&](auto& s) { var1(s).cvs[0].tracks[0].sound.selectionKnown = false; });
        refuse("keyswitch", [&](auto& s) { auto& t = var1(s).cvs[0].tracks[0]; CanonicalEvent e; e.kind = EventKind::Keyswitch; e.pitch = 20; e.velocity = 64; e.duration = 10; e.articulation = "x"; t.events.insert(t.events.begin(), e); });
        refuse("CC0 in events", [&](auto& s) { auto& t = var1(s).cvs[0].tracks[0]; CanonicalEvent e; e.kind = EventKind::ControlChange; e.controller = 0; e.value = 1; t.events.insert(t.events.begin(), e); });
        std::cout << "}\n";
    }
    std::cout << "}\n";
    return failures ? 1 : 0;
}
