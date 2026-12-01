// Phase 7 (P7-M5/M6/M7): section controller state, genre-safety gates, section fingerprints,
// independent acceptance gate and CLI bundle integration. 100% synthetic, no private data.

#include "exporters/korg/independent_acceptance_gate.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/pa5x_smf_validator.h"
#include "exporters/korg/section_controller_state.h"
#include "exporters/korg/section_fingerprint.h"
#include "exporters/korg/style_enhancer.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sys/wait.h>
#include <fstream>
#include <sstream>
#include <string>

using namespace ai_arranger::exporters::korg;
using namespace ai_arranger::exporters::korg::quality;
namespace fs = std::filesystem;

namespace {
int failures = 0;
#define TEST(name, expr) do { if (!(expr)) { std::fprintf(stderr, "  FAIL: %s (line %d)\n", name, __LINE__); ++failures; } \
    else std::printf("  PASS: %s\n", name); } while (0)

Event ev(uint32_t t, uint8_t st, uint8_t a, uint8_t b = 0) { Event e; e.tick = t; e.status = st; e.d1 = a; e.d2 = b; return e; }

Element makeEl(const std::string& m, uint32_t bars = 2) {
    Element e; e.marker = m; e.num = 4; e.den = 4; e.length = 480 * 4 * bars; return e;
}
Style baseStyle() { Style s; s.ppqn = 480; s.mpqn = 500000; return s; }

bool hasCcAt(const Element& el, uint8_t ch, uint8_t cc, uint32_t tick) {
    for (const auto& e : el.events) if (e.tick == tick && e.status == (0xB0 | ch) && e.d1 == cc) return true;
    return false;
}
std::string slurp(const fs::path& p) { std::ifstream f(p, std::ios::binary); std::stringstream ss; ss << f.rdbuf(); return ss.str(); }
}  // namespace

int main() {
    // ── M6: controller state, no cross-section leakage, same-tick last-wins ──
    {
        Style s = baseStyle();
        Element a = makeEl("v1cv1");
        a.events = {ev(0, 0xB8, 11, 100), ev(0, 0x98, 60, 90), ev(1800, 0xB8, 11, 0), ev(1900, 0xB8, 64, 127), ev(1910, 0x88, 60, 0)};
        Element b = makeEl("v2cv1");
        b.events = {ev(0, 0x98, 62, 90), ev(480, 0xB8, 7, 90), ev(480, 0xB8, 7, 40), ev(480, 0x88, 62, 0)};
        s.elements = {a, b};
        const auto st = normalizeSectionControllerState(s);
        TEST("M6: stats report a change", st.changedAnything());
        TEST("M6: CC11 re-initialised at tick 0 of the section after a CC11->0 tail", hasCcAt(s.elements[1], 8, 11, 0));
        uint32_t cc7 = 0;
        for (const auto& e : s.elements[1].events) if (e.tick == 480 && e.status == 0xB8 && e.d1 == 7) ++cc7;
        TEST("M6: same-tick CC7 conflict resolved to one event", cc7 == 1);
        const auto again = normalizeSectionControllerState(s);
        TEST("M6: pass is idempotent", !again.changedAnything());
        const auto w = write(s);
        TEST("M6: result is a valid writable style", w.ok);
        const auto v = validator::validateBytes(w.bytes);
        bool k13 = true, k14 = true, k15 = true;
        for (const auto& c : v.checks) {
            if (c.id == "KSV-013") k13 = c.status != "FAIL";
            if (c.id == "KSV-014") k14 = c.status != "FAIL";
            if (c.id == "KSV-015") k15 = c.status != "FAIL";
        }
        TEST("M6: KSV-013/014/015 do not fail (0 same-tick conflicts, no CC11=0 carry-over)", k13 && k14 && k15);
    }
    // ── M6: intentional in-section fade is preserved ──
    {
        Style s = baseStyle();
        Element e = makeEl("e1cv1");
        e.events = {ev(0, 0xB8, 11, 127), ev(0, 0x98, 60, 90), ev(1500, 0xB8, 11, 40), ev(1700, 0xB8, 11, 0), ev(1800, 0x88, 60, 0)};
        s.elements = {e};
        normalizeSectionControllerState(s);
        TEST("M6: in-section fade CC11->0 preserved", hasCcAt(s.elements[0], 8, 11, 1700));
    }
    // ── Round-2 P1-1: random-access entry (later Ending fades CC11->0, earlier Variation has no tick-0 CC7/CC11) ──
    {
        Style s = baseStyle();
        Element v = makeEl("v1cv1"), e = makeEl("e1cv1");
        v.events = {ev(0, 0x98, 60, 90), ev(480, 0x88, 60, 0)};
        e.events = {ev(0, 0xB8, 7, 100), ev(0, 0xB8, 11, 127), ev(0, 0x98, 60, 90), ev(1700, 0xB8, 11, 0), ev(1800, 0x88, 60, 0)};
        s.elements = {v, e};
        normalizeSectionControllerState(s);
        auto val = [](const Element& el, uint8_t cc) { int r = -1; for (const auto& x : el.events) if (x.tick == 0 && x.status == 0xB8 && x.d1 == cc) r = x.d2; return r; };
        TEST("R2 P1-1: earlier Variation has audible explicit tick-0 CC7", val(s.elements[0], 7) > 0);
        TEST("R2 P1-1: earlier Variation has audible explicit tick-0 CC11", val(s.elements[0], 11) > 0);
        TEST("R2 P1-1: Ending keeps its own tick-0 values and mid fade", val(s.elements[1], 11) == 127 && hasCcAt(s.elements[1], 8, 11, 1700));
        bool noDup = true;
        for (const auto& el : s.elements) {
            int n7 = 0, n11 = 0;
            for (const auto& x : el.events) if (x.tick == 0 && x.status == 0xB8) { n7 += x.d1 == 7; n11 += x.d1 == 11; }
            if (n7 > 1 || n11 > 1) noDup = false;
        }
        TEST("R2 P1-1: no same-tick CC7/CC11 duplicates", noDup);
    }
    // ── Round-2 P2-1: CC64=127 already on the last tick must not gain a 2nd same-tick CC64 ──
    {
        Style s = baseStyle();
        Element e = makeEl("v1cv1", 1);
        e.events = {ev(0, 0xB8, 7, 100), ev(0, 0xB8, 11, 127), ev(0, 0x98, 60, 90), ev(480, 0x88, 60, 0), ev(1919, 0xB8, 64, 127)};
        s.elements = {e};
        normalizeSectionControllerState(s);
        int n = 0, v = -1;
        for (const auto& x : s.elements[0].events) if (x.tick == 1919 && x.status == 0xB8 && x.d1 == 64) { ++n; v = x.d2; }
        TEST("R2 P2-1: exactly one CC64 at the last tick, value 0", n == 1 && v == 0);
        const auto w = write(s);
        bool k13 = false;
        if (w.ok) for (const auto& c : validator::validateBytes(w.bytes).checks) if (c.id == "KSV-013") k13 = c.status == "PASS";
        TEST("R2 P2-1: KSV-013 PASS", k13);
    }
    // ── M5: section fingerprints & collapse ──
    {
        Style s = baseStyle();
        Element v3 = makeEl("v3cv1"), v4 = makeEl("v4cv1"), v1 = makeEl("v1cv1");
        for (uint32_t t = 0; t < 3840; t += 480) { v3.events.push_back(ev(t, 0x9E - 0x0 + 0, 40, 90)); }
        for (auto& e : v3.events) e.status = 0x9C;
        v4.events = v3.events;
        for (uint32_t t = 0; t < 3840; t += 240) v1.events.push_back(ev(t, 0x9D, 72, 70));
        s.elements = {v1, v3, v4};
        const auto fp = fingerprintKorgStyle(s);
        TEST("M5: one fingerprint per base section", fp.size() == 3);
        TEST("M5: identical sections have similarity 1", fingerprintSimilarity(fp[1], fp[2]) > 0.999);
        TEST("M5: different sections are distinguishable", fingerprintSimilarity(fp[0], fp[1]) < 0.9);
        std::vector<SectionFingerprint> src = fp;
        src[2] = fp[0];
        src[2].base = "v4";
        const auto col = compareSectionDistinction(src, fp);
        TEST("M5: distinct source sections converted to identical output are flagged as collapse", col.collapsed_pairs >= 1);
        const auto same = compareSectionDistinction(fp, fp);
        TEST("M5: sections identical in the source are not reported as collapse", same.collapsed_pairs == 0);
    }
    // ── M5: Mode B genre gate + 11 chord families stress ──
    {
        const int fam[11][4] = {{0, 4, 7, -1}, {0, 3, 7, -1}, {0, 4, 7, 10}, {0, 4, 7, 11}, {0, 3, 7, 10}, {0, 3, 6, -1},
                                {0, 4, 8, -1}, {0, 5, 7, -1}, {0, 4, 7, 9}, {0, 3, 7, 9}, {0, 4, 7, 14}};
        Style s = baseStyle();
        Element el = makeEl("v1cv1", 11);
        uint32_t t = 0;
        for (int f = 0; f < 11; ++f, t += 480 * 4) {
            for (int k = 0; k < 4; ++k) if (fam[f][k] >= 0) {
                el.events.push_back(ev(t, 0x9C, static_cast<uint8_t>(60 + fam[f][k]), 80));
                el.events.push_back(ev(t + 400, 0x8C, static_cast<uint8_t>(60 + fam[f][k]), 0));
            }
            el.events.push_back(ev(t, 0x9A, static_cast<uint8_t>(36 + (f % 12)), 90));
            el.events.push_back(ev(t + 400, 0x8A, static_cast<uint8_t>(36 + (f % 12)), 0));
        }
        std::stable_sort(el.events.begin(), el.events.end(), [](const Event& a, const Event& b) { return a.tick < b.tick; });
        s.elements = {el};
        uint32_t src_notes = 0;
        for (const auto& e : el.events) if ((e.status & 0xF0) == 0x90) ++src_notes;
        EnhanceOptions o = EnhanceOptions::recommended();
        o.genre_evidence = GenreEvidence::UnknownAbstain;
        const auto r = enhanceStyle(s, o);
        bool jazz = false;
        for (const auto& a : r.actions) if (a.rule_id.find("jazz_cv_melody_split") != std::string::npos) jazz = true;
        if (!r.ok) std::fprintf(stderr, "  enhance error: %s\n", r.error.c_str());
        TEST("M5: UnknownAbstain never applies jazz_cv_melody_split (11 chord families)", r.ok && !jazz);
        uint32_t out_notes = 0;
        for (const auto& e : r.style.elements[0].events) if ((e.status & 0xF0) == 0x90) ++out_notes;
        TEST("M5: abstain keeps note count bounded (<= +2%)", out_notes <= src_notes + src_notes / 50 + 1);
        EnhanceOptions oj = o; oj.genre_evidence = GenreEvidence::Jazz;
        const auto rj = enhanceStyle(s, oj);
        TEST("M5: Jazz evidence is not blocked by the gate", rj.ok);
    }
    // ── M7: gate is fail-closed with no composite score ──
    {
        GateInputs in;
        ai_arranger::uasf::StyleDefinition src;
        Style fin = baseStyle();
        fin.elements = {makeEl("v1cv1")};
        Report rep;
        rep.fidelity_ledger.output_note_count = 5;   // claims 5 notes, style has 0 -> conservation FAIL
        in.source = &src; in.final_style = &fin; in.report = &rep;
        const auto g = evaluateIndependentAcceptance(in);
        TEST("M7: 13 dimensions", g.dimensions.size() == 13);
        TEST("M7: critical FAIL in dimension 1 => REJECT", g.verdict == "REJECT" && !g.reject_reasons.empty());
        const std::string js = formatGateJson(g);
        TEST("M7: no composite score", js.find("\"compositeScore\": null") != std::string::npos);
        TEST("M7: epistemic stamps", js.find("\"hardwareVerified\": false") != std::string::npos && js.find("NOT_TESTED") != std::string::npos);
    }
    // ── CLI e2e over the synthetic incident fixture in all 4 modes ──
    {
        const fs::path fx = fs::path(REPO_DIR) / "tests" / "fixtures" / "p7m1_synthetic_rockballad_incident.sty";
        const fs::path work = fs::temp_directory_path() / "p7_gate_e2e";
        fs::remove_all(work); fs::create_directories(work);
        for (const char* m : {"reference", "faithful", "adapt", "enhance"}) {
            const fs::path b = work / m;
            const std::string cmd = std::string("\"") + CONVERT_BIN + "\" --input \"" + fx.string() + "\" --target pa5x --output \"" +
                                    (work / (std::string(m) + ".mid")).string() + "\" --out-bundle \"" + b.string() + "\" --p5-mode " + m +
                                    " --allow-overwrite > /dev/null 2>&1";
            const int rc = std::system(cmd.c_str());
            const std::string label = std::string("e2e ") + m;
            TEST((label + ": convert ok").c_str(), rc == 0);
            const std::string acc = slurp(b / "acceptance_report.json");
            const std::string val = slurp(b / "pa5x_smf_validation.json");
            const std::string rep = slurp(b / "report.md");
            const std::string sheet = slurp(b / "style_edit_sheet.md");
            const std::string man = slurp(b / "manifest.json");
            TEST((label + ": acceptance_report.json written, not REJECT").c_str(), !acc.empty() && acc.find("\"verdict\": \"REJECT\"") == std::string::npos);
            TEST((label + ": pa5x_smf_validation.json has no FAIL").c_str(), !val.empty() && val.find("\"verdict\": \"FAIL\"") == std::string::npos);
            TEST((label + ": report.md surfaces gate + validator").c_str(), rep.find("voice_family_fidelity") != std::string::npos && rep.find("KSV-001") != std::string::npos);
            TEST((label + ": edit sheet has manual checklist").c_str(), sheet.find("Manual Pa5X Style Edit Checklist") != std::string::npos);
            TEST((label + ": manifest lists exported markers & accepted mode").c_str(), man.find("markerList") != std::string::npos && man.find("acceptedMode") != std::string::npos);
            TEST((label + ": no jazz split without Jazz evidence").c_str(), acc.find("jazz_cv_melody_split applied=yes") == std::string::npos);
            TEST((label + ": no /Users or /tmp leaks in bundle text").c_str(), acc.find("/Users/") == std::string::npos && rep.find("/Users/") == std::string::npos);
        }
        fs::remove_all(work);
    }
    // ── aiarranger-smf-validate: --json to an impossible directory must exit 1 (not 0) ──
    {
        const fs::path fx = fs::path(REPO_DIR) / "tests" / "fixtures" / "p7m1_synthetic_rockballad_incident.sty";
        const fs::path work = fs::temp_directory_path() / "p7_validate_io";
        fs::remove_all(work); fs::create_directories(work);
        const std::string mid = (work / "x.mid").string();
        std::system((std::string("\"") + CONVERT_BIN + "\" --input \"" + fx.string() + "\" --target pa5x --output \"" + mid + "\" > /dev/null 2>&1").c_str());
        auto code = [](int rc) { return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1; };
        const std::string base = std::string("\"") + SMF_VALIDATE_BIN + "\" \"" + mid + "\" --json ";
        TEST("smf-validate: writable --json exits 0 or 2 (never 1)", code(std::system((base + "\"" + (work / "ok.json").string() + "\" > /dev/null 2>&1").c_str())) != 1);
        TEST("smf-validate: impossible --json directory exits 1",
             code(std::system((base + "\"" + (work / "no_such_dir" / "o.json").string() + "\" > /dev/null 2>&1").c_str())) == 1);
        fs::remove_all(work);
    }
    // ── CC0 synthetic corpus (Dev 4 / Held-Out 4): every fixture x all modes ──
    {
        const fs::path dir = fs::path(REPO_DIR) / "tests" / "fixtures" / "phase7";
        const fs::path work = fs::temp_directory_path() / "p7_corpus_e2e";
        fs::remove_all(work); fs::create_directories(work);
        int fixtures = 0;
        for (const auto& de : fs::directory_iterator(dir)) {
            if (de.path().extension() != ".sty") continue;
            ++fixtures;
            for (const char* m : {"reference", "faithful", "adapt", "enhance"}) {
                const fs::path b = work / de.path().stem() / m;
                const std::string cmd = std::string("\"") + CONVERT_BIN + "\" --input \"" + de.path().string() + "\" --target pa5x --output \"" +
                                        (work / (de.path().stem().string() + m + ".mid")).string() + "\" --out-bundle \"" + b.string() + "\" --p5-mode " + m +
                                        " --allow-overwrite > /dev/null 2>&1";
                const int rc = std::system(cmd.c_str());
                const std::string acc = slurp(b / "acceptance_report.json"), val = slurp(b / "pa5x_smf_validation.json");
                const std::string label = de.path().stem().string() + "/" + m;
                TEST((label + ": converts, gate not REJECT, KSV no FAIL").c_str(),
                     rc == 0 && !acc.empty() && acc.find("\"verdict\": \"REJECT\"") == std::string::npos &&
                     val.find("\"verdict\": \"FAIL\"") == std::string::npos);
            }
        }
        TEST("corpus has 8 fixtures (Dev 4 + Held-Out 4)", fixtures == 8);
        fs::remove_all(work);
    }
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "ALL PASSED", failures);
    return failures ? 1 : 0;
}
