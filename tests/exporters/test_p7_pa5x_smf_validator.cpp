// Phase 7 (P7-M8): positive + adversarial raw-MIDI tests for the standalone Pa5X SMF validator
// (KSV-001..KSV-020). 100% synthetic bytes built in-test; no files, no private data.

#include "exporters/korg/pa5x_smf_validator.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

using namespace ai_arranger::exporters::korg::validator;

namespace {
int failures = 0, passes = 0;
#define TEST(name, expr) do { \
    if (!(expr)) { std::fprintf(stderr, "  FAIL: %s (line %d)\n", name, __LINE__); ++failures; } \
    else { std::printf("  PASS: %s\n", name); ++passes; } } while (0)

using Bytes = std::vector<uint8_t>;

// Minimal raw SMF writer: events are (absolute tick, raw bytes), emitted in insertion order per tick.
struct B {
    std::vector<std::pair<uint64_t, Bytes>> ev;
    uint16_t ppqn = 384;
    uint16_t fmt = 0, ntrks = 1;
    uint64_t eot = 0;
    bool writeEot = true;
    Bytes trailing;
    Bytes extraChunk;
    void add(uint64_t t, Bytes b) { ev.push_back({t, std::move(b)}); }
    void marker(uint64_t t, const std::string& m) {
        Bytes b{0xFF, 0x06, static_cast<uint8_t>(m.size())};
        b.insert(b.end(), m.begin(), m.end());
        add(t, b);
    }
    void ts(uint64_t t, uint8_t n = 4, uint8_t dd = 2) { add(t, {0xFF, 0x58, 0x04, n, dd, 24, 8}); }
    void tempo(uint64_t t, uint32_t mpqn = 500000) {
        add(t, {0xFF, 0x51, 0x03, uint8_t(mpqn >> 16), uint8_t(mpqn >> 8), uint8_t(mpqn)});
    }
    void cc(uint64_t t, int ch, int c, int v) { add(t, {uint8_t(0xB0 | ch), uint8_t(c), uint8_t(v)}); }
    void pc(uint64_t t, int ch, int p) { add(t, {uint8_t(0xC0 | ch), uint8_t(p)}); }
    void pb(uint64_t t, int ch, int v) { add(t, {uint8_t(0xE0 | ch), uint8_t(v & 0x7F), uint8_t(v >> 7)}); }
    void on(uint64_t t, int ch, int p, int v = 100) { add(t, {uint8_t(0x90 | ch), uint8_t(p), uint8_t(v)}); }
    void off(uint64_t t, int ch, int p) { add(t, {uint8_t(0x80 | ch), uint8_t(p), 0}); }
    Bytes build() const {
        auto sorted = ev;
        std::stable_sort(sorted.begin(), sorted.end(), [](auto& a, auto& b) { return a.first < b.first; });
        Bytes t;
        uint64_t now = 0;
        auto vlq = [&](uint64_t v) {
            Bytes tmp{uint8_t(v & 0x7F)};
            while (v >>= 7) tmp.push_back(uint8_t((v & 0x7F) | 0x80));
            t.insert(t.end(), tmp.rbegin(), tmp.rend());
        };
        for (auto& [tk, b] : sorted) { vlq(tk - now); now = tk; t.insert(t.end(), b.begin(), b.end()); }
        if (writeEot) { vlq(eot > now ? eot - now : 0); t.insert(t.end(), {0xFF, 0x2F, 0x00}); }
        Bytes o{'M', 'T', 'h', 'd', 0, 0, 0, 6, uint8_t(fmt >> 8), uint8_t(fmt), uint8_t(ntrks >> 8), uint8_t(ntrks),
                uint8_t(ppqn >> 8), uint8_t(ppqn), 'M', 'T', 'r', 'k',
                uint8_t(t.size() >> 24), uint8_t(t.size() >> 16), uint8_t(t.size() >> 8), uint8_t(t.size())};
        o.insert(o.end(), t.begin(), t.end());
        o.insert(o.end(), extraChunk.begin(), extraChunk.end());
        o.insert(o.end(), trailing.begin(), trailing.end());
        return o;
    }
};

struct Cfg {
    uint16_t ppqn = 384;
    std::vector<std::string> markers{"v1cv1", "e1cv1"};
    uint32_t bars = 1;
    bool tick0Cc = true;      // explicit CC7/CC10/CC11 at each element start
    bool tempo = true;
};

// A clean two-element style (Bass ch8 + Drum ch9 with full tick-0 init).
B good(const Cfg& c = {}) {
    B b;
    b.ppqn = c.ppqn;
    const uint64_t len = uint64_t(c.ppqn) * 4 * c.bars;
    if (c.tempo) b.tempo(0);
    uint64_t s = 0;
    for (const auto& m : c.markers) {
        b.marker(s, m);
        b.ts(s);
        for (int ch : {8, 9}) {
            b.cc(s, ch, 0, 0); b.cc(s, ch, 32, 0); b.pc(s, ch, 33 + ch);
            if (c.tick0Cc) { b.cc(s, ch, 7, 100); b.cc(s, ch, 10, 64); b.cc(s, ch, 11, 127); }
        }
        b.on(s, 8, 40); b.off(s + 100, 8, 40);
        b.on(s, 9, 36); b.off(s + 50, 9, 36);
        s += len;
    }
    b.eot = s;
    return b;
}

Result run(const B& b, const Options& o = {}) { return validateBytes(b.build(), o); }
std::string st(const Result& r, const char* id) { const auto* c = r.find(id); return c ? c->status : "MISSING"; }
}  // namespace

int main() {
    std::printf("P7-M8 Pa5X SMF validator tests\n");

    // ---- baseline & report shape ---------------------------------------------------------------
    {
        const Result r = run(good());
        TEST("good file has all 20 checks", r.checks.size() == 20);
        bool allPass = true;
        for (const auto& c : r.checks) allPass = allPass && c.status == "PASS";
        TEST("good file passes every KSV", allPass && r.verdict == "PASS");
        TEST("KSV-020 reported not-applicable without bundle", !r.find("KSV-020")->applicable);
        const std::string j = toJson(r, "converted.mid", "00", 1);
        TEST("json stamps hardwareVerified=false / l3 NOT_TESTED",
             j.find("\"hardwareVerified\": false") != std::string::npos &&
             j.find("\"l3Status\": \"NOT_TESTED\"") != std::string::npos &&
             j.find("OFFLINE_SMF0_PA5X_SPEC_COMPLIANCE") != std::string::npos);
        TEST("json deterministic", j == toJson(run(good()), "converted.mid", "00", 1));
    }

    // ---- KSV-001 / 002: header, purity, untrusted input ----------------------------------------
    {
        B b = good(); b.fmt = 1;
        TEST("KSV-001 format 1 fails", st(run(b), "KSV-001") == "FAIL");
        b = good(); b.ntrks = 2;
        TEST("KSV-001 ntrks 2 fails", st(run(b), "KSV-001") == "FAIL");
        b = good(); b.ppqn = 0x8000 | 120;
        TEST("KSV-001 SMPTE division fails", st(run(b), "KSV-001") == "FAIL");
        b = good(); b.trailing = {1, 2, 3};
        TEST("KSV-001 trailing bytes fail", st(run(b), "KSV-001") == "FAIL");
        Bytes cut = good().build(); cut.resize(cut.size() - 5);
        TEST("KSV-001 truncated file fails (no crash)", validateBytes(cut).verdict == "FAIL");
        TEST("empty input fails", validateBytes(Bytes{}).verdict == "FAIL");
        TEST("garbage input fails", validateBytes(Bytes(64, 0xAB)).verdict == "FAIL");
        b = good(); b.add(10, {0xF0, 0x03, 0x42, 0x10, 0xF7});
        TEST("KSV-002 SysEx fails", st(run(b), "KSV-002") == "FAIL");
        b = good(); b.add(10, {0xF8});
        TEST("KSV-002 system realtime byte fails", st(run(b), "KSV-002") == "FAIL");
        b = good(); b.writeEot = false;
        TEST("KSV-002 missing EOT fails", st(run(b), "KSV-002") == "FAIL");
        b = good(); b.extraChunk = {'X', 'y', 'Z', 'w', 0, 0, 0, 1, 7};
        TEST("KSV-002 unknown chunk fails", st(run(b), "KSV-002") == "FAIL");
        b = good(); b.add(5, {0xFF, 0x01, 0x80, 0x80, 0x80, 0x80, 0x01});   // 5-byte VLQ length
        TEST("KSV-002/001 over-long VLQ rejected", run(b).verdict == "FAIL");
        // running status is legal and must not produce false failures
        b = good();
        b.ev.erase(std::remove_if(b.ev.begin(), b.ev.end(), [](auto& e) { return e.second[0] == 0x80 + 8 || e.second[0] == 0x90 + 8; }), b.ev.end());
        b.add(0, {0x98, 40, 100}); b.add(0, {41, 100}); b.add(100, {0x88, 40, 0}); b.add(100, {41, 0});
        // second element start must not receive them; keep only first element notes -> second element has none
        TEST("running status parses (2 notes, no crash)", run(b).summary.total_note_on >= 2);
    }

    // ---- KSV-003 / 004 / 005 / 006 / 007 -------------------------------------------------------
    {
        Cfg c; c.ppqn = 1920;
        const Result r = run(good(c));
        TEST("KSV-003 PPQN 1920 warns", st(r, "KSV-003") == "WARN" && r.verdict == "WARN" && r.summary.fail_count == 0);
        Cfg u; u.markers = {"V1CV1", "e1cv1"};
        TEST("KSV-004 uppercase marker fails", st(run(good(u)), "KSV-004") == "FAIL");
        u.markers = {"v1cv1 chorus", "e1cv1"};
        TEST("KSV-004 trailing text fails", st(run(good(u)), "KSV-004") == "FAIL");
        u.markers = {"v5cv1", "e1cv1"};
        TEST("KSV-004 out-of-range variation fails", st(run(good(u)), "KSV-004") == "FAIL");
        u.markers = {"br", "e1cv1"};
        TEST("KSV-004 br accepted", st(run(good(u)), "KSV-004") == "PASS");
        u.markers = {"v1cv1", "v1cv1"};
        TEST("KSV-005 duplicate marker fails", st(run(good(u)), "KSV-005") == "FAIL");
        B b = good(); b.add(5, {0x98, 50, 90});   // channel event before nothing? keep inside; instead put stray before marker 0
        B s; s.tempo(0); s.on(0, 8, 40); s.off(10, 8, 40); s.marker(5, "v1cv1"); s.ts(5); s.eot = 5 + 1536;
        TEST("KSV-005 channel event before first marker fails", st(run(s), "KSV-005") == "FAIL");
        b = good(); b.ev.erase(std::remove_if(b.ev.begin(), b.ev.end(), [](auto& e) { return e.second.size() > 1 && e.second[1] == 0x58; }), b.ev.end());
        TEST("KSV-006 missing time signature fails", st(run(b), "KSV-006") == "FAIL");
        b = good(); b.eot += 7;
        TEST("KSV-007 non-whole-bar length fails", st(run(b), "KSV-007") == "FAIL");
        u = {}; u.markers = {"br"}; u.bars = 2;
        TEST("KSV-007 br longer than 1 bar fails", st(run(good(u)), "KSV-007") == "FAIL");
        u = {}; u.markers = {"v1cv1"}; u.bars = 33;
        TEST("KSV-007 33 bars warns only", st(run(good(u)), "KSV-007") == "WARN");
    }

    // ---- KSV-008 / 009 / 010 -------------------------------------------------------------------
    {
        B b = good(); b.cc(0, 3, 7, 100);
        TEST("KSV-008 channel 4 event fails", st(run(b), "KSV-008") == "FAIL");
        b = good(); b.on(10, 8, 5); b.off(20, 8, 5);
        TEST("KSV-009 chord-range note on bass fails", st(run(b), "KSV-009") == "FAIL");
        b = good(); b.on(10, 9, 5); b.off(20, 9, 5);
        TEST("KSV-009 drum low pitch allowed", st(run(b), "KSV-009") == "PASS");
        b = good(); b.on(200, 8, 50);
        Result r = run(b);
        TEST("KSV-010 hanging note fails", st(r, "KSV-010") == "FAIL" && r.summary.hanging_note_count >= 1);
        b = good(); b.on(1535, 9, 38); b.off(1535, 9, 38);
        TEST("KSV-010 NoteOn on last tick fails", st(run(b), "KSV-010") == "FAIL");
        b = good(); b.off(300, 8, 77);
        TEST("KSV-010 orphan NoteOff fails", st(run(b), "KSV-010") == "FAIL");
        b = good(); b.on(300, 8, 52); b.off(300, 8, 52);
        TEST("KSV-010 zero-length note fails", st(run(b), "KSV-010") == "FAIL");
        b = good(); b.on(300, 8, 52); b.on(310, 8, 52); b.off(320, 8, 52); b.off(330, 8, 52);
        TEST("KSV-010 overlapping same pitch fails", st(run(b), "KSV-010") == "FAIL");
    }

    // ---- KSV-011 sustain / pitch bend ----------------------------------------------------------
    {
        B b = good(); b.cc(1000, 8, 64, 127);
        Result r = run(b);
        TEST("KSV-011 unclosed sustain fails", st(r, "KSV-011") == "FAIL" && r.summary.unclosed_sustain_channels >= 1);
        b = good(); b.cc(1000, 8, 64, 127); b.cc(1500, 8, 64, 0);
        TEST("KSV-011 sustain closed passes", st(run(b), "KSV-011") == "PASS");
        b = good(); b.pb(1000, 8, 9000);
        TEST("KSV-011 bend left open in looping element fails", st(run(b), "KSV-011") == "FAIL");
        b = good(); b.pb(1536 + 1000, 8, 9000);
        TEST("KSV-011 bend left open in ending only warns", st(run(b), "KSV-011") == "WARN");
        b = good(); b.cc(1000, 8, 64, 127);   // sustain leaks from v1 into e1 (never released)
        TEST("KSV-011 sustain leaking across sections is caught", run(b).summary.unclosed_sustain_channels >= 2);
    }

    // ---- KSV-012 / 013 / 014 -------------------------------------------------------------------
    {
        B b = good(); b.cc(50, 8, 0, 3);
        TEST("KSV-012 CC0 after tick 0 fails", st(run(b), "KSV-012") == "FAIL");
        b = good(); b.pc(0, 8, 5);
        TEST("KSV-012 duplicate PC fails", st(run(b), "KSV-012") == "FAIL");
        B o; o.tempo(0); o.marker(0, "v1cv1"); o.ts(0);
        o.pc(0, 8, 33); o.cc(0, 8, 0, 0); o.cc(0, 8, 32, 0); o.cc(0, 8, 7, 100); o.cc(0, 8, 11, 127);
        o.on(0, 8, 40); o.off(100, 8, 40); o.eot = 1536;
        TEST("KSV-012 PC before CC0/CC32 fails", st(run(o), "KSV-012") == "FAIL");
        B n; n.tempo(0); n.marker(0, "v1cv1"); n.ts(0); n.pc(0, 8, 33); n.on(0, 8, 40); n.off(100, 8, 40); n.eot = 1536;
        TEST("KSV-012 PC without CC0/CC32 fails", st(run(n), "KSV-012") == "FAIL");
        b = good(); b.cc(0, 8, 7, 90);
        Result r = run(b);
        TEST("KSV-013 same-tick differing CC7 fails", st(r, "KSV-013") == "FAIL" && r.summary.same_tick_cc_conflict_groups >= 1);
        b = good(); b.cc(0, 8, 11, 100);
        TEST("KSV-013 same-tick differing CC11 fails", st(run(b), "KSV-013") == "FAIL");
        b = good(); b.cc(0, 8, 7, 100);   // identical duplicate is not a conflict
        TEST("KSV-013 identical duplicate allowed", st(run(b), "KSV-013") == "PASS");
        b = good(); b.cc(10, 8, 101, 0); b.cc(10, 8, 100, 0); b.cc(10, 8, 101, 1);
        TEST("KSV-013 RPN select sequences exempt", st(run(b), "KSV-013") == "PASS");
        b = good(); b.on(200, 8, 50); b.cc(200, 8, 11, 90); b.off(300, 8, 50);
        r = run(b);
        TEST("KSV-014 CC after NoteOn at same tick fails", st(r, "KSV-014") == "FAIL" && r.summary.cc_after_note_on_count >= 1);
    }

    // ---- KSV-015 controller leakage ------------------------------------------------------------
    {
        // Ending-style fade to 0 in v1 that is never re-initialised leaks into e1 (also a non-ending checked below).
        Cfg c; c.tick0Cc = false;
        B b = good(c); b.cc(0, 8, 11, 127); b.cc(0, 8, 7, 100);
        b.cc(1400, 8, 11, 0);   // v1 ends muted on bass; e1 has no tick-0 CC11 and plays a note
        Result r = run(b);
        TEST("KSV-015 CC11=0 carry-over into next element fails", st(r, "KSV-015") == "FAIL" && r.summary.silent_cc11_carry_over_notes >= 1);
        // low (not zero) expression leaking into a non-ending element
        Cfg d; d.markers = {"v1cv1", "v2cv1"}; d.tick0Cc = false;
        b = good(d); b.cc(0, 8, 11, 127); b.cc(0, 8, 7, 100); b.cc(1400, 8, 11, 40);
        TEST("KSV-015 low CC11 leaking into non-ending fails", st(run(b), "KSV-015") == "FAIL");
        // intentional in-section Ending fade is NOT a failure
        Cfg e; e.markers = {"e1cv1"};
        b = good(e); b.cc(200, 8, 11, 0); b.on(250, 8, 45); b.off(280, 8, 45);
        r = run(b);
        TEST("KSV-015 intentional in-section fade is allowed and counted separately",
             st(r, "KSV-015") != "FAIL" && r.summary.silent_cc11_carry_over_notes == 0 && r.summary.in_section_fade_zero_notes >= 1);
        // tick-0 silent init is not a fade
        b = good(); b.cc(1536, 8, 11, 0); b.on(1546, 8, 50); b.off(1560, 8, 50);   // also a KSV-013 conflict
        TEST("KSV-015 tick-0 CC11=0 under a note fails", st(run(b), "KSV-015") == "FAIL");
        // explicit tick-0 init missing is advisory only
        Cfg f; f.tick0Cc = false;
        r = run(good(f));
        TEST("KSV-015 missing tick-0 init warns, never fails", st(r, "KSV-015") == "WARN");
        // near-silent heuristic
        b = good(); b.ev.erase(std::remove_if(b.ev.begin(), b.ev.end(), [](auto& e) { return e.second[0] == 0xB8 && e.second[1] == 7; }), b.ev.end());
        b.cc(0, 8, 7, 2);
        TEST("KSV-015 near-silent heuristic warns", st(run(b), "KSV-015") == "WARN");
    }

    // ---- KSV-016 / 017 / 018 / 019 / 020 -------------------------------------------------------
    {
        B b = good(); b.cc(10, 8, 99, 1); b.cc(11, 8, 98, 2);
        TEST("KSV-016 NRPN warns", st(run(b), "KSV-016") == "WARN");
        Options strict; strict.strict = true;
        TEST("KSV-016 NRPN fails in strict mode", st(run(b, strict), "KSV-016") == "FAIL");
        b = good(); b.cc(10, 8, 94, 20);
        TEST("KSV-016 CC94 warns", st(run(b), "KSV-016") == "WARN");
        Cfg c; c.tempo = false;
        TEST("KSV-017 missing tempo warns", st(run(good(c)), "KSV-017") == "WARN");
        b = good(); b.tempo(700, 400000);
        TEST("KSV-017 mid-file tempo warns", st(run(b), "KSV-017") == "WARN");
        b = good(); b.ev.erase(b.ev.begin()); b.tempo(0, 50000000);
        TEST("KSV-017 out-of-range BPM warns", st(run(b), "KSV-017") == "WARN");
        b = good();
        for (int i = 0; i < 17; ++i) { b.on(200, 11, 50 + i); b.off(300, 11, 50 + i); }
        TEST("KSV-018 17-voice melodic track warns", st(run(b), "KSV-018") == "WARN");
        b = good();
        for (int ch : {8, 9, 10, 11, 12, 13, 14, 15}) for (int i = 0; i < 17; ++i) { b.on(400, ch, 60 + i); b.off(500, ch, 60 + i); }
        Result r = run(b);
        TEST("KSV-018 >128 simultaneous notes fails", st(r, "KSV-018") == "FAIL" && r.summary.max_simultaneous_polyphony > 128);
        Cfg u; u.markers = {"br", "i3cv1"};
        r = run(good(u));
        TEST("KSV-019 br and i3 advisories warn", st(r, "KSV-019") == "WARN");
        TEST("KSV-019 present/missing element lists", !r.present_elements.empty() && !r.missing_elements.empty());
        b = good(); b.ev.erase(std::remove_if(b.ev.begin(), b.ev.end(), [](auto& e) { return e.second[0] == 0xC8; }), b.ev.end());
        TEST("KSV-019 note-bearing track lacking Bank/PC warns", st(run(b), "KSV-019") == "WARN");
        auto sheet = [](std::initializer_list<const char*> ms) {
            std::string t = "# x\n## 4. Accepted-Style Element Inventory (describes the exact `converted.mid`)\n\n| Marker | Bars |\n|---|---|\n";
            for (auto m : ms) t += std::string("| `") + m + "` | 4 |\n";
            return t + "\n## 5. Checklist\n";
        };
        auto man = [](int n, const char* list, const char* notes = "") {
            return std::string("{\"qualitySummary\": {\"elementsExported\": ") + std::to_string(n) + ", \"markerList\": " + list +
                   "}, \"notes\": \"" + notes + "\"}";
        };
        Options bo; bo.have_bundle = true; bo.style_edit_sheet_text = sheet({"v1cv1", "e1cv1"}); bo.manifest_text = man(2, "[\"v1cv1\", \"e1cv1\"]");
        TEST("KSV-020 matching bundle passes", st(run(good(), bo), "KSV-020") == "PASS" && run(good(), bo).find("KSV-020")->applicable);
        bo.manifest_text = man(1, "[\"v1cv1\"]");
        TEST("KSV-020 marker missing from manifest fails", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"elementsExported\": 0, \"markerList\": [], \"notes\": \"v1cv1 e1cv1\"}";
        TEST("KSV-020 empty markerList with marker names in notes fails", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = man(2, "[\"v1cv1\", \"e1cv1\"]");
        bo.style_edit_sheet_text = "v1cv1 e1cv1 only in prose";
        TEST("KSV-020 sheet without inventory rows fails", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.style_edit_sheet_text = sheet({"v1cv1", "e1cv1"});
        bo.manifest_text = man(3, "[\"v1cv1\", \"e1cv1\"]");
        TEST("KSV-020 elementsExported mismatch fails", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"markerList\": [\"v1cv1\", \"e1cv1\"";
        TEST("KSV-020 malformed manifest fails", st(run(good(), bo), "KSV-020") == "FAIL");
        // Strict JSON: only top-level qualitySummary.{markerList,elementsExported} count.
        const std::string okq = "{\"qualitySummary\": {\"elementsExported\": 2, \"markerList\": [\"v1cv1\", \"e1cv1\"]}}";
        bo.manifest_text = okq;
        TEST("KSV-020 valid qualitySummary passes", st(run(good(), bo), "KSV-020") == "PASS");
        bo.manifest_text = okq + " junk";
        TEST("KSV-020 trailing garbage fails", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"qualitySummary\": {\"elementsExported\": 2, \"markerList\": [\"v1cv1\", \"e1cv1\",]}}";
        TEST("KSV-020 trailing comma fails", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"qualitySummary\": {\"elementsExported\": 02, \"markerList\": [\"v1cv1\", \"e1cv1\"]}}";
        TEST("KSV-020 leading-zero number fails", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"qualitySummary\": {\"elementsExported\": -2, \"markerList\": [\"v1cv1\", \"e1cv1\"]}}";
        TEST("KSV-020 negative elementsExported fails", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"qualitySummary\": {\"elementsExported\": 2.0, \"markerList\": [\"v1cv1\", \"e1cv1\"]}}";
        TEST("KSV-020 non-integer elementsExported fails", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"qualitySummary\": {\"elementsExported\": \"2\", \"markerList\": [\"v1cv1\", \"e1cv1\"]}}";
        TEST("KSV-020 string elementsExported fails", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"qualitySummary\": {\"elementsExported\": 2, \"markerList\": [\"v1cv1\", 7]}}";
        TEST("KSV-020 non-string markerList entry fails", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"markerList\": [\"v1cv1\", \"e1cv1\"], \"elementsExported\": 2}";
        TEST("KSV-020 top-level (unscoped) fields are ignored", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"other\": {\"qualitySummary\": {\"elementsExported\": 2, \"markerList\": [\"v1cv1\", \"e1cv1\"]}}}";
        TEST("KSV-020 qualitySummary nested under a sibling is ignored", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"decoy\": {\"markerList\": [\"v1cv1\", \"e1cv1\"], \"elementsExported\": 2}, \"qualitySummary\": {\"elementsExported\": 0, \"markerList\": []}}";
        TEST("KSV-020 sibling decoy does not satisfy qualitySummary", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"qualitySummary\": {\"detail\": {\"markerList\": [\"v1cv1\", \"e1cv1\"], \"elementsExported\": 2}}}";
        TEST("KSV-020 deeper nested fields inside qualitySummary are ignored", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"qualitySummary\": {\"elementsExported\": 2, \"markerList\": [\"v1cv1\", \"e1cv1\"], \"x\": {\"markerList\": [], \"elementsExported\": 9}}}";
        TEST("KSV-020 nested decoy inside qualitySummary does not override", st(run(good(), bo), "KSV-020") == "PASS");
        bo.manifest_text = "{\"qualitySummary\": {\"elementsExported\": 2, \"elementsExported\": 2, \"markerList\": [\"v1cv1\", \"e1cv1\"]}}";
        TEST("KSV-020 duplicate harvested key fails", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"qualitySummary\": {\"elementsExported\": 2, \"markerList\": [\"v1cv1\", \"e1cv1\"]}, \"qualitySummary\": {\"elementsExported\": 2, \"markerList\": [\"v1cv1\", \"e1cv1\"]}}";
        TEST("KSV-020 duplicate qualitySummary fails", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"qualitySummary\": {\"markerList\": 7, \"markerList\": [\"v1cv1\", \"e1cv1\"], \"elementsExported\": 2}}";
        TEST("KSV-020 duplicate markerList (invalid first) fails", st(run(good(), bo), "KSV-020") == "FAIL");
        bo.manifest_text = "{\"qualitySummary\": {\"elementsExported\": \"x\", \"elementsExported\": 2, \"markerList\": [\"v1cv1\", \"e1cv1\"]}}";
        TEST("KSV-020 duplicate elementsExported (invalid first) fails", st(run(good(), bo), "KSV-020") == "FAIL");
        for (const char* bad : {"\xC3", "\xC3\x28", "\xC0\x80", "\xE0\x80\x80", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\x80", "\xF5\x80\x80\x80"}) {
            bo.manifest_text = std::string("{\"x\": \"") + bad + "\", \"qualitySummary\": {\"elementsExported\": 2, \"markerList\": [\"v1cv1\", \"e1cv1\"]}}";
            TEST("KSV-020 invalid UTF-8 in JSON string fails", st(run(good(), bo), "KSV-020") == "FAIL");
        }
        bo.manifest_text = "{\"x\": \"\xC3\xA9\xE2\x82\xAC\xF0\x9F\x8E\xB5\", \"qualitySummary\": {\"elementsExported\": 2, \"markerList\": [\"v1cv1\", \"e1cv1\"]}}";
        TEST("KSV-020 valid multibyte UTF-8 passes", st(run(good(), bo), "KSV-020") == "PASS");
        bo.manifest_text = "[]";
        TEST("KSV-020 non-object document fails", st(run(good(), bo), "KSV-020") == "FAIL");
    }

    std::printf("\n%d passed, %d failed\n", passes, failures);
    return failures == 0 ? 0 : 1;
}
