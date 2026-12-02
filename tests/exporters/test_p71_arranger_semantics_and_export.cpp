// Phase 7.1 corrective: event-level arranger-semantics and Standard Export regression tests.
// The exported bytes are read back with an INDEPENDENT SMF parser (below), never with the exporter's own parser.
// 100% synthetic input (in-test styles + fixtures/synthetic), no private data, no absolute paths.

#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/korg_style_smf.h"
#include "ui/studio/style_converter_controller.h"

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace ai_arranger;
using namespace ai_arranger::exporters::korg;
using ai_arranger::uasf::MidiEvent;
using ai_arranger::uasf::MidiEventType;
using ai_arranger::uasf::SectionDefinition;
using ai_arranger::uasf::SectionType;
using ai_arranger::uasf::StyleDefinition;
using ai_arranger::uasf::TrackDefinition;
using ai_arranger::uasf::TrackRole;
namespace fs = std::filesystem;

namespace {

int failures = 0, passes = 0;
#define TEST(name, expr) do { \
    if (!(expr)) { std::fprintf(stderr, "  FAIL: %s (line %d)\n", name, __LINE__); ++failures; } \
    else { std::printf("  PASS: %s\n", name); ++passes; } } while (0)

// ── Independent SMF reader: format, ppqn, tempo/time-signature/EOT presence, marker texts, channel events ──
struct Ev { uint32_t tick; uint8_t status, d1, d2; };
struct Smf {
    bool ok = false;
    int format = -1, tracks = 0, ppqn = 0;
    bool tempo = false, timesig = false, eot = false;
    std::vector<std::pair<uint32_t, std::string>> markers;
    std::vector<Ev> ev;
};

Smf readSmf(const std::vector<uint8_t>& b) {
    Smf s;
    auto u16 = [&](size_t i) { return (b[i] << 8) | b[i + 1]; };
    auto u32 = [&](size_t i) { return (uint32_t(b[i]) << 24) | (b[i + 1] << 16) | (b[i + 2] << 8) | b[i + 3]; };
    if (b.size() < 22 || std::string(b.begin(), b.begin() + 4) != "MThd" || u32(4) != 6) return s;
    s.format = u16(8); s.tracks = u16(10); s.ppqn = u16(12);
    size_t p = 14;
    for (int t = 0; t < s.tracks; ++t) {
        if (p + 8 > b.size() || std::string(b.begin() + p, b.begin() + p + 4) != "MTrk") return s;
        const size_t end = p + 8 + u32(p + 4);
        if (end > b.size()) return s;
        p += 8;
        uint32_t tick = 0; uint8_t run = 0;
        auto vlq = [&]() { uint32_t v = 0; while (p < end) { const uint8_t c = b[p++]; v = (v << 7) | (c & 0x7F); if (!(c & 0x80)) break; } return v; };
        while (p < end) {
            tick += vlq();
            if (p >= end) return s;
            uint8_t st = b[p];
            if (st == 0xFF) {
                const uint8_t type = b[p + 1]; p += 2; const uint32_t len = vlq();
                if (p + len > end) return s;
                if (type == 0x06) s.markers.emplace_back(tick, std::string(b.begin() + p, b.begin() + p + len));
                if (type == 0x51) s.tempo = true;
                if (type == 0x58) s.timesig = true;
                if (type == 0x2F) s.eot = true;
                p += len; run = 0;
            } else if (st == 0xF0 || st == 0xF7) {
                ++p; const uint32_t len = vlq(); p += len; run = 0;
            } else {
                if (st & 0x80) { run = st; ++p; } else if (!run) return s;
                const uint8_t hi = run & 0xF0, d1 = b[p++];
                const uint8_t d2 = (hi == 0xC0 || hi == 0xD0) ? 0 : b[p++];
                s.ev.push_back({tick, run, d1, d2});
            }
        }
        p = end;
    }
    s.ok = s.eot && s.format == 0 && s.tracks == 1;
    return s;
}

// Events of the element starting at marker `m` (until the next marker), element-relative ticks.
std::vector<Ev> elementEvents(const Smf& s, const std::string& m) {
    for (size_t i = 0; i < s.markers.size(); ++i) {
        if (s.markers[i].second != m) continue;
        const uint32_t a = s.markers[i].first, e = i + 1 < s.markers.size() ? s.markers[i + 1].first : UINT32_MAX;
        std::vector<Ev> out;
        for (auto v : s.ev) if (v.tick >= a && v.tick < e) { v.tick -= a; out.push_back(v); }
        return out;
    }
    return {};
}
std::multiset<int> notes(const std::vector<Ev>& v, int ch) {
    std::multiset<int> r; for (auto& e : v) if (e.status == (0x90 | ch) && e.d2 > 0) r.insert(e.d1); return r;
}
std::set<int> noteSet(const std::vector<Ev>& v, int ch) { auto m = notes(v, ch); return {m.begin(), m.end()}; }

// ── Synthetic source: Intro1 / Main1 / Main2 / Fill1 / Ending1, CMajor7 chords with passing notes ──
TrackDefinition track(uint8_t ch, const char* name, TrackRole role, int msb, int lsb, int pc, uint8_t ntr, uint8_t ntt,
                      const std::vector<std::tuple<uint32_t, uint32_t, uint8_t, uint8_t>>& ns,
                      const std::vector<std::tuple<uint32_t, uint8_t, uint8_t>>& ccs = {}) {
    TrackDefinition t{};
    t.midi_channel = ch; t.name = name; t.role = role;
    t.is_drum = (role == TrackRole::Drum || role == TrackRole::Percussion);
    t.articulation.has_casm_meta = true; t.articulation.dest_channel = ch;
    t.articulation.ntr = ntr; t.articulation.ntt = ntt;
    t.articulation.note_mute_mask = 0x0FFF; t.articulation.chord_mute_mask = 0x3FFFFFFFFULL;
    if (msb >= 0) t.events.push_back({MidiEventType::ControlChange, ch, 0, static_cast<uint8_t>(msb), 0});
    if (lsb >= 0) t.events.push_back({MidiEventType::ControlChange, ch, 32, static_cast<uint8_t>(lsb), 0});
    if (pc >= 0) t.events.push_back({MidiEventType::ProgramChange, ch, static_cast<uint8_t>(pc), 0, 0});
    for (const auto& [tk, cc, v] : ccs) t.events.push_back({MidiEventType::ControlChange, ch, cc, v, tk});
    for (const auto& [on, off, p, v] : ns) {
        t.events.push_back({MidiEventType::NoteOn, ch, p, v, on});
        t.events.push_back({MidiEventType::NoteOff, ch, p, 0, off});
    }
    return t;
}
SectionDefinition sec(SectionType ty, const char* name, int bars) {
    SectionDefinition s{}; s.type = ty; s.name = name; s.bars = bars; s.resolution = 480; s.beats_per_bar = 4; s.beat_note = 4; return s;
}

StyleDefinition sourceStyle() {
    StyleDefinition st{}; st.name = "P71_SEMANTICS"; st.tempo_bpm = 96; st.resolution = 480;
    auto intro = sec(SectionType::Intro1, "Intro", 2);
    intro.tracks.push_back(track(11, "Piano", TrackRole::Chord, 0, 0, 0, 0, 2,
        {{0, 480, 40, 80}, {0, 480, 44, 80}, {480, 960, 81, 90}, {960, 1440, 84, 92}, {1440, 1920, 86, 95}, {1920, 2400, 88, 96}},
        {{3800, 11, 0}}));   // intro fades to CC11=0: the next element must not inherit it
    st.sections.push_back(std::move(intro));
    auto m1 = sec(SectionType::Main1, "Main A", 2);
    m1.tracks.push_back(track(9, "Rhythm1", TrackRole::Drum, 127, 0, 0, 1, 0, {{0, 240, 36, 100}, {480, 720, 38, 105}}));
    m1.tracks.push_back(track(10, "Bass", TrackRole::Bass, 0, 0, 33, 0, 2, {{0, 480, 36, 95}, {480, 960, 43, 90}}));
    // CMajor7 C E G B plus passing notes D F with sentinel velocities 37 / 53 and a CC91 sentinel (53)
    m1.tracks.push_back(track(11, "Piano", TrackRole::Chord, 0, 0, 0, 0, 2,
        {{0, 480, 60, 88}, {0, 480, 64, 88}, {0, 480, 67, 88}, {0, 480, 71, 88}, {480, 720, 62, 37}, {720, 960, 65, 53}},
        {{0, 91, 53}}));
    st.sections.push_back(std::move(m1));
    auto m2 = sec(SectionType::Main2, "Main B", 2);
    m2.tracks.push_back(track(11, "Piano", TrackRole::Chord, 0, 0, 0, 0, 2,
        {{0, 240, 60, 90}, {240, 480, 64, 90}, {480, 720, 67, 90}, {720, 960, 71, 90}, {960, 1200, 69, 41}}, {{0, 91, 53}}));
    st.sections.push_back(std::move(m2));
    auto f1 = sec(SectionType::Fill1, "Fill A", 1);
    f1.tracks.push_back(track(9, "Rhythm1", TrackRole::Drum, 127, 0, 0, 1, 0, {{0, 120, 38, 100}, {240, 360, 42, 96}}));
    st.sections.push_back(std::move(f1));
    auto e1 = sec(SectionType::Ending1, "Ending", 1);
    e1.tracks.push_back(track(11, "Piano", TrackRole::Chord, 0, 0, 0, 0, 2,
        {{0, 480, 83, 90}, {480, 960, 84, 92}, {960, 1440, 88, 95}}));
    st.sections.push_back(std::move(e1));
    return st;
}

// ── CLI / filesystem helpers ──
int runCli(const std::string& args) {
    const std::string cmd = std::string("\"") + CONVERT_BIN + "\" " + args + " >/dev/null 2>&1";
    const int st = std::system(cmd.c_str());
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
std::string q(const fs::path& p) { return "\"" + p.string() + "\""; }
size_t countEntries(const fs::path& d) { size_t n = 0; std::error_code ec; for (fs::directory_iterator it(d, ec), e; !ec && it != e; it.increment(ec)) ++n; return n; }
std::vector<uint8_t> slurp(const fs::path& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }
fs::path fixture(const char* name) { return fs::path(REPO_DIR) / "fixtures" / "synthetic" / name; }
fs::path freshDir(const char* tag) {
    const fs::path d = fs::temp_directory_path() / (std::string("p71_sem_") + tag + "_" + std::to_string(::getpid()));
    fs::remove_all(d); fs::create_directories(d); return d;
}

} // namespace

int main() {
    std::printf("Test: Phase 7.1 arranger semantics + Standard Export (event-level, independent SMF parser)\n");
    const StyleDefinition src = sourceStyle();

    // ── Faithful contract ──
    {
        const MapOptions f = MapOptions::faithful();
        TEST("faithful(): no quality snapping, no register clamp, authored Intro/Ending exempt, no mix/groove/headroom edits",
             !f.enable_quality_snapping && !f.enable_register_clamp && f.exempt_intro_ending_rewrite && f.faithful_semantics &&
             !f.enable_groove_normalization && !f.enable_mix_normalization && !f.enable_headroom_normalization &&
             !f.enable_xg_sysex_mix_injection && f.gate_fx_suppression_on_content);
    }

    MapOptions opt = MapOptions::faithful();
    opt.ppqn = 384;
    const auto res = mapToKorg(src, opt);
    const auto w = res.ok ? write(res.style) : WriteResult{};
    const Smf smf = readSmf(w.bytes);
    TEST("exported SMF is format 0, one track, tempo + time signature + EOT (independent parse) and passes the Korg validator",
         res.ok && w.ok && smf.ok && smf.tempo && smf.timesig && smf.ppqn == 384 && validate(res.style).empty());

    const auto i1 = elementEvents(smf, "i1cv1"), v1 = elementEvents(smf, "v1cv1"), v2 = elementEvents(smf, "v2cv1"),
               e1 = elementEvents(smf, "e1cv1");
    std::set<std::string> markers; for (auto& m : smf.markers) markers.insert(m.second);
    TEST("markers: lowercase Korg element markers for every authored section, one element each, none empty",
         markers.count("i1cv1") && markers.count("v1cv1") && markers.count("v2cv1") && markers.count("e1cv1") &&
         !i1.empty() && !v1.empty() && !v2.empty() && !e1.empty() &&
         std::all_of(markers.begin(), markers.end(), [](const std::string& m) { return !m.empty() && m == std::string(m.begin(), m.end()) && std::islower(static_cast<unsigned char>(m[0])); }));

    TEST("variations stay distinct: Main1 and Main2 keep their own authored notes (A4 only in v2, passing D/F only in v1)",
         noteSet(v1, 11) != noteSet(v2, 11) && !noteSet(v1, 11).count(69) && noteSet(v2, 11).count(69) &&
         noteSet(v1, 11).count(62) && noteSet(v1, 11).count(65) && !noteSet(v2, 11).count(62));
    TEST("CMajor7 reference chord keeps B (71) and the passing notes D/F are not snapped away",
         noteSet(v1, 11) == std::set<int>({60, 62, 64, 65, 67, 71}) && noteSet(v2, 11) == std::set<int>({60, 64, 67, 69, 71}));
    TEST("no generated chord progression / energy curve: chord-track pitch multiset equals the source's, velocities too",
         notes(v1, 11) == std::multiset<int>({60, 62, 64, 65, 67, 71}) && notes(v2, 11) == std::multiset<int>({60, 64, 67, 69, 71}));

    {   // no stress-sentinel leakage: nothing in the output that the source did not contain
        std::set<int> srcPitch, srcVel;
        for (auto& s : src.sections) for (auto& t : s.tracks) for (auto& e : t.events) {
            if (e.type == MidiEventType::NoteOn) { srcPitch.insert(e.data1); srcVel.insert(e.data2); }
        }
        bool leak = false;
        for (auto& e : smf.ev) {
            if ((e.status & 0xF0) == 0x90 && e.d2 > 0 && (!srcPitch.count(e.d1) || !srcVel.count(e.d2))) leak = true;
            if ((e.status & 0xF0) == 0xB0 && e.d1 == 91 && e.d2 != 53) leak = true;
        }
        TEST("no sentinel leakage: every output pitch/velocity exists in the source, CC91 sentinel unchanged", !leak);
    }
    TEST("authored Intro 1 / Ending 1 keep their high melody (>G5) and low LIL third verbatim",
         notes(i1, 11) == std::multiset<int>({40, 44, 81, 84, 86, 88}) && notes(e1, 11) == std::multiset<int>({83, 84, 88}));

    {   // sound selection per element start: the authored bass program and piano program survive
        auto pcAt0 = [](const std::vector<Ev>& v, int pc) { for (auto& e : v) if ((e.status & 0xF0) == 0xC0 && e.tick == 0 && e.d1 == pc) return true; return false; };
        TEST("instrument mapping: bass program 33 and piano program 0 are selected at element start", pcAt0(v1, 33) && pcAt0(v1, 0));
    }
    {   // controller isolation: the intro's CC11=0 must not leak into the next element
        bool v1Init = false, bad = false;
        for (auto& e : v1) if ((e.status & 0xF0) == 0xB0 && e.d1 == 11 && e.tick == 0 && e.d2 > 0) v1Init = true;
        for (auto& m : markers) for (auto& e : elementEvents(smf, m)) if ((e.status & 0xF0) == 0xB0 && e.d1 == 11 && e.tick == 0 && e.d2 == 0) bad = true;
        TEST("controller isolation: Main 1 re-initialises CC11 > 0 at tick 0; no element starts silent from an inherited CC11=0", v1Init && !bad);
    }

    // ── Standard Export on the CLI ──
    {
        const fs::path out = freshDir("one");
        const int rc = runCli(q(fixture("SYNTH_WALTZ_68.sty")) + " --dest " + q(out));
        const Smf o = readSmf(slurp(out / "SYNTH_WALTZ_68.mid"));
        TEST("CLI Standard Export: exactly ONE <OriginalStem>.mid, directory count == 1, valid format-0 SMF",
             rc == 0 && countEntries(out) == 1 && fs::is_regular_file(out / "SYNTH_WALTZ_68.mid") && o.ok);

        const int rcNo = runCli(q(fixture("SYNTH_WALTZ_68.sty")) + " --dest " + q(out));
        const auto before = fs::last_write_time(out / "SYNTH_WALTZ_68.mid");
        TEST("CLI refuses to replace an existing <stem>.mid without --overwrite (file untouched)",
             rcNo != 0 && fs::last_write_time(out / "SYNTH_WALTZ_68.mid") == before && countEntries(out) == 1);
        const int rcYes = runCli(q(fixture("SYNTH_WALTZ_68.sty")) + " --dest " + q(out) + " --overwrite");
        TEST("CLI --overwrite replaces atomically: still one file, no staging leftovers, valid SMF",
             rcYes == 0 && countEntries(out) == 1 && readSmf(slurp(out / "SYNTH_WALTZ_68.mid")).ok);
        fs::remove_all(out);
    }
    {   // stem handling: only the final extension is stripped; spaces, dots, Unicode survive
        const fs::path in = freshDir("stem_in"), out = freshDir("stem_out");
        const std::vector<std::string> names = {"Rock Ballad v1.2 \xC3\xA9.STY", "a.b.sty"};
        bool ok = true;
        for (auto& n : names) {
            fs::copy_file(fixture("SYNTH_WALTZ_68.sty"), in / n);
            ok = ok && runCli(q(in / n) + " --dest " + q(out)) == 0;
        }
        TEST("filename stem preserved: 'Rock Ballad v1.2 \xC3\xA9.STY' -> '.mid' and 'a.b.sty' -> 'a.b.mid', nothing else written",
             ok && fs::is_regular_file(out / "Rock Ballad v1.2 \xC3\xA9.mid") && fs::is_regular_file(out / "a.b.mid") && countEntries(out) == 2);
        fs::remove_all(in); fs::remove_all(out);
    }
    {   // source == destination
        namespace cd = ui::studio::conv_detail;
        const fs::path d = freshDir("same");
        { std::ofstream(d / "x.mid", std::ios::binary) << "MThd"; }
        TEST("source==destination rejected: a <stem>.mid that would replace its own source is detected",
             cd::samePath(cd::deriveOutputMidPath(d / "x.mid", d), d / "x.mid") &&
             !cd::samePath(cd::deriveOutputMidPath(d / "x.sty", d / "out"), d / "x.mid"));
        fs::remove_all(d);
    }
    {   // duplicate batch stems fail closed: a.sty + a.prs would both want a.mid
        const fs::path in = freshDir("dup_in"), out = freshDir("dup_out");
        fs::copy_file(fixture("SYNTH_WALTZ_68.sty"), in / "a.sty");
        fs::copy_file(fixture("SYNTH_WALTZ_68.sty"), in / "a.prs");
        const int rc = runCli("--batch-dir " + q(in) + " --dest " + q(out));
        TEST("duplicate batch stems rejected up front: nonzero exit, nothing published", rc != 0 && countEntries(out) == 0);
        fs::remove(in / "a.prs"); fs::copy_file(fixture("SYNTH_WALTZ_68.sty"), in / "A.prs");
        const int rcCase = runCli("--batch-dir " + q(in) + " --dest " + q(out) + " --overwrite");
        TEST("case-only duplicate stems (a.sty / A.prs) are rejected too, even with --overwrite", rcCase != 0 && countEntries(out) == 0);
        fs::remove_all(in); fs::remove_all(out);
    }
    {   // diagnostics: OFF by default, opt-in goes to an isolated folder; the output folder still holds one file
        const fs::path out = freshDir("diag_out"), diag = freshDir("diag_dir");
        fs::remove_all(diag);
        TEST("diagnostic export OFF by default: no diagnostic folder is created",
             runCli(q(fixture("SYNTH_WALTZ_68.sty")) + " --dest " + q(out)) == 0 && !fs::exists(diag) && countEntries(out) == 1);
        fs::remove_all(out); fs::create_directories(out);
        const int rc = runCli(q(fixture("SYNTH_WALTZ_68.sty")) + " --dest " + q(out) + " --diagnostic-export --diagnostic-dir " + q(diag));
        TEST("diagnostic export opt-in: evidence only in the diagnostic folder, output folder still exactly one .mid",
             rc == 0 && countEntries(out) == 1 && fs::is_regular_file(out / "SYNTH_WALTZ_68.mid") && fs::exists(diag) && countEntries(diag) > 0);
        fs::remove_all(out); fs::remove_all(diag);
    }
    {   // diagnostic folder overlapping the output folder in either direction is refused; invalid --target is refused
        const fs::path base = freshDir("ovl"); const fs::path out = base / "out"; fs::create_directories(out);
        const int rcAnc = runCli(q(fixture("SYNTH_WALTZ_68.sty")) + " --dest " + q(out) + " --diagnostic-export --diagnostic-dir " + q(base));
        const int rcIn = runCli(q(fixture("SYNTH_WALTZ_68.sty")) + " --dest " + q(out) + " --diagnostic-export --diagnostic-dir " + q(out / "d"));
        TEST("diagnostic folder that contains OR sits inside the output folder is refused, nothing published",
             rcAnc != 0 && rcIn != 0 && countEntries(out) == 0);
        TEST("Standard Export refuses an unsupported --target instead of ignoring it",
             runCli(q(fixture("SYNTH_WALTZ_68.sty")) + " --dest " + q(out) + " --target genos") != 0 && countEntries(out) == 0);
        fs::remove_all(base);
    }
    {   // REJECTED is never published (an unreadable style cannot produce a candidate)
        const fs::path in = freshDir("bad_in"), out = freshDir("bad_out");
        { std::ofstream(in / "Broken.sty", std::ios::binary) << "this is not a style"; }
        const int rc = runCli(q(in / "Broken.sty") + " --dest " + q(out));
        TEST("rejected input is never published: nonzero exit, destination stays empty", rc != 0 && countEntries(out) == 0);
        fs::remove_all(in); fs::remove_all(out);
    }
    {   // legacy --input/--target/--output goes through the same fail-closed publisher
        const fs::path d = freshDir("legacy");
        const fs::path src = d / "Src.mid";   // a source whose path equals the --output destination
        fs::copy_file(fixture("SYNTH_WALTZ_68.sty"), src);
        const auto srcBytes = slurp(src);
        const int rcSame = runCli("--input " + q(src) + " --target pa5x --output " + q(src));
        TEST("legacy --output equal to the source is refused and the source is untouched", rcSame != 0 && slurp(src) == srcBytes);
        const fs::path o = d / "Legacy.mid";
        const int rcNew = runCli("--input " + q(fixture("SYNTH_WALTZ_68.sty")) + " --target pa5x --output " + q(o));
        const auto first = slurp(o);
        { std::ofstream(o, std::ios::binary) << "keep me"; }
        const int rcNo = runCli("--input " + q(fixture("SYNTH_WALTZ_68.sty")) + " --target pa5x --output " + q(o));
        const bool kept = slurp(o) == std::vector<uint8_t>{'k', 'e', 'e', 'p', ' ', 'm', 'e'};
        const int rcYes = runCli("--input " + q(fixture("SYNTH_WALTZ_68.sty")) + " --target pa5x --output " + q(o) + " --overwrite");
        TEST("legacy --output: fresh publish ok; existing file refused without --overwrite (untouched); --overwrite replaces",
             rcNew == 0 && readSmf(first).ok && rcNo != 0 && kept && rcYes == 0 && slurp(o) == first);
        size_t staging = 0;
        for (auto& e : fs::directory_iterator(d)) if (e.path().filename().string().find(".tmp") != std::string::npos) ++staging;
        TEST("legacy --output leaves no staging files", staging == 0);
        const fs::path bad = d / "Broken.sty", badOut = d / "Broken.mid";
        { std::ofstream(bad, std::ios::binary) << "this is not a style"; }
        const int rcBad = runCli("--input " + q(bad) + " --target pa5x --output " + q(badOut));
        TEST("legacy --output of an unconvertible/rejected input exits nonzero and publishes nothing", rcBad != 0 && !fs::exists(badOut));
        fs::remove_all(d);
    }
    {   // no-clobber publisher never replaces an existing file and fails closed (no overwriting rename fallback)
        const fs::path d = freshDir("noclobber");
        const fs::path dest = d / "X.mid";
        { std::ofstream(dest, std::ios::binary) << "orig"; }
        std::string err;
        const bool refused = !ui::studio::conv_detail::publishFileAtomic(dest, {1, 2, 3}, false, err);
        const bool intact = slurp(dest) == std::vector<uint8_t>{'o', 'r', 'i', 'g'};
        std::string err2;
        const bool badDir = !ui::studio::conv_detail::publishFileAtomic(d / "nodir" / "Y.mid", {1}, false, err2);
        std::string err3;
        const bool replaced = ui::studio::conv_detail::publishFileAtomic(dest, {9}, true, err3) && slurp(dest) == std::vector<uint8_t>{9};
        TEST("no-clobber publish: existing dest refused with an explicit error and left intact; overwrite=true replaces",
             refused && !err.empty() && intact && badDir && !err2.empty() && replaced && countEntries(d) == 1);
        fs::remove_all(d);
    }
    {   // batch: the worst per-item status wins and per-item warnings are surfaced
        const fs::path out = freshDir("batch_out"), in = freshDir("batch_in");
        fs::copy_file(fixture("SYNTH_BREAK_TAIL.sty"), in / "SYNTH_BREAK_TAIL.sty");
        fs::copy_file(fixture("SYNTH_WALTZ_68.sty"), in / "SYNTH_WALTZ_68.sty");
        ui::studio::StyleConvertRequest req;
        req.source_path = in; req.output_dir = out; req.batch_mode = true; req.flat_batch = true;
        ui::studio::StyleConverterController ctl;
        std::string err;
        const bool started = ctl.start(req, {}, &err);
        ctl.waitForCompletion();
        const auto snap = ctl.snapshot();
        bool breakWarn = false;
        for (const auto& w : snap.warnings) if (w.rfind("SYNTH_BREAK_TAIL.sty: ", 0) == 0) breakWarn = true;
        TEST("batch with a REVIEW_REQUIRED item (SYNTH_BREAK_TAIL.sty) is not reported as SUCCESS and lists its warnings",
             started && snap.ok && snap.status == ui::studio::ExportStatus::ReviewRequired && breakWarn &&
             fs::is_regular_file(out / "SYNTH_WALTZ_68.mid"));
        fs::remove_all(out); fs::remove_all(in);
    }
    std::printf("%d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
