#ifndef AI_ARRANGER_EXPORTERS_KORG_PHASE7_BUNDLE_H
#define AI_ARRANGER_EXPORTERS_KORG_PHASE7_BUNDLE_H

// P7-M5/M7/M8 bundle glue shared by the CLI and the Studio controller: runs the independent Pa5X SMF
// validator on the written bytes, evaluates the independent acceptance gate, and renders sidecar sections
// that describe the ACCEPTED (final) style rather than the untouched Mode A (RC-05).

#include "exporters/korg/independent_acceptance_gate.h"

#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace ai_arranger::exporters::korg::quality {

struct Phase7BundleInputs {
    GateInputs gate;                       // source/final_style/report/modes already filled by the caller
    const Style* baseline = nullptr;       // Mode A style (what the sidecars used to describe)
    const std::vector<uint8_t>* smf_bytes = nullptr;
    std::string gate_decision;             // ACCEPTED | REJECTED_FALLBACK_TO_MODE_A | BASELINE_MODE_A | ...
    std::string style_name;
};

struct Phase7BundleOutputs {
    validator::Result smf;
    std::string smf_json, smf_md;
    GateReport gate;
    std::string gate_json, gate_md;
    std::string edit_sheet_addendum;       // appended to style_edit_sheet.md
    std::string soundmap_addendum;         // '#' comment lines appended to soundmap.txt
    std::string marker_list_json;          // ["i1cv1",...] embedded in manifest.json
    bool final_differs_from_baseline = false;
};

namespace bundle_detail {
inline std::string markerListJson(const Style& s) {
    std::string o = "[";
    for (size_t i = 0; i < s.elements.size(); ++i) o += std::string(i ? ", " : "") + "\"" + s.elements[i].marker + "\"";
    return o + "]";
}
// per channel: ordered list of (marker, "msb/lsb/pc") from the tick-0 Bank/PC actually emitted
inline std::map<int, std::vector<std::pair<std::string, std::string>>> voicesPerChannel(const Style& s) {
    std::map<int, std::vector<std::pair<std::string, std::string>>> out;
    for (const auto& el : s.elements) {
        std::map<int, std::array<int, 3>> v;
        for (const auto& e : el.events) {
            if (e.tick != 0) continue;
            const int ch = e.status & 0x0F;
            auto& a = v.try_emplace(ch, std::array<int, 3>{-1, -1, -1}).first->second;
            if ((e.status & 0xF0u) == 0xB0u && e.d1 == 0) a[0] = e.d2;
            else if ((e.status & 0xF0u) == 0xB0u && e.d1 == 32) a[1] = e.d2;
            else if ((e.status & 0xF0u) == 0xC0u) a[2] = e.d1;
        }
        for (const auto& [ch, a] : v)
            if (a[2] >= 0) out[ch].push_back({el.marker, std::to_string(a[0]) + "/" + std::to_string(a[1]) + "/" + std::to_string(a[2])});
    }
    return out;
}
inline const char* kChecklist =
    "| Parameter (not carried by SMF) | Where to set it on the Pa5X |\n|---|---|\n"
    "| Style tempo (FF 51 persistence unverified) | Style Edit header |\n"
    "| Per-element Key/Chord and Chord Table (CV1..CV6 triggers) | Style Edit > Element Controls |\n"
    "| NTT / NTR, Wrap Around, Bass Inversion, Key Range, Retrigger | Style Edit > Element Track Controls |\n"
    "| Sounds for UNRESOLVED tracks and Bank/PC survival check (K9) | Style Edit > Track Controls / Sound |\n"
    "| Guitar Mode / strumming, MegaVoice articulations (no SMF equivalent) | Style Edit > Guitar Mode |\n"
    "| Keyboard Sets and Pads linked to the Style | Save with the Style on the Pa5X |\n"
    "| FX routing, track EQ, Drum key overrides (SMF carries only CC91/CC93 sends) | Mixer / FX pages |\n"
    "| `br` (Break) and `i3` (Intro 3) round-trip behavior | verify on hardware (NEEDS_HARDWARE_VERIFICATION_ON_PA5X) |\n";
}  // namespace bundle_detail

inline Phase7BundleOutputs buildPhase7Bundle(const Phase7BundleInputs& in) {
    using namespace bundle_detail;
    Phase7BundleOutputs o;
    const Style& fin = *in.gate.final_style;
    o.marker_list_json = markerListJson(fin);

    // ---- edit-sheet addendum -----------------------------------------------------------------------
    std::ostringstream s;
    s << "\n## 4. Accepted-Style Element Inventory (describes the exact `converted.mid`)\n\n"
      << "- Requested mode: `" << in.gate.requested_mode << "` | effective mode: `" << in.gate.effective_mode << "` | gate decision: `" << in.gate_decision << "`\n"
      << "- Rules applied by Mode B/C: ";
    if (in.gate.mode_b_rule_ids.empty()) s << "none";
    for (size_t i = 0; i < in.gate.mode_b_rule_ids.size(); ++i) s << (i ? ", " : "") << "`" << in.gate.mode_b_rule_ids[i] << "`";
    s << "\n- Elements in the exported SMF: " << fin.elements.size() << (in.baseline ? " (Mode A baseline: " + std::to_string(in.baseline->elements.size()) + ")" : "") << "\n\n"
      << "| Marker | Bars | Meter | NoteOns | Origin |\n|---|---|---|---|---|\n";
    std::set<std::string> baseMarkers;
    if (in.baseline) for (const auto& e : in.baseline->elements) baseMarkers.insert(e.marker);
    for (const auto& el : fin.elements) {
        uint64_t n = 0;
        for (const auto& e : el.events) if ((e.status & 0xF0u) == 0x90u && e.d2 > 0) ++n;
        const uint64_t bar = fin.ppqn ? uint64_t{fin.ppqn} * 4u * el.num / std::max<uint8_t>(el.den, 1) : 1;
        s << "| `" << el.marker << "` | " << (bar ? el.length / bar : 0) << " | " << int(el.num) << "/" << int(el.den) << " | " << n << " | "
          << (!in.baseline || baseMarkers.count(el.marker) ? "Mode A baseline element" : "ADDED by Mode B/C (set Key/Chord + Chord Table for this CV!)") << " |\n";
    }
    validator::Options vo;
    vo.have_bundle = true;
    o.final_differs_from_baseline = in.baseline && markerListJson(*in.baseline) != o.marker_list_json;
    if (in.smf_bytes) {
        // Provisional parity input in the real sidecar formats (inventory table / qualitySummary keys). The
        // authoritative KSV-020 run is validateWrittenSidecars() on the files actually written.
        vo.style_edit_sheet_text = s.str();
        vo.manifest_text = "{\"qualitySummary\": {\"elementsExported\": " + std::to_string(fin.elements.size()) +
                           ", \"markerList\": " + o.marker_list_json + "}}";
        o.smf = validator::validateBytes(*in.smf_bytes, vo);
    }
    GateInputs g = in.gate;
    g.smf = in.smf_bytes ? &o.smf : nullptr;
    o.gate = evaluateIndependentAcceptance(g);
    o.gate_json = formatGateJson(o.gate);
    o.gate_md = formatGateMarkdown(o.gate);

    // ---- validation markdown -------------------------------------------------------------------
    {
        std::ostringstream m;
        m << "## Pa5X SMF Validation (independent, KSV-001..020)\n\n- Verdict: **" << o.smf.verdict << "** (fail " << o.smf.summary.fail_count
          << ", warn " << o.smf.summary.warn_count << ", pass " << o.smf.summary.pass_count
          << "); offline spec-compliance check only, hardwareVerified=false, l3Status=NOT_TESTED\n\n| Check | Status | Violations | First sample |\n|---|---|---|---|\n";
        for (const auto& c : o.smf.checks)
            m << "| " << c.id << " " << c.name << " | " << c.status << " | " << c.violation_count << " | "
              << (c.samples.empty() ? "" : c.samples.front()) << " |\n";
        o.smf_md = m.str();
    }
    o.smf_json = in.smf_bytes ? validator::toJson(o.smf, "converted.mid", "", in.smf_bytes->size()) : std::string();

    const auto vc = voicesPerChannel(fin);
    std::ostringstream sw;
    for (const auto& [ch, list] : vc) {
        std::set<std::string> distinct;
        for (const auto& p : list) distinct.insert(p.second);
        if (distinct.size() < 2) continue;
        sw << "- Korg ch " << ch + 1 << " changes voice by section:";
        for (const auto& p : list) sw << " " << p.first << "=" << p.second;
        sw << "\n";
    }
    s << "\n### Section-dependent voice changes (tick-0 Bank/PC per element, Pa5X MSB/LSB/PC)\n\n"
      << (sw.str().empty() ? "_None: every track keeps one voice in all exported elements._\n" : sw.str());
    s << "\n" << o.smf_md << "\n## 5. Manual Pa5X Style Edit Checklist (parameters SMF cannot carry)\n\n" << kChecklist
      << "\n`style.uasf` is the parsed-source canonical IR and is identical for every mode; mode-specific state lives in `converted.mid`, this sheet, `manifest.json` and `acceptance_report.json`.\n";
    o.edit_sheet_addendum = s.str();

    std::ostringstream sm;
    sm << "\n# ---- Accepted style (" << in.gate.effective_mode << ", gate " << in.gate_decision << "): voices actually emitted at tick 0 of each element ----\n"
       << "# (comment lines only; they do not change the soundmap above. Section-dependent voice switches are listed per element.)\n";
    for (const auto& [ch, list] : vc) {
        sm << "# Korg ch " << ch + 1 << ":";
        for (const auto& p : list) sm << " " << p.first << "=" << p.second;
        sm << "\n";
    }
    o.soundmap_addendum = sm.str();
    return o;
}

// Replaces the PENDING Tier 1/2 rows of a style_edit_sheet with the real validator / acceptance-gate outcome.
// Tier 1 = KSV validator verdict is not FAIL; Tier 2 = Tier 1 and the gate verdict is ACCEPT*. No SMF => stays NOT_EVALUATED.
inline std::string stampTierStatus(std::string sheet, const Phase7BundleOutputs& o, bool smf_evaluated) {
    if (!smf_evaluated) return sheet;
    const bool t1 = o.smf.verdict != "FAIL";
    const bool t2 = t1 && (o.gate.verdict == "ACCEPT" || o.gate.verdict == "ACCEPT_WITH_WARNINGS");
    auto sub = [&](const std::string& label, const std::string& pending, const std::string& now) {
        const std::string from = "`" + label + "` — " + pending;
        const auto at = sheet.find(from);
        if (at != std::string::npos) sheet.replace(at, from.size(), "`" + label + "` — " + now);
    };
    sub("Tier 1: Valid MIDI", "NOT_EVALUATED (PENDING: validator has not run)",
        t1 ? "ACHIEVED offline (KSV verdict " + o.smf.verdict + ")" : "FAIL / NOT_ACHIEVED (KSV verdict FAIL, " + std::to_string(o.smf.summary.fail_count) + " failed checks)");
    sub("Tier 2: Offline-Validated Korg SMF", "NOT_EVALUATED (PENDING: validator + acceptance gate have not run)",
        t2 ? "ACHIEVED offline only (gate " + o.gate.verdict + ")" : "FAIL / NOT_ACHIEVED (KSV " + o.smf.verdict + ", gate " + o.gate.verdict + ")");
    return sheet;
}

// Authoritative KSV-020: re-validates the SMF bytes against the sidecar TEXT THAT WAS WRITTEN (read back from disk).
// Returns an empty string when KSV-020 passes, otherwise a one-line failure description.
inline std::string validateWrittenSidecars(const std::vector<uint8_t>& smf, const std::string& sheetText,
                                           const std::string& manifestText) {
    validator::Options vo;
    vo.have_bundle = true;
    vo.style_edit_sheet_text = sheetText;
    vo.manifest_text = manifestText;
    const auto r = validator::validateBytes(smf, vo);
    const auto* c = r.find("KSV-020");
    if (c && c->status == "PASS") return {};
    return "KSV-020 sidecar parity failed" + (c && !c->samples.empty() ? ": " + c->samples.front() : std::string());
}

}  // namespace ai_arranger::exporters::korg::quality

#endif  // AI_ARRANGER_EXPORTERS_KORG_PHASE7_BUNDLE_H
