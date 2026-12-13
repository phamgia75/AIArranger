// aiarranger-convert: Yamaha Genos .sty -> Korg Pa5X Style SMF (separated by markers),
// with structured single-file bundle output (--out-bundle), reproducible SHA-256
// manifests (--manifest), unresolved instrument reports (--unresolved-report),
// opt-in rubato baking (--bake-rubato), and batch directory conversion (--batch-dir).
//
// Single-file legacy / direct mode:
//   aiarranger-convert --input Style.sty --target pa5x --output Style.mid
//                      [--ppqn N] [--sound-map FILE] [--sound-template FILE] [--report FILE]
//                      [--manifest FILE] [--unresolved-report FILE] [--out-bundle DIR]
// Single-file bundle mode:
//   aiarranger-convert --input Style.sty --out-bundle OutDir [--target pa5x] [...]
// Batch mode:
//   aiarranger-convert --batch-dir InDir --out-dir OutDir [--strict-batch] [--flat] [...]
// Compare mode:
//   aiarranger-convert --compare Style.mid --with Pa5X_Export.mid
//
// Exit: 0 = written and validated / round trip equal / all batch styles ok,
//       1 = usage, invalid flags, or unreadable input/config error,
//       2 = conversion or validation failed (no corrupt SMF written) / round trip differs / batch had failures.

#include "engine/uasf/serializer.h"
#include "exporters/korg/acceptance_gate.h"
#include "exporters/korg/conversion_manifest.h"
#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/musical_quality_analyzer.h"
#include "exporters/korg/pa5x_sound_matcher.h"
#include "exporters/korg/phase7_bundle.h"
#include "exporters/korg/sff1_route.h"
#include "exporters/korg/sound_map.h"
#include "exporters/korg/style_correction_proposer.h"
#include "exporters/korg/style_enhancer.h"
#include "exporters/korg/target_kst_drum_adapter.h"
#include "exporters/korg/timbre_profiler.h"
#include "importers/sff1/sff1_mapper.h"
#include "importers/sff1/sff1_reader.h"
#include "intelligence/quality_intelligence.h"
#include "media/panative/ccr_canonical_stg_bridge.h"
#include "ui/studio/style_converter_controller.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#ifndef _WIN32
#include <sys/stat.h>
#endif

using namespace ai_arranger;
using namespace ai_arranger::exporters::korg;
namespace fs = std::filesystem;

namespace {

int usage() {
    std::cerr << "usage: aiarranger-convert <style.sty> --dest <folder> [--mode <faithful|reference|adapt|enhance>] [--overwrite|-f]\n"
                 "                          [--diagnostic-export --diagnostic-dir <folder>]   (Standard Export: writes ONLY <style stem>.mid)\n"
                 "       aiarranger-convert <style.sty> --format stg [--dest <folder> | -o <out.stg>] [--stg-template <tpl.stg>]\n"
                 "                          [--diagnostic-midi] [--emit-resource-manifest] [--overwrite|-f]\n"
                 "                          (Native Pa5X .stg Export — --native-stg is an alias for --format stg;\n"
                 "                           publishes only after structural validation; hardwareVerified=false, NATIVE_SOUND_WRITE_HOLD=ACTIVE)\n"
                 "       aiarranger-convert --batch-dir <in_dir> --format stg --dest <folder> [--flat] [--stg-template <tpl.stg>]\n"
                 "                          [--diagnostic-midi] [--emit-resource-manifest] [--overwrite|-f] [--mode reference|faithful]\n"
                 "       aiarranger-convert --batch-dir <in_dir> --dest <folder> [--flat] [--overwrite] [--diagnostic-export --diagnostic-dir <folder>]\n"
                 "engineering bundles: aiarranger-convert --input <file.sty> ... (legacy flags below; --batch-dir + --out-dir + --diagnostic-export keeps the bundle layout)\n"
                 "usage: aiarranger-convert --input <file.sty> --target pa5x --output <file.mid>\n"
                 "                          [--ppqn N] [--sound-map|--soundmap FILE] [--sound-template FILE] [--report FILE]\n"
                 "                          [--out-bundle DIR] [--manifest FILE] [--unresolved-report FILE]\n"
                 "                          [--break-policy <cap|withhold>] [--quality-mode <quality|raw>] [--raw]\n"
                 "                          [--megavoice-mode <auto|sanitize|preserve>] [--drum-remap <on|off>]\n"
                 "                          [--cv-split [on|off]] [--normalize-source-chord <on|off>]\n"
                 "                          [--mix-normalize <on|off>] [--groove-normalize <on|off>]\n"
                 "                          [--xg-sysex-mix <on|off>] [--headroom-normalize <on|off>]\n"
                 "                          [--bake-rubato [on|off]] [--style-edit-sheet FILE]\n"
                 "                          [--auto-sound-map | --no-auto-sound-map]\n"
                 "                          [--target-kst <dir>] [--prefer-target-user-sounds] [--dump-soundmap FILE]\n"
                 "                          [--enhance <off|recommended>] [--analyze-musical-quality <dir_or_prefix>]\n"
                 "                          [--propose-fixes <dir>] [--apply-verified-fixes]\n"
                 "                          [--listening-record <path.json>] [--validation-bundle <dir>]\n"
                 "                          [--p5-mode <reference|faithful|adapt|enhance>] [--mode <reference|faithful|adapt|enhance|intelligent>]\n"
                 "                          [--fidelity-ledger FILE] [--p5-target <pa5x|genos2|korg_pa|ketron_event|roland>]\n"
                 "                          [--p5-intelligence-report <dir>] [--p5-lock-tracks <csv>] [--allow-overwrite]\n"
                 "       aiarranger-convert --input <file.sty> --out-bundle <dir> [options...]\n"
                 "       aiarranger-convert --input <file.sty> --validation-bundle <dir> [--enhance off|recommended] [--p5-mode ...] [--listening-record FILE] [options...]\n"
                 "       aiarranger-convert --batch-dir <in_dir> --out-dir <out_dir> [--strict-batch] [--flat] [--allow-overwrite] [--p5-mode ...] [options...]\n"
                 "       aiarranger-convert --compare <ours.mid> --with <pa5x_export.mid>\n"
                 "sound-map lines: <track> <msb> <lsb> <pc> | <section>.<track> <msb> <lsb> <pc> | <key> unresolved\n";
    return 1;
}

bool readTextFile(const fs::path& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        std::cerr << "cannot open " << path.string() << "\n";
        return false;
    }
    out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (f.bad()) {
        std::cerr << "error reading " << path.string() << "\n";
        return false;
    }
    return true;
}

bool ensureParentDir(const fs::path& path) {
    const fs::path parent = path.parent_path();
    if (parent.empty()) return true;
    std::error_code ec;
    fs::create_directories(parent, ec);
    if (ec) {
        std::cerr << "cannot create directory " << parent.string() << ": " << ec.message() << "\n";
        return false;
    }
    return true;
}

bool resolveAnalyzeOutputPaths(const std::string& arg, fs::path& outJson, fs::path& outMd) {
    if (arg.empty()) return false;
    std::error_code ec;
    const bool endsWithSep = (arg.back() == '/' || arg.back() == '\\');
    const fs::path p(arg);
    const bool existsAsDir = fs::exists(p, ec) && fs::is_directory(p, ec);
    if (endsWithSep || existsAsDir) {
        if (fs::exists(p, ec) && !fs::is_directory(p, ec)) {
            std::cerr << "analyze output target exists and is not a directory: " << arg << "\n";
            return false;
        }
        fs::create_directories(p, ec);
        if (ec) {
            std::cerr << "cannot create analyze output directory " << arg << ": " << ec.message() << "\n";
            return false;
        }
        outJson = p / "musical_quality.json";
        outMd = p / "musical_quality.md";
        return true;
    }
    outJson = fs::path(arg + ".json");
    outMd = fs::path(arg + ".md");
    return ensureParentDir(outJson);
}

std::string fmtSigned2(double v) {
    std::ostringstream o;
    o << std::fixed << std::setprecision(2) << (v >= 0.0 ? "+" : "") << v;
    return o.str();
}

std::string fmtUnsigned2(double v) {
    std::ostringstream o;
    o << std::fixed << std::setprecision(2) << v;
    return o.str();
}

std::string formatComparisonBvsCMd(
    const std::string& styleName,
    const quality::MusicalQualityReport& mqB,
    const quality::MusicalQualityReport& mqC,
    const quality::MusicalQualityDelta& delta,
    const quality::EnhanceResult& enh,
    const std::string& shaB,
    const std::string& shaC) {
    std::ostringstream o;
    o << "# Candidate B (Mode A Faithful) vs. Candidate C (Mode B Enhanced): " << styleName << "\n\n";
    o << "- **Epistemic Boundary:** `hardwareVerified: false` | `l3Status: NOT_TESTED` | `independentFromFrozenQ1: true`\n";
    o << "- **Mode A Integrity:** Candidate B (`candidate_b_faithful/converted.mid`) was **NOT mutated** by Mode B.\n";
    o << "- **Candidate B SHA-256:** `" << shaB << "`\n";
    o << "- **Candidate C SHA-256:** `" << shaC << "` ("
      << (shaB == shaC ? "identical — 0 enhancement edits needed" : "modified by opt-in Mode B rules") << ")\n";
    o << "- **Overall Musical Quality Score:** `" << fmtUnsigned2(mqB.overall_musical_score)
      << "` -> `" << fmtUnsigned2(mqC.overall_musical_score)
      << "` (`" << fmtSigned2(delta.overall_delta) << "`)\n";
    o << "- **Critical Regressions Introduced:** `" << (delta.any_critical_regression ? "YES" : "NO (0)") << "`\n";
    o << "- **Enhancement Actions Applied:** `" << enh.stats.actions_applied
      << "` (`vel=" << enh.stats.notes_velocity_adjusted
      << "`, `pitch=" << enh.stats.notes_pitch_adjusted
      << "`, `cc+=" << enh.stats.cc_events_added
      << "`, `cc-=" << enh.stats.cc_events_removed
      << "`, `cv+=" << enh.stats.cv_elements_synthesized << "`)\n\n";

    o << "## 12-Dimension Side-by-Side Comparison\n\n";
    o << "| # | Dimension | Mode A (Faithful) | Mode B (Enhanced) | Delta | Status (A -> B) |\n";
    o << "|---:|---|---:|---:|---:|---|\n";
    for (size_t i = 0; i < 12u; ++i) {
        const auto& db = mqB.dimensions[i];
        const auto& dc = mqC.dimensions[i];
        o << "| " << static_cast<unsigned>(db.id)
          << " | " << db.name
          << " | " << fmtUnsigned2(db.score)
          << " | " << fmtUnsigned2(dc.score)
          << " | `" << fmtSigned2(delta.dimension_deltas[i]) << "`"
          << " | `" << db.status << "` -> `" << dc.status << "` |\n";
    }

    o << "\n## Finding Delta\n\n";
    o << "- **Resolved Findings (" << delta.resolved_finding_codes.size() << "):** ";
    if (delta.resolved_finding_codes.empty()) {
        o << "_none_\n";
    } else {
        for (size_t i = 0; i < delta.resolved_finding_codes.size(); ++i) {
            if (i > 0u) o << ", ";
            o << "`" << delta.resolved_finding_codes[i] << "`";
        }
        o << "\n";
    }
    o << "- **Newly Introduced Warnings (" << delta.newly_introduced_warnings.size() << "):** ";
    if (delta.newly_introduced_warnings.empty()) {
        o << "_none_\n";
    } else {
        for (size_t i = 0; i < delta.newly_introduced_warnings.size(); ++i) {
            if (i > 0u) o << ", ";
            o << "`" << delta.newly_introduced_warnings[i] << "`";
        }
        o << "\n";
    }
    o << "\nSee `candidate_c_enhanced/enhancement_actions.md` for every reversible edit record.\n";
    return o.str();
}

std::string formatEnhancedManifestJson(
    const std::string& styleName,
    const std::string& inputSha256,
    const std::string& faithfulMidSha256,
    const quality::EnhanceResult& enh,
    const std::vector<ArtifactEntry>& artifacts) {
    using namespace manifest_detail;
    std::ostringstream o;
    o << "{\n";
    o << "  \"schema\": \"aiarranger-enhanced-candidate-manifest/1\",\n";
    o << "  \"inputFilename\": " << jsonString(styleName) << ",\n";
    o << "  \"inputSha256\": " << jsonString(inputSha256) << ",\n";
    o << "  \"faithfulCandidateMidSha256\": " << jsonString(faithfulMidSha256) << ",\n";
    o << "  \"conversionMode\": " << jsonString(quality::conversionModeName(enh.mode)) << ",\n";
    o << "  \"ok\": " << (enh.ok ? "true" : "false") << ",\n";
    o << "  \"hardwareVerified\": false,\n";
    o << "  \"l3Status\": \"NOT_TESTED\",\n";
    o << "  \"outputFormat\": \"PA5X_MAPPED_SMF_IMPORT_ARTIFACT\",\n";
    o << "  \"nativeStyBinaryVerified\": false,\n";
    o << "  \"independentFromFrozenQ1\": true,\n";
    o << "  \"enhancementStats\": {\n";
    o << "    \"actionsApplied\": " << enh.stats.actions_applied << ",\n";
    o << "    \"notesVelocityAdjusted\": " << enh.stats.notes_velocity_adjusted << ",\n";
    o << "    \"notesPitchAdjusted\": " << enh.stats.notes_pitch_adjusted << ",\n";
    o << "    \"ccEventsAdded\": " << enh.stats.cc_events_added << ",\n";
    o << "    \"ccEventsRemoved\": " << enh.stats.cc_events_removed << ",\n";
    o << "    \"cvElementsSynthesized\": " << enh.stats.cv_elements_synthesized << ",\n";
    o << "    \"rolledBackOnGuardrail\": " << (enh.stats.rolled_back_on_guardrail ? "true" : "false") << "\n";
    o << "  },\n";
    o << "  \"artifacts\": [\n";
    for (size_t i = 0; i < artifacts.size(); ++i) {
        const auto& a = artifacts[i];
        o << "    {\n";
        o << "      \"role\": " << jsonString(a.role) << ",\n";
        o << "      \"relativePath\": " << jsonString(a.relative_path) << ",\n";
        o << "      \"sizeBytes\": " << a.size_bytes << ",\n";
        o << "      \"sha256\": " << jsonString(a.sha256) << "\n";
        o << "    }" << (i + 1u < artifacts.size() ? "," : "") << "\n";
    }
    o << "  ]\n";
    o << "}\n";
    return o.str();
}

std::string formatOperatorPrepNotesMd(
    const std::string& styleName,
    bool hasEnhanced,
    const std::string& shaB,
    const std::string& shaC) {
    std::ostringstream o;
    o << "# Hardware Session Staging — Operator Preparation Notes\n\n";
    o << "**STATUS STAMP:** `OFFLINE_STAGING_ONLY — NO_HARDWARE_WRITES — HARDWARE_AUTHORIZATION_REQUIRED`\n\n";
    o << "- **Style:** `" << styleName << "`\n";
    o << "- **Hardware Access Performed by CLI:** `NONE` (zero CoreMIDI, zero USB, zero device writes)\n";
    o << "- **Candidate B (Mode A Faithful) SMF SHA-256:** `" << shaB << "` (`../candidate_b_faithful/converted.mid`)\n";
    if (hasEnhanced) {
        o << "- **Candidate C (Mode B Enhanced) SMF SHA-256:** `" << shaC
          << "` (`../candidate_c_enhanced/converted.mid`)\n";
    }
    o << "\n## Pre-Flight Checklist (Before Authorized Pa5X Hardware Audition)\n\n";
    o << "1. Verify SHA-256 digests in `SHA256SUMS.txt` before copying any `.mid` to a verified FAT32 USB drive.\n";
    o << "2. Confirm full verified backup of any user Pa5X library before loading test styles into a temporary User bank slot.\n";
    o << "3. Review `style_edit_sheet.md` (Section 0 Import SMF & CV1..CV6 Chord Table/Key-Chord setup, Section 1 NTT/Bass Inversion/Wrap/Key Range/EQ, Section 2 Sound assignments, Section 3 XG SysEx advisories).\n";
    o << "4. On Pa5X: **Style Edit > Menu > Import/Export > Import SMF**, check **Initialize**, press **SHIFT + Execute**.\n";
    o << "5. Audition Intros, Variations `V1..V4`, Fills `F1..F4`, Break, and Endings across `Maj / Min / 7th / Dim / Sus4` chords";
    if (hasEnhanced) {
        o << " — perform blind A/B listening comparing Candidate B (Mode A Faithful) vs. Candidate C (Mode B Enhanced)";
    }
    o << ".\n";
    o << "6. Record honest musician ratings and defects in `LISTENING_RECORD_TEMPLATE.json`, explicitly set `\"source_class\"` (`\"REAL_GENOS_HUMAN\"` or `\"SYNTHETIC_CC0\"`), `\"is_template\": false`, `\"hardware_verified\": true`, and `\"overall_rating_1_to_5\"` (`1..5`), save to a new file (e.g., `listening_record_completed.json`), and re-run `aiarranger-convert --validation-bundle ... --listening-record listening_record_completed.json` to compute the hardware-verified Acceptance Gate grade (the completed JSON is also directly compatible with `calibrate_analyzer_human.py`).\n";
    return o.str();
}

std::string formatValidationSummaryMd(
    const std::string& styleName,
    const ConversionManifest& manifestB,
    const quality::MusicalQualityReport& mqB,
    bool hasEnhanced,
    const quality::MusicalQualityReport* mqC,
    const quality::MusicalQualityDelta* delta,
    const quality::EnhanceResult* enh,
    const quality::AcceptanceReport& acceptance,
    const std::string& shaB,
    const std::string& shaC) {
    std::ostringstream o;
    o << "# Practical Musician Validation Workflow Summary: " << styleName << "\n\n";
    o << "- **Workflow Version:** Phase 3 P3-M7/M8 (10-Step Offline Validation Bundle)\n";
    o << "- **Proposed Acceptance Verdict:** **`" << quality::acceptanceGradeDisplay(acceptance.grade)
      << "`** (`criteriaStatus: " << acceptance.criteria_status << "`)\n";
    o << "- **Epistemic Boundary:** `hardwareVerified: " << (acceptance.hardware_verified ? "true" : "false")
      << "` | `l3Status: " << acceptance.l3_status
      << "` | `independentFromFrozenQ1: true`\n";
    o << "- **Mode B Opt-In Enhancement:** `" << (hasEnhanced ? "recommended (Candidate C generated alongside untouched Candidate B)" : "off (Mode A Faithful only)") << "`\n\n";

    o << "## 10-Step Musician Validation Checklist\n\n";
    o << "| Step | Stage | Status | Artifact |\n";
    o << "|---:|---|---|---|\n";
    o << "| 1 | Ingest & Hash Source Style (`SHA-256`) | DONE | `candidate_b_faithful/manifest.json` |\n";
    o << "| 2 | Mode A Faithful Conversion (`mapToKorg`) | DONE (`" << manifestB.elements_exported << "` elements) | `candidate_b_faithful/converted.mid` |\n";
    o << "| 3 | Independent SMF Re-Parse & Validator Check | PASS (`0` hard violations) | `candidate_b_faithful/report.md` |\n";
    o << "| 4 | Sound Resolution & Unresolved Audit | `" << acceptance.offline.unresolved_total_sounds
      << "` unresolved (`" << acceptance.offline.unresolved_critical_sounds << "` critical) | `candidate_b_faithful/unresolved_sounds.md` |\n";
    o << "| 5 | Pa5X Style Edit Parameter Sheet (`Section 0..3`) | DONE | `candidate_b_faithful/style_edit_sheet.md` |\n";
    o << "| 6 | 12-Dimension Read-Only Musical Quality Critique (Mode A) | `"
      << fmtUnsigned2(mqB.overall_musical_score) << " / 100.00` | `musical_quality_faithful.md` |\n";
    if (hasEnhanced && mqC && delta && enh) {
        o << "| 7 | Opt-In Mode B Reversible Enhancement (`--enhance recommended`) | DONE (`"
          << enh->stats.actions_applied << "` actions, Mode A untouched) | `candidate_c_enhanced/enhancement_actions.md` |\n";
        o << "| 8 | Side-by-Side Candidate B vs. Candidate C Diff | `"
          << fmtUnsigned2(mqC->overall_musical_score) << "` (`" << fmtSigned2(delta->overall_delta)
          << "`) | `comparison_b_vs_c.md` |\n";
    } else {
        o << "| 7 | Opt-In Mode B Reversible Enhancement (`--enhance off`) | SKIPPED (default Mode A) | _(re-run with `--enhance recommended` to generate Candidate C)_ |\n";
        o << "| 8 | Side-by-Side Candidate B vs. Candidate C Diff | N/A | _(generated when `--enhance recommended` is passed)_ |\n";
    }
    o << "| 9 | Proposed Production Acceptance Gate (`Grade A-U`) | **`"
      << quality::acceptanceGradeDisplay(acceptance.grade) << "`** | `acceptance_report.md` / `acceptance_report.json` |\n";
    o << "| 10 | Offline Hardware Session Staging (Zero HW Writes) | STAGED (`OFFLINE_STAGING_ONLY`) | `hardware_session_staging/OPERATOR_PREP_NOTES.md` |\n\n";

    o << "## Key Digests\n\n";
    o << "- **Input Style SHA-256:** `" << manifestB.input_sha256 << "`\n";
    o << "- **Candidate B (`converted.mid`) SHA-256:** `" << shaB << "`\n";
    if (hasEnhanced) {
        o << "- **Candidate C (`converted.mid`) SHA-256:** `" << shaC << "`\n";
    }

    o << "\n## Gate Reasons & Next Actions\n\n";
    for (const auto& r : acceptance.gate_reasons) o << "- **Reason:** " << r << "\n";
    for (const auto& a : acceptance.required_next_actions) o << "- **Next Action:** " << a << "\n";
    return o.str();
}

bool writeText(const fs::path& path, const std::string& text) {
    std::ofstream f(path, std::ios::binary);
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
    f.close();
    if (!f) std::cerr << "cannot write " << path.string() << "\n";
    return static_cast<bool>(f);
}

// Bundle MIDI goes through the guarded atomic SMF publisher: a symlinked/aliased leaf is replaced, never written
// through, and a .stg path is refused (anti-disguise). Re-running into an existing bundle still replaces the file.
bool writeBundleMid(const fs::path& path, const std::vector<uint8_t>& bytes) {
    std::string err;
    if (ui::studio::conv_detail::publishSmfFileAtomic(path, bytes, /*allowOverwrite=*/true, err)) return true;
    std::cerr << "cannot write " << path.string() << ": " << err << "\n";
    return false;
}

bool writeBytes(const fs::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream f(path, std::ios::binary);
    if (!bytes.empty()) {
        f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    f.close();
    if (!f) std::cerr << "cannot write " << path.string() << "\n";
    return static_cast<bool>(f);
}

bool readStyle(const std::string& path, Style& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { std::cerr << "cannot open " << path << "\n"; return false; }
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const auto p = parse(bytes);
    if (!p.ok) { std::cerr << path << ": " << p.error << "\n"; return false; }
    for (const auto& n : p.notes) std::cout << path << ": " << n << "\n";
    out = p.style;
    return true;
}

int compareMode(const std::string& ours, const std::string& theirs) {
    Style a, b;
    if (!readStyle(ours, a) || !readStyle(theirs, b)) return 1;
    const auto c = compareStyles(a, b);
    for (const auto& i : c.info) std::cout << "info: " << i << "\n";
    for (const auto& d : c.differences) std::cout << "DIFF: " << d << "\n";
    std::cout << "Round trip: " << (c.differences.empty() ? "EQUAL" : "DIFFERS") << " (" << a.elements.size()
              << " elements checked)\n";
    return c.differences.empty() ? 0 : 2;
}

std::string toLowerAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool isYamahaStyleExtension(const fs::path& p) {
    const std::string ext = toLowerAscii(p.extension().string());
    return ext == ".sty" || ext == ".prs" || ext == ".sst" || ext == ".bcs" || ext == ".pcs" || ext == ".fps";
}

// Reject path traversal and produce a clean, deterministic single-component directory stem.
bool sanitizeBatchStem(const fs::path& relPath, std::string& outStem) {
    for (const auto& part : relPath) {
        if (part == "..") return false;
    }
    fs::path withoutExt = relPath;
    withoutExt.replace_extension("");
    const std::string raw = withoutExt.generic_string();
    std::string clean;
    clean.reserve(raw.size() + 4);
    for (size_t i = 0; i < raw.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c == '/' || c == '\\') {
            clean += "__";
        } else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                   c == '_' || c == '-' || c == '.') {
            clean.push_back(static_cast<char>(c));
        } else {
            clean.push_back('_');
        }
    }
    while (!clean.empty() && (clean.front() == '.' || clean.front() == '_')) clean.erase(clean.begin());
    while (!clean.empty() && clean.back() == '.') clean.pop_back();
    if (clean.empty() || clean == "." || clean == ".." || clean.find("..") != std::string::npos) {
        return false;
    }
    outStem = std::move(clean);
    return true;
}

struct SingleConvertOutcome {
    int exit_code = 0; // 0 = ok, 1 = input/io error, 2 = conversion/validation failure
    ConversionManifest manifest;
    std::string report_text;
    // Populated only when captureValidationData == true (avoids extra copies in batch mode).
    bool has_validation_data = false;
    Style korg_style;
    Report map_report;
    uasf::StyleDefinition source_uasf;
    std::vector<uint8_t> written_mid_bytes;
    std::string written_mid_sha256;
};

struct Phase5CliConfig {
    bool enabled = false;
    intelligence::ArrangementMode mode = intelligence::ArrangementMode::ModeA_Faithful;
    intelligence::TargetPlatformId target = intelligence::TargetPlatformId::KorgPa5X;
    std::set<uint8_t> locked_channels;
    std::optional<fs::path> report_dir;
};

struct CorrectionCliConfig {
    bool enabled = false;
    bool apply_verified = false;
    std::optional<fs::path> output_dir;
};

std::string resolveProposeFixesStem(const fs::path& inputPath, const std::string& explicitStem) {
    if (!explicitStem.empty()) return explicitStem;
    std::string stem;
    if (sanitizeBatchStem(inputPath.filename(), stem)) return stem;
    return "style";
}

// Fail-closed pre-validation of --propose-fixes <dir> before any conversion or output write:
// rejects empty path, regular files / non-directories, and symlinks at the target path OR any
// ancestor component (permitting macOS top-level OS symlinks /var, /tmp, /etc only as non-leaf prefixes).
bool validateAndPrepareProposeFixesDir(const fs::path& rawOutDir, std::string& outError) {
    if (rawOutDir.empty()) {
        outError = "invalid flags: --propose-fixes directory must be non-empty";
        return false;
    }
    const fs::path norm = rawOutDir.lexically_normal();
    if (norm.empty()) {
        outError = "invalid flags: --propose-fixes directory must be non-empty";
        return false;
    }

    fs::path cur;
    std::vector<fs::path> parts;
    for (const auto& part : norm) {
        if (part.empty() || part == ".") continue;
        parts.push_back(part);
    }
    if (parts.empty()) {
        cur = fs::path(".");
        std::error_code ec;
        const auto st = fs::symlink_status(cur, ec);
        if (ec || st.type() != fs::file_type::directory) {
            outError = "refused: --propose-fixes target is not a valid directory";
            return false;
        }
        return true;
    }

    for (size_t i = 0; i < parts.size(); ++i) {
        cur /= parts[i];
        if (cur == cur.root_path()) continue;
        const bool isLeaf = (i + 1u == parts.size());
        std::error_code ec;
        const auto st = fs::symlink_status(cur, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) {
            outError = "cannot inspect --propose-fixes path component: " + ec.message();
            return false;
        }
        if (st.type() == fs::file_type::symlink) {
#ifdef __APPLE__
            const std::string g = cur.generic_string();
            const bool isMacOsSystemRootLink = (!isLeaf && (g == "/var" || g == "/tmp" || g == "/etc"));
            if (isMacOsSystemRootLink) {
                continue;
            }
#endif
            outError = isLeaf
                           ? "refused: --propose-fixes directory must not be a symlink"
                           : "refused: --propose-fixes path contains a symlinked parent component";
            return false;
        }
        if (st.type() == fs::file_type::not_found) {
            std::error_code mkEc;
            fs::create_directory(cur, mkEc);
            if (mkEc) {
                outError = "cannot create --propose-fixes directory: " + mkEc.message();
                return false;
            }
            std::error_code reEc;
            const auto st2 = fs::symlink_status(cur, reEc);
            if (reEc || st2.type() != fs::file_type::directory) {
                outError = "refused: created --propose-fixes path is not a regular directory";
                return false;
            }
        } else if (st.type() != fs::file_type::directory) {
            outError = "refused: --propose-fixes target exists and is not a directory";
            return false;
        }
    }

#ifndef _WIN32
    const int dirFd = ::open(norm.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (dirFd < 0) {
        outError = "refused: --propose-fixes directory failed O_NOFOLLOW verification: " +
                   std::string(std::strerror(errno));
        return false;
    }
    ::close(dirFd);
#endif
    return true;
}

bool validateProposeFixesTargetFiles(
    const fs::path& outDir,
    const fs::path& inputPath,
    const std::string& explicitStem,
    std::string& outError) {
    const std::string stem = resolveProposeFixesStem(inputPath, explicitStem);
    const fs::path jsonPath = outDir / (stem + "_correction_proposals.json");
    const fs::path mdPath = outDir / (stem + "_correction_proposals.md");
    std::error_code ec1, ec2;
    const auto st1 = fs::symlink_status(jsonPath, ec1);
    const auto st2 = fs::symlink_status(mdPath, ec2);
    if ((!ec1 && (st1.type() == fs::file_type::symlink || st1.type() == fs::file_type::directory)) ||
        (!ec2 && (st2.type() == fs::file_type::symlink || st2.type() == fs::file_type::directory))) {
        outError = "refused: --propose-fixes output target is a symlink or directory";
        return false;
    }
    return true;
}

#ifndef _WIN32
bool writeAtomicNoFollowInDir(
    int dirFd,
    const std::string& fileName,
    const std::string& content,
    std::string& outError) {
    struct stat st{};
    if (::fstatat(dirFd, fileName.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (S_ISLNK(st.st_mode) || S_ISDIR(st.st_mode)) {
            outError = "refused: --propose-fixes output target is a symlink or directory";
            return false;
        }
    }

    static std::atomic<uint64_t> seq{0};
    const long pid = static_cast<long>(::getpid());
    std::string tmpName;
    int fd = -1;
    int lastErr = 0;
    for (int attempt = 0; attempt < 64; ++attempt) {
        const uint64_t n = seq.fetch_add(1u, std::memory_order_relaxed);
        tmpName = "." + fileName + ".tmp." + std::to_string(pid) + "." + std::to_string(n);
        fd = ::openat(dirFd, tmpName.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, static_cast<mode_t>(0666));
        if (fd >= 0) break;
        lastErr = errno;
        if (lastErr != EEXIST && lastErr != ELOOP) break;
    }
    if (fd < 0) {
        outError = "cannot create staging file for correction proposal output: " +
                   std::string(std::strerror(lastErr));
        return false;
    }

    size_t written = 0u;
    while (written < content.size()) {
        const ssize_t rc = ::write(fd, content.data() + written, content.size() - written);
        if (rc < 0) {
            if (errno == EINTR) continue;
            const int werr = errno;
            ::close(fd);
            ::unlinkat(dirFd, tmpName.c_str(), 0);
            outError = "cannot write correction proposal output: " + std::string(std::strerror(werr));
            return false;
        }
        written += static_cast<size_t>(rc);
    }
    if (::close(fd) != 0) {
        const int cerr = errno;
        ::unlinkat(dirFd, tmpName.c_str(), 0);
        outError = "cannot close correction proposal output: " + std::string(std::strerror(cerr));
        return false;
    }

    if (::fstatat(dirFd, fileName.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (S_ISLNK(st.st_mode) || S_ISDIR(st.st_mode)) {
            ::unlinkat(dirFd, tmpName.c_str(), 0);
            outError = "refused: --propose-fixes output target became a symlink or directory";
            return false;
        }
    }
    if (::renameat(dirFd, tmpName.c_str(), dirFd, fileName.c_str()) != 0) {
        const int rerr = errno;
        ::unlinkat(dirFd, tmpName.c_str(), 0);
        outError = "cannot publish correction proposal output: " + std::string(std::strerror(rerr));
        return false;
    }
    return true;
}
#endif

bool writeCorrectionProposalOutputs(
    const fs::path& outDir,
    const fs::path& inputPath,
    const CorrectionRunReport& report,
    const std::string& explicitStem,
    std::string& outError) {
    if (!validateAndPrepareProposeFixesDir(outDir, outError)) {
        return false;
    }
    const std::string stem = resolveProposeFixesStem(inputPath, explicitStem);
    const std::string jsonFile = stem + "_correction_proposals.json";
    const std::string mdFile = stem + "_correction_proposals.md";
    const std::string jsonText = toJson(report);
    const std::string mdText = toMarkdown(report);

#ifndef _WIN32
    const fs::path norm = outDir.lexically_normal();
    const int dirFd = ::open(norm.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (dirFd < 0) {
        outError = "refused: --propose-fixes directory failed O_NOFOLLOW open: " +
                   std::string(std::strerror(errno));
        return false;
    }
    const bool okJson = writeAtomicNoFollowInDir(dirFd, jsonFile, jsonText, outError);
    const bool okMd = okJson && writeAtomicNoFollowInDir(dirFd, mdFile, mdText, outError);
    ::close(dirFd);
    return okJson && okMd;
#else
    if (!validateProposeFixesTargetFiles(outDir, inputPath, explicitStem, outError)) {
        return false;
    }
    auto writeAtomicWin = [&](const fs::path& dest, const std::string& text) -> bool {
        fs::path stage;
        if (!ui::studio::conv_detail::writeExclusiveStagingFile(
                dest,
                reinterpret_cast<const uint8_t*>(text.data()),
                text.size(),
                stage,
                outError)) {
            return false;
        }
        std::error_code rec;
        fs::rename(stage, dest, rec);
        if (rec) {
            std::error_code rmEc;
            fs::remove(dest, rmEc);
            rec.clear();
            fs::rename(stage, dest, rec);
        }
        if (rec) {
            std::error_code rmEc;
            fs::remove(stage, rmEc);
            outError = "cannot publish correction proposal output: " + rec.message();
            return false;
        }
        return true;
    };
    return writeAtomicWin(outDir / jsonFile, jsonText) && writeAtomicWin(outDir / mdFile, mdText);
#endif
}

bool parseLockTracksCsv(const std::string& csv, std::set<uint8_t>& out) {
    if (csv.empty()) return false;
    std::stringstream ss(csv);
    std::string tok;
    while (std::getline(ss, tok, ',')) {
        const std::string t = toLowerAscii(tok);
        if (t == "bass" || t == "8") out.insert(kBassCh);
        else if (t == "drum" || t == "9") out.insert(kDrumCh);
        else if (t == "perc" || t == "10") out.insert(kPercCh);
        else if (t == "acc1" || t == "11") out.insert(11);
        else if (t == "acc2" || t == "12") out.insert(12);
        else if (t == "acc3" || t == "13") out.insert(13);
        else if (t == "acc4" || t == "14") out.insert(14);
        else if (t == "acc5" || t == "15") out.insert(15);
        else return false;
    }
    return !out.empty();
}

SingleConvertOutcome convertOneStyle(
    const fs::path& inputPath,
    const MapOptions& baseOpt,
    const ConversionOptionsRecord& optRecord,
    const std::optional<fs::path>& directOutputMid,
    const std::optional<fs::path>& outBundleDir,
    const std::optional<fs::path>& reportPath,
    const std::optional<fs::path>& templatePath,
    const std::optional<fs::path>& dumpSoundMapPath,
    const std::optional<fs::path>& styleEditSheetPath,
    const std::optional<fs::path>& manifestPath,
    const std::optional<fs::path>& unresolvedReportPath,
    bool quietStdout,
    bool applyEnhanceRecommended = false,
    bool captureValidationData = false,
    const Phase5CliConfig* p5Cfg = nullptr,
    const std::optional<fs::path>& fidelityLedgerPath = std::nullopt,
    bool allowOverwriteOutput = false,
    const CorrectionCliConfig* corrCfg = nullptr,
    const std::string& corrStem = {}) {
    SingleConvertOutcome outcome{};
    const std::string baseStyleName = inputPath.filename().string();

    // Fail-closed pre-validation of --propose-fixes directory & target files BEFORE any conversion or output write.
    if (corrCfg != nullptr && corrCfg->enabled && corrCfg->output_dir.has_value()) {
        std::string corrErr;
        if (!validateAndPrepareProposeFixesDir(*corrCfg->output_dir, corrErr) ||
            !validateProposeFixesTargetFiles(*corrCfg->output_dir, inputPath, corrStem, corrErr)) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = corrErr;
            if (!quietStdout) std::cerr << outcome.manifest.error << "\n";
            return outcome;
        }
    }

    // Legacy --output goes through the same fail-closed checks as Standard Export.
    if (directOutputMid.has_value()) {
        std::error_code oec;
        std::string why;
        if (ui::studio::conv_detail::hasStgExtension(*directOutputMid))
            why = "anti-disguise guard forbids writing raw SMF/MIDI bytes to a .stg path (" + directOutputMid->string() +
                  "); use --format stg / --native-stg";
        else if (ui::studio::conv_detail::samePath(inputPath, *directOutputMid))
            why = "--output must not be the source file: " + directOutputMid->string();
        else if (!allowOverwriteOutput && fs::exists(*directOutputMid, oec))
            why = "refused to overwrite existing " + directOutputMid->string() + " (pass --overwrite to replace it)";
        if (!why.empty()) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = why;
            if (!quietStdout) std::cerr << "refused: " << why << "\n";
            return outcome;
        }
    }

    uint64_t inputSize = 0;
    const std::string inputSha = manifest_detail::sha256FileHex(inputPath, inputSize);
    outcome.manifest.input_filename = baseStyleName;
    outcome.manifest.input_size_bytes = inputSize;
    outcome.manifest.input_sha256 = inputSha;
    outcome.manifest.options = optRecord;

    importers::sff1::Sff1Reader reader;
    const auto parsed = reader.parseFile(inputPath.string());
    if (!parsed.success) {
        outcome.exit_code = 1;
        outcome.manifest.ok = false;
        outcome.manifest.error = "import failed: " + parsed.error;
        outcome.manifest.reader_warnings = parsed.warnings;
        outcome.manifest.xg_sysex_malformed = parsed.xg_sysex.malformed_count;
        if (!quietStdout) std::cerr << outcome.manifest.error << "\n";
        return outcome;
    }

    importers::sff1::Sff1ToUasfMapper toUasf;
    const auto canon = toUasf.map(parsed);
    if (!canon.success) {
        outcome.exit_code = 1;
        outcome.manifest.ok = false;
        outcome.manifest.error = "import failed: " + canon.error;
        outcome.manifest.reader_warnings = parsed.warnings;
        outcome.manifest.xg_sysex_malformed = parsed.xg_sysex.malformed_count;
        if (!quietStdout) std::cerr << outcome.manifest.error << "\n";
        return outcome;
    }

    MapOptions opt = baseOpt;
    opt.route = routeFromCasm(parsed);
    if (opt.enable_bake_rubato || opt.auto_bake_intro_ending_rubato) {
        opt.section_tempos = sectionTemposFromSff1(parsed);
    }
    const bool needSoundmapDump = dumpSoundMapPath.has_value() || outBundleDir.has_value();
    const bool needEditSheet = styleEditSheetPath.has_value() || outBundleDir.has_value();
    if (needSoundmapDump) {
        opt.capture_soundmap_dump = true;
        opt.soundmap_style_name = baseStyleName;
    }
    if (needEditSheet) {
        opt.capture_style_edit_sheet = true;
        if (opt.soundmap_style_name.empty()) opt.soundmap_style_name = baseStyleName;
    }

    const auto mapped = mapToKorg(canon.style, opt);
    if (!mapped.ok) {
        outcome.exit_code = 2;
        outcome.manifest.ok = false;
        outcome.manifest.error = "conversion failed: " + mapped.error;
        outcome.manifest.reader_warnings = parsed.warnings;
        outcome.manifest.xg_sysex_malformed = parsed.xg_sysex.malformed_count;
        if (!quietStdout) std::cerr << outcome.manifest.error << "\n";
        return outcome;
    }

    // Opt-in Mode B enhancement is invoked ONLY when explicitly requested (`--enhance recommended`).
    // When applyEnhanceRecommended == false (default Mode A), style_enhancer.h is never called,
    // guaranteeing bit-for-bit identical bytes to Mode A.
    const Style* styleToWrite = &mapped.style;
    std::string genreEvidenceLabel = "Unspecified";
    std::optional<quality::EnhanceResult> enhancedResult;
    if (applyEnhanceRecommended) {
        auto enhOpt = quality::EnhanceOptions::recommended();
        {   // P7-M5: Mode B is genre-gated; an abstained genre must stay abstained.
            intelligence::SemanticAnalyzeOptions semOptB{};
            const auto semB = intelligence::analyzeMusicalSemantics(canon.style, &mapped.style, &mapped.report, semOptB);
            enhOpt.genre_evidence = intelligence::genreEvidenceFrom(semB);
        }
        genreEvidenceLabel = quality::genreEvidenceName(enhOpt.genre_evidence);
        enhancedResult = quality::enhanceStyle(mapped.style, enhOpt, &mapped.report, &canon.style);
        if (!enhancedResult->ok) {
            outcome.exit_code = 2;
            outcome.manifest.ok = false;
            outcome.manifest.error = "enhancement failed (rolled back): " + enhancedResult->error;
            if (!quietStdout) std::cerr << outcome.manifest.error << "\n";
            return outcome;
        }
        styleToWrite = &enhancedResult->style;
    }

    // Opt-in Phase 5 Musical Intelligence pipeline (strictly default OFF -> 0 change when p5Cfg == nullptr or !enabled!).
    std::optional<intelligence::ReorchestrateResult> p5Reorch;
    std::optional<intelligence::QualityIntelligenceReport> p5QiReport;
    std::optional<intelligence::SemanticArrangementAnalysis> p5Semantics;
    std::optional<intelligence::ContextSoundMatchResult> p5ContextSounds;
    std::optional<intelligence::CandidateGateDecision> p5GateDecision;
    std::string p5TargetKey;
    std::string p5TargetExportNotice;
    std::string p5EffectiveModeLabel;
    std::string p5GateDecisionLabel;
    if (p5Cfg != nullptr && p5Cfg->enabled) {
        const auto& targetProf = intelligence::targetCapabilityProfile(p5Cfg->target);
        p5TargetKey = targetProf.key;
        if (p5Cfg->target != intelligence::TargetPlatformId::KorgPa5X) {
            p5TargetExportNotice =
                "TARGET_CAPABILITY_PLAN_ONLY — PA5X_SMF0_FORMAT_EXPORTED: Capability profile evaluated for " +
                targetProf.display_name +
                "; exported SMF0 remains Korg Pa5X marker format (non-Pa5X native exporters not implemented).";
        }
        intelligence::SemanticAnalyzeOptions semOpt{};
        semOpt.target_platform = p5Cfg->target;
        p5Semantics = intelligence::analyzeMusicalSemantics(canon.style, &mapped.style, &mapped.report, semOpt);
        genreEvidenceLabel = quality::genreEvidenceName(intelligence::genreEvidenceFrom(*p5Semantics));

        intelligence::ContextSoundMatchOptions csmOpt{};
        csmOpt.target_platform = p5Cfg->target;
        csmOpt.enabled = false; // Advisory only in CLI; verified soundmap/Stage-5 mapping untouched
        p5ContextSounds = intelligence::matchSoundsInContext(
            *p5Semantics, targetProf, opt.sounds, opt.target_sound_catalog, csmOpt);

        intelligence::ReorchestrateOptions roOpt{};
        roOpt.mode = p5Cfg->mode;
        roOpt.target_platform = p5Cfg->target;
        roOpt.locked_channels = p5Cfg->locked_channels;
        roOpt.context_sounds = &(*p5ContextSounds);
        p5Reorch = intelligence::reorchestrateForTarget(
            mapped.style, mapped.report, *p5Semantics, targetProf, roOpt);

        // P1-1: Pass context_sounds for L3 sound resolution ONLY when auto_select_enabled == true;
        // when advisory-only (enabled=false), evaluate Layer 3 against deterministic Stage-5 report.tracks!
        const intelligence::ContextSoundMatchResult* qiContextSounds =
            p5ContextSounds->auto_select_enabled ? &(*p5ContextSounds) : nullptr;
        if (p5Cfg->mode == intelligence::ArrangementMode::ModeA_Faithful ||
            p5Cfg->mode == intelligence::ArrangementMode::Mode0_Reference) {
            p5QiReport = intelligence::evaluateQualityIntelligence(
                mapped.style, mapped.report, targetProf, p5Cfg->mode,
                &mapped.style, p5Cfg->locked_channels, nullptr, qiContextSounds, &(*p5Semantics));
            p5EffectiveModeLabel = intelligence::arrangementModeName(p5Cfg->mode);
            p5GateDecisionLabel = (p5Cfg->mode == intelligence::ArrangementMode::Mode0_Reference)
                                      ? "BASELINE_MODE_0_REFERENCE"
                                      : "BASELINE_MODE_A";
        } else {
            p5GateDecision = intelligence::evaluateCandidateAcceptance(
                mapped.style, mapped.report, *p5Reorch, targetProf, {}, nullptr,
                p5Cfg->locked_channels, qiContextSounds, &(*p5Semantics));
            if (p5GateDecision->accepted) {
                styleToWrite = &p5Reorch->style;
                p5QiReport = p5GateDecision->candidate_report;
                p5EffectiveModeLabel = intelligence::arrangementModeName(p5Reorch->effective_mode);
                p5GateDecisionLabel = "ACCEPTED";
            } else {
                // Fail-closed AI-Rejection Gate: fall back strictly to untouched Mode A!
                styleToWrite = &mapped.style;
                p5QiReport = p5GateDecision->baseline_report;
                p5EffectiveModeLabel = intelligence::arrangementModeName(intelligence::ArrangementMode::ModeA_Faithful);
                p5GateDecisionLabel = "REJECTED_FALLBACK_TO_MODE_A";
            }
        }
    }

    // Opt-in Verifiable Auto-Correction Proposal Engine (default OFF -> 0-byte change when disabled!).
    std::optional<Style> verifiedCorrectedStyle;
    std::optional<CorrectionRunReport> correctionReport;
    if (corrCfg != nullptr && corrCfg->enabled) {
        CorrectionAnalysisContext corrCtx{};
        corrCtx.source = &canon.style;
        corrCtx.baseline = styleToWrite;
        corrCtx.map_report = &mapped.report;
        corrCtx.style_name = baseStyleName;
        corrCtx.requested_mode = (p5Cfg != nullptr && p5Cfg->enabled)
                                     ? std::string(intelligence::arrangementModeName(p5Cfg->mode))
                                     : (opt.reference_mode ? "reference" : "faithful");
        corrCtx.effective_mode = opt.reference_mode ? "reference" : "faithful";
        corrCtx.genre_evidence = genreEvidenceLabel;
        corrCtx.break_withheld_by_policy = (opt.break_policy == BreakPolicy::Withhold);
        corrCtx.sound_matching_disabled = !opt.enable_sound_matching;
        if (p5Cfg != nullptr && p5Cfg->enabled) {
            corrCtx.locked_channels = p5Cfg->locked_channels;
        }
        const auto proposals = proposeCorrections(corrCtx);
        CorrectionEvalOptions evalOpt{};
        evalOpt.dry_run = !corrCfg->apply_verified;
        const auto corrRes = evaluateAndApplyProposals(corrCtx, proposals, evalOpt);
        if (!corrRes.ok) {
            outcome.exit_code = 2;
            outcome.manifest.ok = false;
            outcome.manifest.error = "correction proposal evaluation failed: " + corrRes.error;
            if (!quietStdout) std::cerr << outcome.manifest.error << "\n";
            return outcome;
        }
        correctionReport = corrRes.report;
        if (corrCfg->apply_verified && corrRes.report.applied) {
            verifiedCorrectedStyle = corrRes.final_style;
            styleToWrite = &(*verifiedCorrectedStyle);
        }
    }

    // Write -> re-parse with the independent reader -> validate BEFORE writing any output files.
    const auto written = write(*styleToWrite);
    if (!written.ok) {
        outcome.exit_code = 2;
        outcome.manifest.ok = false;
        outcome.manifest.error = "write failed: " + written.error;
        if (!quietStdout) std::cerr << outcome.manifest.error << "\n";
        return outcome;
    }
    const auto back = parse(written.bytes);
    const std::vector<std::string> errs = back.ok ? validate(back.style) : std::vector<std::string>{back.error};

    auto ledgerToWrite = mapped.report.fidelity_ledger;
    ledgerToWrite.style_name = baseStyleName;
    if (p5GateDecision.has_value() && p5GateDecision->accepted && p5Reorch.has_value()) {
        const std::string effMode =
            (p5Reorch->effective_mode == intelligence::ArrangementMode::ModeC_CreativeEnhancement)
                ? "enhance"
                : "adapt";
        quality::reconcileLedgerForReorchestratedStyle(ledgerToWrite, mapped.style, *styleToWrite, effMode);
    } else if (styleToWrite != &mapped.style) {
        quality::reconcileLedgerForReorchestratedStyle(
            ledgerToWrite, mapped.style, *styleToWrite, ledgerToWrite.conversion_mode);
    }
    const std::string fidelityLedgerJson = quality::formatFidelityLedgerJson(ledgerToWrite);

    // ── P7-M7/M8: independent validator on the written bytes + independent acceptance gate ──
    const bool modeBAccepted = styleToWrite != &mapped.style;
    std::string effModeTok = opt.reference_mode ? "reference" : "faithful";
    if (p5Cfg != nullptr && p5Cfg->enabled) {
        if (p5EffectiveModeLabel.find("Mode0") == 0) effModeTok = "reference";
        else if (p5EffectiveModeLabel.find("ModeB") == 0) effModeTok = "adapt";
        else if (p5EffectiveModeLabel.find("ModeC") == 0) effModeTok = "enhance";
        else effModeTok = "faithful";
    } else if (applyEnhanceRecommended) {
        effModeTok = "enhance";
    }
    quality::Phase7BundleInputs bIn;
    Report gateReport = mapped.report;
    gateReport.fidelity_ledger = ledgerToWrite;
    bIn.gate.source = &canon.style;
    // CCR-05 R3 P2-2: Pass the post-serialization parsed `back.style` so any serialization
    // pitch/event drift is caught by the acceptance gate's output cross-check!
    bIn.gate.final_style = back.ok ? &back.style : styleToWrite;
    bIn.gate.report = &gateReport;
    bIn.gate.requested_mode = (p5Cfg != nullptr && p5Cfg->enabled) ? std::string(intelligence::arrangementModeName(p5Cfg->mode)) : effModeTok;
    bIn.gate.effective_mode = effModeTok;
    bIn.gate.genre_evidence = genreEvidenceLabel;
    bIn.gate.break_withheld_by_policy = opt.break_policy == BreakPolicy::Withhold;
    bIn.gate.sound_matching_disabled = !opt.enable_sound_matching;
    if (enhancedResult.has_value()) for (const auto& a : enhancedResult->actions) bIn.gate.mode_b_rule_ids.push_back(a.rule_id);
    if (p5GateDecision.has_value() && p5GateDecision->accepted && p5Reorch.has_value())
        for (const auto& a : p5Reorch->plan_actions) bIn.gate.mode_b_rule_ids.push_back(a.action_id + "/" + a.domain);
    bIn.baseline = &mapped.style;
    bIn.smf_bytes = &written.bytes;
    bIn.gate_decision = p5GateDecisionLabel.empty() ? (modeBAccepted ? "ENHANCE_RECOMMENDED" : "BASELINE") : p5GateDecisionLabel;
    bIn.style_name = baseStyleName;
    const auto p7 = quality::buildPhase7Bundle(bIn);
    const std::string editSheetFinal = quality::stampTierStatus(
        mapped.report.style_edit_sheet_md + p7.edit_sheet_addendum, p7, bIn.smf_bytes != nullptr);
    const std::string soundmapFinalSuffix = p7.soundmap_addendum;

    std::string report = "Input: " + baseStyleName + "\nTarget: Korg Pa5X Style SMF separated by markers (format 0)\n" +
                         formatReport(mapped.report, mapped.style);
    if (!p5TargetExportNotice.empty()) {
        report += "\nNotice: " + p5TargetExportNotice + "\n";
    }
    if (p5Cfg != nullptr && p5Cfg->enabled) {
        report += "\nPhase 5 Intelligence:\n";
        report += "  requested_mode: " + std::string(intelligence::arrangementModeName(p5Cfg->mode)) + "\n";
        report += "  effective_mode: " + p5EffectiveModeLabel + "\n";
        report += "  target_profile: " + p5TargetKey + "\n";
        report += "  gate_decision:  " + p5GateDecisionLabel + "\n";
    }
    if (!parsed.warnings.empty() || parsed.xg_sysex.malformed_count > 0 || !parsed.detected_metadata_chunks.empty()) {
        report += "\nImporter diagnostics (Sff1Reader):\n";
        if (parsed.xg_sysex.malformed_count > 0) {
            report += "  malformed XG/MIDI SysEx count: " + std::to_string(parsed.xg_sysex.malformed_count) + "\n";
        }
        if (!parsed.detected_metadata_chunks.empty()) {
            report += "  metadata chunks (read-only):";
            for (const auto& cid : parsed.detected_metadata_chunks) report += " " + cid;
            report += "\n";
        }
        for (const auto& w : parsed.warnings) report += "  " + w + "\n";
    }
    report += "\nValidator: " +
              (errs.empty() ? "PASS (" + std::to_string(back.style.elements.size()) + " elements)" : "FAIL") + "\n";
    for (const auto& e : errs) report += "  " + e + "\n";
    report += "\n" + p7.gate_md + "\n" + p7.smf_md;
    outcome.report_text = report;

    if (!quietStdout) std::cout << report;

    // Legacy behavior: write standalone sidecars requested prior to validation failure check only when no bundle.
    if (templatePath.has_value() && !writeText(*templatePath, soundMapTemplate(mapped.report, baseStyleName))) {
        outcome.exit_code = 1;
        outcome.manifest.ok = false;
        outcome.manifest.error = "failed to write sound template";
        return outcome;
    }
    if (dumpSoundMapPath.has_value() && !writeText(*dumpSoundMapPath, mapped.report.soundmap_dump + soundmapFinalSuffix)) {
        outcome.exit_code = 1;
        outcome.manifest.ok = false;
        outcome.manifest.error = "failed to write soundmap dump";
        return outcome;
    }
    if (styleEditSheetPath.has_value() && !writeText(*styleEditSheetPath, editSheetFinal)) {
        outcome.exit_code = 1;
        outcome.manifest.ok = false;
        outcome.manifest.error = "failed to write style edit sheet";
        return outcome;
    }
    if (reportPath.has_value() && !writeText(*reportPath, report)) {
        outcome.exit_code = 1;
        outcome.manifest.ok = false;
        outcome.manifest.error = "failed to write report";
        return outcome;
    }

    if (!errs.empty()) {
        outcome.exit_code = 2;
        outcome.manifest.ok = false;
        outcome.manifest.error = "SMF validation failed: " + errs.front();
        return outcome;
    }
    // Fail closed: a Phase 7 REJECTED candidate is never published and never exits 0.
    if (p7.smf.verdict == "FAIL" || p7.gate.verdict == "REJECT") {
        outcome.exit_code = 2;
        outcome.manifest.ok = false;
        outcome.manifest.error = "Rejected (never published): validator " + p7.smf.verdict + ", gate " + p7.gate.verdict;
        for (const auto& rr : p7.gate.reject_reasons) outcome.manifest.error += "; " + rr;
        if (!quietStdout) std::cerr << outcome.manifest.error << "\n";
        return outcome;
    }

    std::vector<ArtifactEntry> artifacts;
    auto recordMemArtifact = [&](const std::string& role, const std::string& rel, const uint8_t* data, size_t sz) {
        artifacts.push_back({role, rel, static_cast<uint64_t>(sz), manifest_detail::sha256Hex(data, sz)});
    };
    auto recordTextArtifact = [&](const std::string& role, const std::string& rel, const std::string& text) {
        artifacts.push_back({role, rel, static_cast<uint64_t>(text.size()), manifest_detail::sha256Hex(text)});
    };

    if (directOutputMid.has_value()) {
        std::string pubErr;
        if (!ui::studio::conv_detail::publishSmfFileAtomic(*directOutputMid, written.bytes, allowOverwriteOutput, pubErr)) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = "cannot write " + directOutputMid->string() + ": " + pubErr;
            if (!quietStdout) std::cerr << outcome.manifest.error << "\n";
            return outcome;
        }
        if (!quietStdout) {
            std::cout << "Wrote " << directOutputMid->string() << " (" << written.bytes.size() << " bytes)\n";
        }
        if (!outBundleDir.has_value()) {
            recordMemArtifact("smf", directOutputMid->filename().string(), written.bytes.data(), written.bytes.size());
        }
    }

    // Build preliminary manifest (before final artifact list) to generate unresolved_sounds.md.
    ConversionManifest prelim = buildConversionManifest(
        baseStyleName, inputSize, inputSha, optRecord, mapped.report, mapped.style,
        parsed.warnings, parsed.xg_sysex.malformed_count, {});
    const std::string unresolvedMd = formatUnresolvedSoundsMd(prelim);


    if (outBundleDir.has_value()) {
        std::error_code ec;
        if (fs::exists(*outBundleDir, ec) && !fs::is_directory(*outBundleDir, ec)) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = "bundle target exists and is not a directory: " + outBundleDir->string();
            if (!quietStdout) std::cerr << outcome.manifest.error << "\n";
            return outcome;
        }
        fs::create_directories(*outBundleDir, ec);
        if (ec) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = "cannot create bundle directory " + outBundleDir->string() + ": " + ec.message();
            if (!quietStdout) std::cerr << outcome.manifest.error << "\n";
            return outcome;
        }

        const fs::path midPath = *outBundleDir / "converted.mid";
        if (!writeBundleMid(midPath, written.bytes)) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = "cannot write bundle converted.mid";
            return outcome;
        }
        recordMemArtifact("smf", "converted.mid", written.bytes.data(), written.bytes.size());

        uasf::UasfSerializer uasfSerializer;
        const auto uasfSer = uasfSerializer.serialize(canon.style);
        if (uasfSer.success) {
            const fs::path uasfPath = *outBundleDir / "style.uasf";
            if (!writeBytes(uasfPath, uasfSer.data)) {
                outcome.exit_code = 1;
                outcome.manifest.ok = false;
                outcome.manifest.error = "cannot write bundle style.uasf";
                return outcome;
            }
            recordMemArtifact("uasf", "style.uasf", uasfSer.data.data(), uasfSer.data.size());
        }

        const std::string soundmapText = mapped.report.soundmap_dump.empty()
                                             ? soundMapTemplate(mapped.report, baseStyleName)
                                             : mapped.report.soundmap_dump;
        const std::string soundmapOut = soundmapText + soundmapFinalSuffix;
        if (!writeText(*outBundleDir / "soundmap.txt", soundmapOut)) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = "cannot write bundle soundmap.txt";
            return outcome;
        }
        recordTextArtifact("soundmap", "soundmap.txt", soundmapOut);
        if (!writeText(*outBundleDir / "pa5x_smf_validation.json", p7.smf_json) ||
            !writeText(*outBundleDir / "acceptance_report.json", p7.gate_json)) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = "cannot write phase7 gate/validator reports";
            return outcome;
        }
        recordTextArtifact("pa5x_smf_validation", "pa5x_smf_validation.json", p7.smf_json);
        recordTextArtifact("independent_acceptance", "acceptance_report.json", p7.gate_json);

        if (!writeText(*outBundleDir / "style_edit_sheet.md", editSheetFinal)) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = "cannot write bundle style_edit_sheet.md";
            return outcome;
        }
        recordTextArtifact("style_edit_sheet", "style_edit_sheet.md", editSheetFinal);

        if (!writeText(*outBundleDir / "report.md", report)) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = "cannot write bundle report.md";
            return outcome;
        }
        recordTextArtifact("report", "report.md", report);

        if (!writeText(*outBundleDir / "unresolved_sounds.md", unresolvedMd)) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = "cannot write bundle unresolved_sounds.md";
            return outcome;
        }
        recordTextArtifact("unresolved_sounds", "unresolved_sounds.md", unresolvedMd);

        if (!writeText(*outBundleDir / "fidelity_ledger.json", fidelityLedgerJson)) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = "cannot write bundle fidelity_ledger.json";
            return outcome;
        }
        recordTextArtifact("fidelity_ledger", "fidelity_ledger.json", fidelityLedgerJson);

        if (enhancedResult.has_value()) {
            const std::string enhJson = quality::formatEnhancementAuditJson(*enhancedResult);
            const std::string enhMd = quality::formatEnhancementAuditMarkdown(*enhancedResult);
            if (!writeText(*outBundleDir / "enhancement_actions.json", enhJson) ||
                !writeText(*outBundleDir / "enhancement_actions.md", enhMd)) {
                outcome.exit_code = 1;
                outcome.manifest.ok = false;
                outcome.manifest.error = "cannot write bundle enhancement_actions";
                return outcome;
            }
            recordTextArtifact("enhancement_actions_json", "enhancement_actions.json", enhJson);
            recordTextArtifact("enhancement_actions_md", "enhancement_actions.md", enhMd);
        }

        // GAP-P6-03/06: When Phase 5 is enabled in --out-bundle mode, persist and hash P5 intelligence artifacts.
        if (p5Cfg != nullptr && p5Cfg->enabled &&
            p5Semantics.has_value() && p5ContextSounds.has_value() && p5Reorch.has_value() && p5QiReport.has_value()) {
            const fs::path p5Sub = *outBundleDir / "p5_intelligence";
            std::error_code p5ec;
            fs::create_directories(p5Sub, p5ec);
            if (p5ec) {
                outcome.exit_code = 1;
                outcome.manifest.ok = false;
                outcome.manifest.error = "cannot create bundle p5_intelligence directory: " + p5ec.message();
                return outcome;
            }
            const std::string semJson = intelligence::formatSemanticAnalysisJson(*p5Semantics);
            const std::string semMd   = intelligence::formatSemanticAnalysisMd(*p5Semantics);
            const std::string csmJson = intelligence::formatContextSoundMatchJson(*p5ContextSounds);
            const std::string csmMd   = intelligence::formatContextSoundMatchMd(*p5ContextSounds);
            const std::string roJson  = intelligence::formatReorchestrationAuditJson(*p5Reorch);
            const std::string qiJson  = intelligence::formatQualityIntelligenceJson(*p5QiReport);
            const std::string qiMd    = intelligence::formatQualityIntelligenceMd(*p5QiReport);
            if (!writeText(p5Sub / "semantic_analysis.json", semJson) ||
                !writeText(p5Sub / "semantic_analysis.md", semMd) ||
                !writeText(p5Sub / "context_sound_match.json", csmJson) ||
                !writeText(p5Sub / "context_sound_match.md", csmMd) ||
                !writeText(p5Sub / "reorchestration_audit.json", roJson) ||
                !writeText(p5Sub / "quality_intelligence.json", qiJson) ||
                !writeText(p5Sub / "quality_intelligence.md", qiMd)) {
                outcome.exit_code = 1;
                outcome.manifest.ok = false;
                outcome.manifest.error = "cannot write bundle p5_intelligence reports";
                return outcome;
            }
            recordTextArtifact("p5_semantic_json", "p5_intelligence/semantic_analysis.json", semJson);
            recordTextArtifact("p5_semantic_md", "p5_intelligence/semantic_analysis.md", semMd);
            recordTextArtifact("p5_context_sound_json", "p5_intelligence/context_sound_match.json", csmJson);
            recordTextArtifact("p5_context_sound_md", "p5_intelligence/context_sound_match.md", csmMd);
            recordTextArtifact("p5_reorchestration_json", "p5_intelligence/reorchestration_audit.json", roJson);
            recordTextArtifact("p5_quality_intelligence_json", "p5_intelligence/quality_intelligence.json", qiJson);
            recordTextArtifact("p5_quality_intelligence_md", "p5_intelligence/quality_intelligence.md", qiMd);
            if (p5GateDecision.has_value()) {
                std::ostringstream gs;
                gs << "# Phase 5 Candidate Gate Summary\n\n";
                gs << "- **Requested Mode:** `" << intelligence::arrangementModeName(p5Cfg->mode) << "`\n";
                gs << "- **Effective Mode:** `" << p5EffectiveModeLabel << "`\n";
                gs << "- **Target Profile:** `" << p5TargetKey << "`\n";
                if (!p5TargetExportNotice.empty()) {
                    gs << "- **Target Export Notice:** `" << p5TargetExportNotice << "`\n";
                }
                gs << "- **Gate Decision:** `" << p5GateDecisionLabel << "`\n";
                gs << "- **Layer 2 Musical Delta:** `" << fmtSigned2(p5GateDecision->musical_delta) << "`\n";
                gs << "- **Layer 3 Target Delta:** `" << fmtSigned2(p5GateDecision->target_delta) << "`\n";
                gs << "- **Identity Preservation:** `" << fmtUnsigned2(p5GateDecision->identity_preservation_score) << "`\n";
                gs << "- **Epistemic Lock:** `hardwareVerified: false` | `l3Status: NOT_TESTED` | `Layer 4: NOT_TESTED`\n";
                for (const auto& r : p5GateDecision->rejection_reasons) {
                    gs << "- **Rejection Reason:** " << r << "\n";
                }
                const std::string gateMd = gs.str();
                if (!writeText(p5Sub / "candidate_gate_summary.md", gateMd)) {
                    outcome.exit_code = 1;
                    outcome.manifest.ok = false;
                    outcome.manifest.error = "cannot write bundle candidate_gate_summary.md";
                    return outcome;
                }
                recordTextArtifact("p5_candidate_gate_md", "p5_intelligence/candidate_gate_summary.md", gateMd);
            }
        }
    } else {
        if (dumpSoundMapPath.has_value()) {
            recordTextArtifact("soundmap", dumpSoundMapPath->filename().string(), mapped.report.soundmap_dump);
        }
        if (styleEditSheetPath.has_value()) {
            recordTextArtifact("style_edit_sheet", styleEditSheetPath->filename().string(), editSheetFinal);
        }
        if (reportPath.has_value()) {
            recordTextArtifact("report", reportPath->filename().string(), report);
        }
        if (unresolvedReportPath.has_value()) {
            recordTextArtifact("unresolved_sounds", unresolvedReportPath->filename().string(), unresolvedMd);
        }
    }

    if (unresolvedReportPath.has_value() && !writeText(*unresolvedReportPath, unresolvedMd)) {
        outcome.exit_code = 1;
        outcome.manifest.ok = false;
        outcome.manifest.error = "cannot write unresolved report";
        return outcome;
    }
    if (fidelityLedgerPath.has_value() && !writeText(*fidelityLedgerPath, fidelityLedgerJson)) {
        outcome.exit_code = 1;
        outcome.manifest.ok = false;
        outcome.manifest.error = "cannot write fidelity ledger";
        return outcome;
    }

    outcome.manifest = buildConversionManifest(
        baseStyleName, inputSize, inputSha, optRecord, mapped.report, *styleToWrite,
        parsed.warnings, parsed.xg_sysex.malformed_count, artifacts);

    outcome.manifest.accepted_mode = effModeTok;
    outcome.manifest.uasf_scope = "parsed-source-ir (mode-independent; converted.mid is the accepted style)";

    // GAP-P6-03 & GAP-P6-06: Stamp additive Phase 5 provenance into manifest.json when P5 is active
    // (leaves non-P5 manifests 100% byte-identical to Frozen Q1 / legacy baselines!).
    if (p5Cfg != nullptr && p5Cfg->enabled) {
        outcome.manifest.p5_enabled = true;
        outcome.manifest.p5_requested_mode = intelligence::arrangementModeName(p5Cfg->mode);
        outcome.manifest.p5_effective_mode = p5EffectiveModeLabel;
        outcome.manifest.p5_target_platform = p5TargetKey;
        outcome.manifest.p5_target_export_notice = p5TargetExportNotice;
        outcome.manifest.p5_gate_decision = p5GateDecisionLabel;
        for (uint8_t ch : p5Cfg->locked_channels) {
            const char* tk = soundMapKey(ch);
            outcome.manifest.p5_locked_tracks.push_back(tk ? std::string(tk) : ("ch" + std::to_string(ch)));
        }
        if (!p5TargetExportNotice.empty()) {
            outcome.manifest.output_format = "TARGET_CAPABILITY_PLAN_ONLY — PA5X_SMF0_FORMAT_EXPORTED";
        }
    }

    const std::string manifestJson = formatConversionManifestJson(outcome.manifest);
    if (outBundleDir.has_value()) {
        if (!writeText(*outBundleDir / "manifest.json", manifestJson)) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = "cannot write bundle manifest.json";
            return outcome;
        }
        {   // authoritative KSV-020: validate against the sidecars as actually written
            std::string sheetBack, manBack;
            if (!readTextFile(*outBundleDir / "style_edit_sheet.md", sheetBack) || !readTextFile(*outBundleDir / "manifest.json", manBack)) {
                outcome.exit_code = 1;
                outcome.manifest.ok = false;
                outcome.manifest.error = "cannot read back bundle sidecars";
                return outcome;
            }
            const std::string parity = quality::validateWrittenSidecars(written.bytes, sheetBack, manBack);
            if (!parity.empty()) {
                outcome.exit_code = 2;
                outcome.manifest.ok = false;
                outcome.manifest.error = parity;
                if (!quietStdout) std::cerr << parity << "\n";
                return outcome;
            }
        }
        if (!quietStdout) {
            std::cout << "Wrote bundle " << outBundleDir->string() << " (" << artifacts.size()
                      << " hashed artifacts + manifest.json)\n";
        }
    }
    if (manifestPath.has_value() && !writeText(*manifestPath, manifestJson)) {
        outcome.exit_code = 1;
        outcome.manifest.ok = false;
        outcome.manifest.error = "cannot write manifest";
        return outcome;
    }

    if (p5Cfg != nullptr && p5Cfg->enabled && p5Cfg->report_dir.has_value() &&
        p5Semantics.has_value() && p5ContextSounds.has_value() && p5Reorch.has_value() && p5QiReport.has_value()) {
        std::error_code p5ec;
        const fs::path p5Dir = *p5Cfg->report_dir;
        if (fs::exists(p5Dir, p5ec) && !fs::is_directory(p5Dir, p5ec)) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = "p5 intelligence report target exists and is not a directory: " + p5Dir.string();
            return outcome;
        }
        fs::create_directories(p5Dir, p5ec);
        if (p5ec) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = "cannot create p5 intelligence report directory: " + p5ec.message();
            return outcome;
        }
        if (!writeText(p5Dir / "semantic_analysis.json", intelligence::formatSemanticAnalysisJson(*p5Semantics)) ||
            !writeText(p5Dir / "semantic_analysis.md", intelligence::formatSemanticAnalysisMd(*p5Semantics)) ||
            !writeText(p5Dir / "context_sound_match.json", intelligence::formatContextSoundMatchJson(*p5ContextSounds)) ||
            !writeText(p5Dir / "context_sound_match.md", intelligence::formatContextSoundMatchMd(*p5ContextSounds)) ||
            !writeText(p5Dir / "reorchestration_audit.json", intelligence::formatReorchestrationAuditJson(*p5Reorch)) ||
            !writeText(p5Dir / "quality_intelligence.json", intelligence::formatQualityIntelligenceJson(*p5QiReport)) ||
            !writeText(p5Dir / "quality_intelligence.md", intelligence::formatQualityIntelligenceMd(*p5QiReport))) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = "cannot write p5 intelligence reports";
            return outcome;
        }
        if (p5GateDecision.has_value()) {
            std::ostringstream gs;
            gs << "# Phase 5 Candidate Gate Summary\n\n";
            gs << "- **Requested Mode:** `" << intelligence::arrangementModeName(p5Cfg->mode) << "`\n";
            gs << "- **Effective Mode:** `" << p5EffectiveModeLabel << "`\n";
            gs << "- **Target Profile:** `" << p5TargetKey << "`\n";
            if (!p5TargetExportNotice.empty()) {
                gs << "- **Target Export Notice:** `" << p5TargetExportNotice << "`\n";
            }
            gs << "- **Gate Decision:** `" << p5GateDecisionLabel << "`\n";
            gs << "- **Layer 2 Musical Delta:** `" << fmtSigned2(p5GateDecision->musical_delta) << "`\n";
            gs << "- **Layer 3 Target Delta:** `" << fmtSigned2(p5GateDecision->target_delta) << "`\n";
            gs << "- **Identity Preservation:** `" << fmtUnsigned2(p5GateDecision->identity_preservation_score) << "`\n";
            gs << "- **Epistemic Lock:** `hardwareVerified: false` | `l3Status: NOT_TESTED` | `Layer 4: NOT_TESTED`\n";
            for (const auto& r : p5GateDecision->rejection_reasons) {
                gs << "- **Rejection Reason:** " << r << "\n";
            }
            if (!writeText(p5Dir / "candidate_gate_summary.md", gs.str())) {
                outcome.exit_code = 1;
                outcome.manifest.ok = false;
                outcome.manifest.error = "cannot write p5 candidate gate summary";
                return outcome;
            }
        }
        if (!quietStdout) {
            std::cout << "Wrote Phase 5 intelligence reports to " << p5Dir.string() << "\n";
        }
    }

    if (corrCfg != nullptr && corrCfg->enabled && corrCfg->output_dir.has_value() && correctionReport.has_value()) {
        std::string corrErr;
        if (!writeCorrectionProposalOutputs(*corrCfg->output_dir, inputPath, *correctionReport, corrStem, corrErr)) {
            outcome.exit_code = 1;
            outcome.manifest.ok = false;
            outcome.manifest.error = corrErr;
            if (!quietStdout) std::cerr << outcome.manifest.error << "\n";
            return outcome;
        }
        if (!quietStdout) {
            std::cout << "Wrote correction proposals to " << corrCfg->output_dir->string()
                      << " (accepted=" << correctionReport->accepted_count
                      << ", rejected=" << correctionReport->rejected_count
                      << ", advisories=" << correctionReport->advisory_count << ")\n";
        }
    }

    if (captureValidationData) {
        outcome.has_validation_data = true;
        outcome.korg_style = *styleToWrite;
        outcome.map_report = mapped.report;
        outcome.source_uasf = canon.style;
        outcome.written_mid_bytes = written.bytes;
        outcome.written_mid_sha256 = manifest_detail::sha256Hex(written.bytes.data(), written.bytes.size());
    }

    outcome.exit_code = 0;
    return outcome;
}

} // namespace


// NF-10 Native Pa5X .stg Export (CLI):
// Runs REFERENCE_TRANSLATOR_V1 -> NF-06 resource resolution -> StructuralBuilder / TemplatePatcher -> NF-07 validateStgBytes().
// Writes atomically via same-directory staging + rename; zero partial/corrupt .stg left on failure.
static int runNativeStgExportCli(
    const fs::path& inputPath,
    const std::string& outputArg,
    const std::string& destDirArg,
    const std::string& stgTemplatePath,
    const std::string& soundMapPath,
    const std::string& targetKstPath,
    const MapOptions& baseOpt,
    bool allowOverwrite,
    bool emitDiagnosticMidi,
    bool emitResourceManifest,
    const std::string& diagnosticDirArg,
    const CorrectionCliConfig* corrCfg = nullptr) {
    namespace pan = ai_arranger::media::panative;
    namespace cd = ui::studio::conv_detail;

    std::error_code ec;
    if (!fs::exists(inputPath, ec) || !fs::is_regular_file(inputPath, ec)) {
        std::cerr << "cannot open input style: " << inputPath.string() << "\n";
        return 1;
    }

    // Resolve destination .stg path preserving <OriginalStem>.stg unless an explicit .stg file path was given.
    fs::path destStgPath;
    if (!outputArg.empty()) {
        const fs::path outP(outputArg);
        const bool isExistingDir = fs::exists(outP, ec) && fs::is_directory(outP, ec);
        const bool trailingSep = (!outputArg.empty() && (outputArg.back() == '/' || outputArg.back() == '\\'));
        if (isExistingDir || trailingSep) {
            destStgPath = cd::deriveOutputStgPath(inputPath, outP);
        } else {
            if (!cd::hasStgExtension(outP)) {
                std::cerr << "refused: --format stg / --native-stg requires a .stg output path (got '"
                          << outputArg << "')\n";
                return 1;
            }
            destStgPath = outP;
        }
    } else if (!destDirArg.empty()) {
        const fs::path destP(destDirArg);
        if (fs::exists(destP, ec) && !fs::is_directory(destP, ec)) {
            std::cerr << "refused: destination exists and is not a directory: " << destDirArg << "\n";
            return 1;
        }
        destStgPath = cd::deriveOutputStgPath(inputPath, destP);
    } else {
        const fs::path parent = inputPath.parent_path();
        destStgPath = cd::deriveOutputStgPath(inputPath, parent.empty() ? fs::path(".") : parent);
    }

    if (cd::samePath(inputPath, destStgPath)) {
        std::cerr << "refused: output .stg path must not overwrite the source file: " << destStgPath.string() << "\n";
        return 1;
    }
    if (!stgTemplatePath.empty() && cd::samePath(fs::path(stgTemplatePath), destStgPath)) {
        std::cerr << "refused: output .stg path must not overwrite the --stg-template file: " << destStgPath.string() << "\n";
        return 1;
    }
    if (!allowOverwrite && fs::exists(destStgPath, ec)) {
        std::cerr << "refused: existing " << destStgPath.string()
                  << " (pass --overwrite or -f to replace it)\n";
        return 1;
    }

    // Fail-closed pre-validation of --propose-fixes directory & target files BEFORE any conversion or .stg write.
    if (corrCfg != nullptr && corrCfg->enabled && corrCfg->output_dir.has_value()) {
        std::string corrErr;
        if (!validateAndPrepareProposeFixesDir(*corrCfg->output_dir, corrErr) ||
            !validateProposeFixesTargetFiles(*corrCfg->output_dir, inputPath, {}, corrErr)) {
            std::cerr << corrErr << "\n";
            return 1;
        }
    }

    // Load optional .stg template (fail closed if missing/unreadable).
    std::string templateBytes;
    if (!stgTemplatePath.empty()) {
        const fs::path tplP(stgTemplatePath);
        if (!fs::exists(tplP, ec) || !fs::is_regular_file(tplP, ec)) {
            std::cerr << "cannot open --stg-template: " << stgTemplatePath << "\n";
            return 1;
        }
        if (!cd::hasStgExtension(tplP)) {
            std::cerr << "refused: --stg-template must be a .stg file (got '" << stgTemplatePath << "')\n";
            return 1;
        }
        if (!readTextFile(tplP, templateBytes) || templateBytes.empty()) {
            std::cerr << "cannot read non-empty --stg-template: " << stgTemplatePath << "\n";
            return 1;
        }
    }

    // Parse SFF1/SFF2 -> UASF -> REFERENCE_TRANSLATOR_V1 KorgStyle
    importers::sff1::Sff1Reader reader;
    const auto parsed = reader.parseFile(inputPath.string());
    if (!parsed.success) {
        std::cerr << "import failed: " << parsed.error << "\n";
        return 1;
    }
    importers::sff1::Sff1ToUasfMapper toUasf;
    const auto canon = toUasf.map(parsed);
    if (!canon.success) {
        std::cerr << "UASF mapping failed: " << canon.error << "\n";
        return 1;
    }

    MapOptions opt = baseOpt;
    opt.route = routeFromCasm(parsed);
    if (opt.enable_bake_rubato || opt.auto_bake_intro_ending_rubato) {
        opt.section_tempos = sectionTemposFromSff1(parsed);
    }
    if (!soundMapPath.empty()) {
        std::ifstream in(soundMapPath);
        if (!in) {
            std::cerr << "cannot open sound map " << soundMapPath << "\n";
            return 1;
        }
        auto sm = parseSoundMap(in, soundMapPath);
        if (!sm.ok) {
            std::cerr << sm.error << "\n";
            return 1;
        }
        opt.sounds = std::move(sm.sounds);
        opt.element_sounds = std::move(sm.element_sounds);
    }
    std::optional<quality::TargetKstReadOnlyBridge> targetBridge;
    if (!targetKstPath.empty()) {
        targetBridge = quality::inspectTargetKstReadOnly(targetKstPath);
        if (!targetBridge->valid) {
            std::cerr << "target KST inspection failed (read-only fail-closed): " << targetBridge->error << "\n";
            return 1;
        }
        opt.target_sound_catalog = &targetBridge->catalog;
        if (!targetBridge->drum_key_maps.empty()) {
            opt.target_drum_key_maps = &targetBridge->drum_key_maps;
        }
    }

    const auto mapped = mapToKorg(canon.style, opt);
    if (!mapped.ok) {
        std::cerr << "conversion failed: " << mapped.error << "\n";
        return 2;
    }

    pan::NativeStgBridgeOptions bridgeOpts;
    bridgeOpts.canonical.identity = inputPath.filename().stem().string();
    bridgeOpts.canonical.provenance = opt.reference_mode ? "MODE_0_REFERENCE" : "REFERENCE_TRANSLATOR_V1";
    bridgeOpts.canonical.source = pan::SourceKind::YamahaSff;
    bridgeOpts.canonical.require384Ppqn = (opt.ppqn == 384);
    bridgeOpts.templateBytes = std::move(templateBytes);
    bridgeOpts.emitDiagnosticSmf = emitDiagnosticMidi;

    const Style* stgStyleToExport = &mapped.style;
    std::optional<Style> verifiedStgStyle;
    std::optional<CorrectionRunReport> stgCorrReport;
    if (corrCfg != nullptr && corrCfg->enabled) {
        CorrectionAnalysisContext corrCtx{};
        corrCtx.source = &canon.style;
        corrCtx.baseline = &mapped.style;
        corrCtx.map_report = &mapped.report;
        corrCtx.style_name = inputPath.filename().string();
        corrCtx.requested_mode = opt.reference_mode ? "reference" : "faithful";
        corrCtx.effective_mode = opt.reference_mode ? "reference" : "faithful";
        corrCtx.break_withheld_by_policy = (opt.break_policy == BreakPolicy::Withhold);
        corrCtx.sound_matching_disabled = !opt.enable_sound_matching;
        const auto proposals = proposeCorrections(corrCtx);
        CorrectionEvalOptions evalOpt{};
        evalOpt.dry_run = !corrCfg->apply_verified;
        evalOpt.native_stg_validate = [&](const Style& cand, std::string& outErr) -> bool {
            const auto testBridge = pan::exportKorgStyleToNativeStg(cand, mapped.report, bridgeOpts);
            if (!testBridge.ok()) {
                outErr = std::string(pan::bridgeErrorName(testBridge.error)) + ": " + testBridge.message;
                return false;
            }
            const auto val = pan::validateStgBytes(testBridge.stgBytes);
            if (!val.ok()) {
                outErr = val.error;
                return false;
            }
            return true;
        };
        const auto corrRes = evaluateAndApplyProposals(corrCtx, proposals, evalOpt);
        if (!corrRes.ok) {
            std::cerr << "correction proposal evaluation failed: " << corrRes.error << "\n";
            return 2;
        }
        stgCorrReport = corrRes.report;
        if (corrCfg->apply_verified && corrRes.report.applied) {
            verifiedStgStyle = corrRes.final_style;
            stgStyleToExport = &(*verifiedStgStyle);
        }
    }

    const auto bridgeRes = pan::exportKorgStyleToNativeStg(*stgStyleToExport, mapped.report, bridgeOpts);
    if (!bridgeRes.ok()) {
        std::cerr << "native .stg export failed [" << pan::bridgeErrorName(bridgeRes.error) << "]: "
                  << bridgeRes.message << "\n";
        // Never the structural-success label on a rejected attempt; counts only from a stage that actually ran.
        std::cerr << "Status: REJECTED / NOT_PUBLISHED (zero .stg written) | hardwareVerified=false | l3Status="
                  << bridgeRes.summary.l3Status << " | NATIVE_SOUND_WRITE_HOLD=ACTIVE\n";
        if (bridgeRes.resourceManifest.totalActiveTracks > 0u) {
            std::cerr << "Resources: nf06Executed=true activeTracks=" << bridgeRes.resourceManifest.totalActiveTracks
                      << " factoryCatalog=" << bridgeRes.resourceManifest.factoryCatalogCount
                      << " gm2Fallback=" << bridgeRes.resourceManifest.gm2FallbackCount
                      << " blockedUserBank=" << bridgeRes.resourceManifest.blockedUserBankCount
                      << " invalid=" << bridgeRes.resourceManifest.invalidCount << "\n";
        } else {
            std::cerr << "Resources: nf06Executed=false (not reached — rejected earlier)\n";
        }
        if (bridgeRes.templateCompatibility.audited) {
            std::cerr << bridgeRes.templateCompatibilityText;
        }
        return 2;
    }

    // P1 + P2: Strict two-phase transactional publication for primary .stg + all enabled optional sidecars.
    // Phase 1 validates every destination and stages ALL files into exclusive symlink-safe temp files;
    // Phase 2 backs up pre-existing targets (when allowOverwrite=true) and commits with full rollback on error.
    const fs::path sidecarDir = !diagnosticDirArg.empty()
                                    ? fs::path(diagnosticDirArg)
                                    : (destStgPath.parent_path().empty() ? fs::path(".") : destStgPath.parent_path());
    fs::path plannedDiagMid;
    fs::path plannedResManifest;

    std::vector<cd::PublishFileSpec> txFiles;
    {
        cd::PublishFileSpec stgSpec;
        stgSpec.dest = destStgPath;
        stgSpec.bytes.assign(
            reinterpret_cast<const uint8_t*>(bridgeRes.stgBytes.data()),
            reinterpret_cast<const uint8_t*>(bridgeRes.stgBytes.data()) + bridgeRes.stgBytes.size());
        stgSpec.kind = cd::PublishFileKind::NativeStg;
        txFiles.push_back(std::move(stgSpec));
    }
    if (emitDiagnosticMidi) {
        if (bridgeRes.diagnosticSmfBytes.empty()) {
            std::cerr << "cannot write diagnostic MIDI: empty SMF bytes (zero files written)\n";
            return 1;
        }
        plannedDiagMid = cd::deriveOutputSidecarPath(inputPath, sidecarDir, ".diagnostic.mid");
        cd::PublishFileSpec midSpec;
        midSpec.dest = plannedDiagMid;
        midSpec.bytes = bridgeRes.diagnosticSmfBytes;
        midSpec.kind = cd::PublishFileKind::SmfMidi;
        txFiles.push_back(std::move(midSpec));
    }
    if (emitResourceManifest) {
        plannedResManifest = cd::deriveOutputSidecarPath(inputPath, sidecarDir, ".resource_manifest.json");
        cd::PublishFileSpec manSpec;
        manSpec.dest = plannedResManifest;
        manSpec.bytes.assign(
            reinterpret_cast<const uint8_t*>(bridgeRes.resourceManifestJson.data()),
            reinterpret_cast<const uint8_t*>(bridgeRes.resourceManifestJson.data()) + bridgeRes.resourceManifestJson.size());
        manSpec.kind = cd::PublishFileKind::Generic;
        txFiles.push_back(std::move(manSpec));
    }

    std::vector<fs::path> protectedInputs = {inputPath};
    if (!stgTemplatePath.empty()) {
        protectedInputs.push_back(fs::path(stgTemplatePath));
    }

    std::string pubErr;
    std::vector<std::string> postCommitWarnings;
    cd::PublishOutcome pubOutcome;
    if (!cd::publishFilesTransactional(txFiles, allowOverwrite, pubErr, protectedInputs, {}, &postCommitWarnings,
                                       &pubOutcome)) {
        if (pubOutcome.rollbackIncomplete) {   // structured outcome; never inferred from error/file-name text
            std::cerr << "cannot publish native .stg outputs (ROLLBACK INCOMPLETE — manual recovery required): "
                      << pubErr << "\n";
            for (const auto& p : pubOutcome.retainedRecoveryPaths) std::cerr << "retained: " << p << "\n";
            std::cerr << "Status: FAILED / ROLLBACK_INCOMPLETE (retained recovery paths above) | hardwareVerified=false"
                         " | NATIVE_SOUND_WRITE_HOLD=ACTIVE\n";
        } else {
            std::cerr << "cannot publish native .stg outputs (rolled back cleanly; zero partial files committed): "
                      << pubErr << "\n";
            std::cerr << "Status: REJECTED / NOT_PUBLISHED (rolled back cleanly) | hardwareVerified=false"
                         " | NATIVE_SOUND_WRITE_HOLD=ACTIVE\n";
        }
        return 1;
    }
    for (const auto& w : postCommitWarnings) {
        std::cerr << "warning: " << w << "\n";
    }

    const fs::path writtenDiagMid = plannedDiagMid;
    const fs::path writtenResManifest = plannedResManifest;

    std::cout << "Wrote " << destStgPath.string() << " (" << bridgeRes.stgBytes.size() << " bytes)\n";
    std::cout << "Epistemic: " << bridgeRes.summary.epistemicLabel << "\n";
    std::cout << "hardwareVerified=false l3Status=" << bridgeRes.summary.l3Status
              << " NATIVE_SOUND_WRITE_HOLD=ACTIVE\n";
    std::cout << "EmitMode: "
              << (bridgeRes.summary.emitMode == pan::NativeStgEmitMode::TemplatePatcher
                      ? "TemplatePatcher"
                      : "StructuralBuilder")
              << "\n";
    std::cout << "Resources: activeTracks=" << bridgeRes.resourceManifest.totalActiveTracks
              << " factoryCatalog=" << bridgeRes.resourceManifest.factoryCatalogCount
              << " gm2Fallback=" << bridgeRes.resourceManifest.gm2FallbackCount
              << " blockedUserBank=" << bridgeRes.resourceManifest.blockedUserBankCount
              << " invalid=" << bridgeRes.resourceManifest.invalidCount << "\n";
    if (bridgeRes.templateCompatibility.audited) {
        std::cout << "TemplateCompatibility: "
                  << pan::formatTemplateCompatibilityOneLineSummary(bridgeRes.templateCompatibility) << "\n";
    }
    std::cout << "MusicalGate: NOT_RUN (native .stg path reports structural validation only)\n";
    std::cout << "UnresolvedBlockers: ";
    for (size_t bi = 0; bi < bridgeRes.summary.unresolvedBlockers.size(); ++bi) {
        if (bi > 0u) std::cout << ", ";
        std::cout << bridgeRes.summary.unresolvedBlockers[bi];
    }
    std::cout << "\n";
    if (!writtenDiagMid.empty()) {
        std::cout << "DiagnosticMIDI: " << writtenDiagMid.string() << "\n";
    }
    if (!writtenResManifest.empty()) {
        std::cout << "ResourceManifest: " << writtenResManifest.string() << "\n";
    }
    if (corrCfg != nullptr && corrCfg->enabled && corrCfg->output_dir.has_value() && stgCorrReport.has_value()) {
        std::string corrErr;
        if (!writeCorrectionProposalOutputs(*corrCfg->output_dir, inputPath, *stgCorrReport, {}, corrErr)) {
            std::cerr << corrErr << "\n";
            return 1;
        }
        std::cout << "CorrectionProposals: " << corrCfg->output_dir->string()
                  << " (accepted=" << stgCorrReport->accepted_count
                  << ", rejected=" << stgCorrReport->rejected_count
                  << ", advisories=" << stgCorrReport->advisory_count << ")\n";
    }
    return 0;
}

// Native Pa5X .stg batch (CLI): the shared StyleConverterController batch path (sorted discovery, source-folder and
// duplicate-stem refusal before any write, per-item transactional publication) writes flat `<OriginalStem>.stg`.
static int runNativeStgBatchCli(const std::string& batchDir, const std::string& dest, const std::string& stgTemplatePath,
                                bool referenceMode, uint16_t ppqn, bool explicitPpqn, BreakPolicy bp, bool flat,
                                bool overwrite, bool emitDiagnosticMidi, bool emitResourceManifest) {
    ui::studio::StyleConvertRequest req;
    req.source_path = batchDir;
    req.output_dir = dest;
    req.batch_mode = true;
    req.flat_batch = flat;
    req.allow_overwrite = overwrite;
    req.mode = referenceMode ? intelligence::ArrangementMode::Mode0_Reference : intelligence::ArrangementMode::ModeA_Faithful;
    if (explicitPpqn) req.ppqn = ppqn;
    req.break_policy = bp;
    req.output_format = ui::studio::ExportOutputFormat::NativePa5xStg;
    req.stg_template_path = stgTemplatePath;
    req.emit_diagnostic_midi = emitDiagnosticMidi;
    req.emit_resource_manifest = emitResourceManifest;
    ui::studio::StyleConverterController ctl;
    std::string err;
    if (!ctl.start(req, {}, &err)) {
        std::cerr << "refused: " << err << " (zero files written)\n";
        return 1;
    }
    ctl.waitForCompletion();
    const auto snap = ctl.snapshot();
    uint32_t blocked = 0, rollbackIncomplete = 0;
    for (size_t i = 0; i < snap.batch_items.size(); ++i) {
        const auto& it = snap.batch_items[i];
        const auto ev = i < snap.batch_item_evidence.size() ? snap.batch_item_evidence[i] : ui::studio::NativeBatchItemEvidence{};
        // Native gate rejections (HOLD, template audit, structural validation) are blocks; the rest are failures.
        const bool isBlock = !it.ok && !ev.native_error_code.empty();
        if (isBlock) ++blocked;
        if (ev.rollback_incomplete) ++rollbackIncomplete;
        std::cout << "ITEM " << it.input_relative_path << " -> " << it.output_subdir << ": ";
        if (it.ok) {
            std::cout << "PUBLISHED (STRUCTURALLY VALID - NOT VERIFIED ON A PA5X) nf06Executed=true";
        } else {
            std::cout << (ev.rollback_incomplete ? "FAILED / ROLLBACK_INCOMPLETE"
                          : isBlock              ? "BLOCKED / NOT_PUBLISHED"
                                                 : "FAILED / NOT_PUBLISHED")
                      << " nf06Executed=" << (ev.nf06_executed ? "true" : "false (not reached)");
            if (isBlock) std::cout << " code=" << ev.native_error_code;
            std::cout << ": " << it.error;
        }
        std::cout << "\n";
    }
    const uint32_t failed = snap.batch_failed >= blocked ? snap.batch_failed - blocked : 0u;
    std::cout << "BATCH: total=" << snap.batch_items.size() << " succeeded=" << snap.batch_succeeded
              << " failed=" << failed << " blocked=" << blocked << " rollbackIncomplete=" << rollbackIncomplete
              << " skippedUnsupported=" << snap.batch_skipped_unsupported
              << " nf06Executed=" << (snap.nf06_executed ? "true" : "false") << "\n";
    std::cout << "STATUS: "
              << (snap.batch_succeeded > 0u && !snap.cancelled ? std::string(ui::studio::exportStatusLabel(snap.status))
                                                                : snap.epistemic_label)
              << (snap.batch_succeeded > 0u && !snap.cancelled && rollbackIncomplete > 0u ? " | ROLLBACK_INCOMPLETE" : "")
              << " | hardwareVerified=false | l3Status=NOT_TESTED | NATIVE_SOUND_WRITE_HOLD=ACTIVE"
              << " | MusicalGate=NOT_RUN\n";
    for (const auto& w : snap.warnings) std::cout << "warning: " << w << "\n";
    if (!snap.ok) {
        std::cerr << (snap.error.empty() ? snap.stage_text : snap.error) << "\n";
        return 2;
    }
    return 0;
}

// Phase 7.1 Standard Export (CLI): the shared StyleConverterController produces exactly `<OriginalStem>.mid`.
static int runStandardExport(const std::string& input, const std::string& batchDir, const std::string& dest,
                      intelligence::ArrangementMode mode, intelligence::TargetPlatformId target,
                      const std::set<uint8_t>& locked, uint16_t ppqn, bool explicitPpqn, BreakPolicy bp, bool flat,
                      bool overwrite, bool diagnostic, const std::string& diagnosticDir) {
    ui::studio::StyleConvertRequest req;
    req.source_path = input.empty() ? fs::path(batchDir) : fs::path(input);
    req.output_dir = dest;
    req.batch_mode = !batchDir.empty();
    req.flat_batch = flat;
    req.allow_overwrite = overwrite;
    req.mode = mode;
    req.target = target;
    req.locked_channels = locked;
    if (explicitPpqn) req.ppqn = ppqn;
    req.break_policy = bp;
    req.diagnostic_export = diagnostic;
    req.diagnostic_dir = diagnosticDir;
    ui::studio::StyleConverterController ctl;
    std::string err;
    if (!ctl.start(req, {}, &err)) {
        std::cerr << "refused: " << err << (err.rfind("OVERWRITE_CONFIRMATION_REQUIRED", 0) == 0 ? " (pass --overwrite to replace it)" : "") << "\n";
        return 1;
    }
    ctl.waitForCompletion();
    const auto snap = ctl.snapshot();
    std::cout << "STATUS: " << ui::studio::exportStatusLabel(snap.status) << "\n";
    for (const auto& w : snap.warnings) std::cout << "warning: " << w << "\n";
    if (req.diagnostic_export) {
        if (snap.diagnostic_ok) std::cout << "diagnostic bundle: " << diagnosticDir << "\n";
        else std::cerr << "diagnostic bundle FAILED: " << snap.diagnostic_error << "\n";
    }
    if (!snap.ok) {
        std::cerr << (snap.error.empty() ? snap.stage_text : snap.error) << "\n";
        return 2;
    }
    if (req.batch_mode) std::cout << snap.stage_text << "\n";
    else std::cout << "Wrote " << snap.output_mid_path.string() << "\n";
    return req.diagnostic_export && !snap.diagnostic_ok ? 2 : 0;
}

int main(int argc, char** argv) {
    std::string input, output, target, soundMap, reportPath, templatePath, dumpSoundMapPath,
        styleEditSheetPath, targetKstPath, compareA, compareB;
    std::string outBundleDir, batchDir, outDir, manifestPath, unresolvedReportPath, fidelityLedgerPath;
    std::string enhanceMode = "off";
    std::string analyzeQualityArg, listeningRecordPath, validationBundleDir;
    std::string p5ModeArg, p5TargetArg, p5ReportDirArg, p5LockTracksArg;
    std::string destArg, diagnosticDirArg;
    std::string formatArg, stgTemplatePath;
    std::string proposeFixesDir;
    bool applyVerifiedFixes = false;
    bool nativeStgFlag = false, diagnosticMidiFlag = false, emitResourceManifestFlag = false;
    bool overwriteFlag = false, diagnosticExport = false, explicitBreakPolicy = false, explicitPpqn = false;
    bool hasValidationBundle = false;
    MapOptions opt = MapOptions::referenceTranslatorV1();   // CCR-02..04: unified REFERENCE_TRANSLATOR_V1 default
    bool rawModeRequested = false;
    bool referenceModeRequested = false;
    bool explicitAutoSoundMap = false;
    bool explicitNoAutoSoundMap = false;
    bool preferTargetUserSounds = false;
    bool explicitQ5Enable = false;
    bool explicitBakeRubatoOn = false;
    bool strictBatch = false;
    bool flatBatch = false;
    bool allowOverwrite = false;
    std::vector<std::string> seenFlags;   // every option token, for native .stg fail-closed validation
    bool hasBatchDir = false;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a.size() > 1 && a[0] == '-') seenFlags.push_back(a);
        // Boolean flags (no trailing value argument)
        if (a == "--raw") {
            rawModeRequested = true;
            opt.enable_cv_split = false;
            opt.enable_drum_remap = false;
            opt.megavoice_mode = quality::MegaVoiceMode::Preserve;
            opt.enable_source_chord_normalization = false;
            opt.enable_sound_matching = false;
            opt.prefer_target_user_sounds = false;
            opt.enable_mix_groove_normalization = false;
            opt.enable_groove_normalization = false;
            opt.enable_mix_normalization = false;
            opt.enable_xg_sysex_mix_injection = false;
            opt.enable_headroom_normalization = false;
            opt.enable_bake_rubato = false;
            opt.auto_bake_intro_ending_rubato = false;
            opt.translate_megavoice_velocities = false;
            opt.enable_gm2_family_fallback = false;
            opt.suppress_zero_note_sint_ghosts = false;
            opt.reference_translator_v1 = false;
            continue;
        }
        if (a == "--auto-sound-map") {
            explicitAutoSoundMap = true;
            continue;
        }
        if (a == "--no-auto-sound-map") {
            explicitNoAutoSoundMap = true;
            continue;
        }
        if (a == "--prefer-target-user-sounds") {
            preferTargetUserSounds = true;
            continue;
        }
        if (a == "--strict-batch") {
            strictBatch = true;
            continue;
        }
        if (a == "--flat") {
            flatBatch = true;
            continue;
        }
        if (a == "--allow-overwrite" || a == "--overwrite" || a == "-f") {
            allowOverwrite = true;
            overwriteFlag = true;
            continue;
        }
        if (a == "--diagnostic-export") {
            diagnosticExport = true;
            continue;
        }
        if (a == "--native-stg") {
            nativeStgFlag = true;
            continue;
        }
        if (a == "--diagnostic-midi") {
            diagnosticMidiFlag = true;
            continue;
        }
        if (a == "--emit-resource-manifest") {
            emitResourceManifestFlag = true;
            continue;
        }
        if (a == "--apply-verified-fixes") {
            applyVerifiedFixes = true;
            continue;
        }
        if (!a.empty() && a[0] != '-' && input.empty()) {   // positional style file
            input = a;
            continue;
        }
        if (a == "--bake-rubato") {
            if (i + 1 < argc && (std::string(argv[i + 1]) == "on" || std::string(argv[i + 1]) == "off")) {
                const std::string v = argv[++i];
                if (v == "on") {
                    opt.enable_bake_rubato = true;
                    explicitBakeRubatoOn = true;
                } else {
                    opt.enable_bake_rubato = false;
                    opt.auto_bake_intro_ending_rubato = false;
                    explicitBakeRubatoOn = false;
                }
            } else {
                opt.enable_bake_rubato = true;
                explicitBakeRubatoOn = true;
            }
            continue;
        }
        if (a == "--cv-split") {
            if (i + 1 < argc && (std::string(argv[i + 1]) == "on" || std::string(argv[i + 1]) == "off")) {
                const std::string v = argv[++i];
                opt.enable_cv_split = (v == "on");
            } else {
                opt.enable_cv_split = true;
            }
            continue;
        }

        if (i + 1 >= argc) return usage();
        const std::string v = argv[++i];
        // A present path option with an empty value would silently fall back to a default: fail closed.
        static const std::set<std::string> kPathFlags = {
            "--input", "--dest", "--out-dir", "--output", "-o", "--diagnostic-dir", "--batch-dir", "--stg-template",
            "--sound-map", "--soundmap", "--target-kst", "--propose-fixes"};
        if (v.empty() && kPathFlags.count(a)) {
            std::cerr << "invalid flags: " << a << " requires a non-empty path; refusing, zero files written\n";
            return 1;
        }
        if (v.empty() && a == "--target") {
            std::cerr << "invalid flags: --target requires a non-empty value; refusing, zero files written\n";
            return 1;
        }
        if (a == "--batch-dir") hasBatchDir = true;
        if (a == "--input") input = v;
        else if (a == "--dest") destArg = v;
        else if (a == "--diagnostic-dir") diagnosticDirArg = v;
        else if (a == "--output" || a == "-o") output = v;
        else if (a == "--format") {
            const std::string fv = toLowerAscii(v);
            if (fv == "mid" || fv == "stg") formatArg = fv;
            else {
                std::cerr << "invalid flags: --format must be 'mid' or 'stg' (got '" << v << "')\n";
                return 1;
            }
        } else if (a == "--stg-template") stgTemplatePath = v;
        else if (a == "--target") target = v;
        else if (a == "--sound-map" || a == "--soundmap") soundMap = v;
        else if (a == "--report") reportPath = v;
        else if (a == "--sound-template") templatePath = v;
        else if (a == "--dump-soundmap") dumpSoundMapPath = v;
        else if (a == "--style-edit-sheet") styleEditSheetPath = v;
        else if (a == "--target-kst") targetKstPath = v;
        else if (a == "--out-bundle") outBundleDir = v;
        else if (a == "--batch-dir") batchDir = v;
        else if (a == "--out-dir") outDir = v;
        else if (a == "--manifest") manifestPath = v;
        else if (a == "--unresolved-report") unresolvedReportPath = v;
        else if (a == "--fidelity-ledger") fidelityLedgerPath = v;
        else if (a == "--compare") compareA = v;
        else if (a == "--with") compareB = v;
        else if (a == "--enhance") {
            if (v == "off" || v == "recommended") enhanceMode = v;
            else {
                std::cerr << "invalid flags: --enhance must be 'off' or 'recommended' (got '" << v << "')\n";
                return 1;
            }
        } else if (a == "--analyze-musical-quality") {
            if (v.empty()) {
                std::cerr << "invalid flags: --analyze-musical-quality path must be non-empty\n";
                return 1;
            }
            analyzeQualityArg = v;
        } else if (a == "--propose-fixes") {
            if (v.empty()) {
                std::cerr << "invalid flags: --propose-fixes directory must be non-empty\n";
                return 1;
            }
            proposeFixesDir = v;
        } else if (a == "--listening-record") {
            if (v.empty()) {
                std::cerr << "invalid flags: --listening-record path must be non-empty\n";
                return 1;
            }
            listeningRecordPath = v;
        } else if (a == "--validation-bundle") {
            hasValidationBundle = true;
            validationBundleDir = v;
        } else if (a == "--p5-mode" || a == "--mode") {
            if (v == "reference") {
                referenceModeRequested = true;
                p5ModeArg = "reference";
            } else if (v == "faithful" || v == "adapt" || v == "enhance") {
                referenceModeRequested = false;
                p5ModeArg = v;
            } else if (v == "intelligent") {
                referenceModeRequested = false;
                p5ModeArg = "adapt";
            } else {
                std::cerr << "invalid flags: " << a << " must be 'reference', 'faithful', 'adapt'/'intelligent', or 'enhance' (got '" << v << "')\n";
                return 1;
            }
        } else if (a == "--p5-target") {
            if (!intelligence::parseTargetPlatformId(v).has_value()) {
                std::cerr << "invalid flags: unsupported --p5-target '" << v
                          << "' (supported: pa5x, genos2, korg_pa/korg_pa_series/pa4x, ketron_event, roland)\n";
                return 1;
            }
            p5TargetArg = v;
        } else if (a == "--p5-intelligence-report") {
            if (v.empty()) {
                std::cerr << "invalid flags: --p5-intelligence-report directory must be non-empty\n";
                return 1;
            }
            p5ReportDirArg = v;
        } else if (a == "--p5-lock-tracks") {
            if (v.empty()) {
                std::cerr << "invalid flags: --p5-lock-tracks must be non-empty\n";
                return 1;
            }
            p5LockTracksArg = v;
        }
        else if (a == "--ppqn") {
            try {
                size_t used = 0;
                const long n = std::stol(v, &used);
                if (used != v.size() || n < 0 || n > 0x7FFF) return usage();
                opt.ppqn = static_cast<uint16_t>(n);
                explicitPpqn = true;
            } catch (...) { return usage(); }
        } else if (a == "--break-policy") {
            explicitBreakPolicy = true;
            if (v == "cap") opt.break_policy = BreakPolicy::Yamaha1BarCap;
            else if (v == "withhold") opt.break_policy = BreakPolicy::Withhold;
            else return usage();
        } else if (a == "--quality-mode") {
            if (v == "raw") {
                rawModeRequested = true;
                opt.enable_cv_split = false;
                opt.enable_drum_remap = false;
                opt.megavoice_mode = quality::MegaVoiceMode::Preserve;
                opt.enable_source_chord_normalization = false;
                opt.enable_sound_matching = false;
                opt.prefer_target_user_sounds = false;
                opt.enable_mix_groove_normalization = false;
                opt.enable_groove_normalization = false;
                opt.enable_mix_normalization = false;
                opt.enable_xg_sysex_mix_injection = false;
                opt.enable_headroom_normalization = false;
                opt.enable_bake_rubato = false;
                opt.auto_bake_intro_ending_rubato = false;
                opt.translate_megavoice_velocities = false;
                opt.enable_gm2_family_fallback = false;
                opt.suppress_zero_note_sint_ghosts = false;
                opt.reference_translator_v1 = false;
            } else if (v == "quality") {
                rawModeRequested = false;
                opt.enable_cv_split = true;
                opt.enable_drum_remap = true;
                opt.megavoice_mode = quality::MegaVoiceMode::Auto;
                opt.enable_source_chord_normalization = true;
                opt.enable_sound_matching = true;
                opt.enable_mix_groove_normalization = true;
                opt.enable_groove_normalization = true;
                opt.enable_mix_normalization = true;
                opt.enable_xg_sysex_mix_injection = true;
                opt.enable_headroom_normalization = true;
                opt.enable_quality_snapping = true;   // legacy engineering pipeline (destructive; not the product default)
                opt.enable_register_clamp = true;
                opt.exempt_intro_ending_rewrite = false;
                opt.faithful_semantics = false;
                opt.gate_fx_suppression_on_content = false;
                opt.enable_gm2_family_fallback = false;
                opt.auto_bake_intro_ending_rubato = false;
                opt.reference_translator_v1 = false;
            } else return usage();
        } else if (a == "--megavoice-mode") {
            if (v == "auto") opt.megavoice_mode = quality::MegaVoiceMode::Auto;
            else if (v == "sanitize") opt.megavoice_mode = quality::MegaVoiceMode::Sanitize;
            else if (v == "preserve") opt.megavoice_mode = quality::MegaVoiceMode::Preserve;
            else return usage();
        } else if (a == "--drum-remap") {
            if (v == "on") opt.enable_drum_remap = true;
            else if (v == "off") opt.enable_drum_remap = false;
            else return usage();
        } else if (a == "--normalize-source-chord") {
            if (v == "on") opt.enable_source_chord_normalization = true;
            else if (v == "off") opt.enable_source_chord_normalization = false;
            else return usage();
        } else if (a == "--mix-normalize") {
            if (v == "on") { opt.enable_mix_normalization = true; explicitQ5Enable = true; }
            else if (v == "off") opt.enable_mix_normalization = false;
            else return usage();
        } else if (a == "--groove-normalize") {
            if (v == "on") { opt.enable_groove_normalization = true; explicitQ5Enable = true; }
            else if (v == "off") opt.enable_groove_normalization = false;
            else return usage();
        } else if (a == "--xg-sysex-mix") {
            if (v == "on") { opt.enable_xg_sysex_mix_injection = true; explicitQ5Enable = true; }
            else if (v == "off") opt.enable_xg_sysex_mix_injection = false;
            else return usage();
        } else if (a == "--headroom-normalize") {
            if (v == "on") { opt.enable_headroom_normalization = true; explicitQ5Enable = true; }
            else if (v == "off") opt.enable_headroom_normalization = false;
            else return usage();
        } else return usage();
    }

    // ── Mode dispatch & fail-closed flag combination validation ──
    if (nativeStgFlag && formatArg == "mid") {
        std::cerr << "invalid flags: --native-stg cannot be combined with --format mid\n";
        return 1;
    }
    const bool isNativeStgMode = nativeStgFlag || (formatArg == "stg");

    // Hard Anti-Disguise Invariant: ANY non-stg mode attempting to write to a .stg (case-insensitive) path MUST fail closed!
    if (!isNativeStgMode && !output.empty() && ui::studio::conv_detail::hasStgExtension(fs::path(output))) {
        std::cerr << "refused: anti-disguise guard forbids writing raw SMF/MIDI bytes to a .stg path ('"
                  << output << "'); use --format stg or --native-stg for validated native Pa5X .stg export\n";
        return 1;
    }
    if (!isNativeStgMode && (!stgTemplatePath.empty() || diagnosticMidiFlag || emitResourceManifestFlag)) {
        std::cerr << "invalid flags: --stg-template, --diagnostic-midi, and --emit-resource-manifest require --format stg or --native-stg\n";
        return 1;
    }

    CorrectionCliConfig corrConfig{};
    if (!proposeFixesDir.empty() || applyVerifiedFixes) {
        corrConfig.enabled = true;
        corrConfig.apply_verified = applyVerifiedFixes;
        if (!proposeFixesDir.empty()) corrConfig.output_dir = fs::path(proposeFixesDir);
    }

    // P3-c: Fail closed if --apply-verified-fixes is passed with no output target and no --propose-fixes directory.
    if (applyVerifiedFixes && !isNativeStgMode && output.empty() && outBundleDir.empty() &&
        batchDir.empty() && proposeFixesDir.empty()) {
        std::cerr << "invalid flags: --apply-verified-fixes requires an output target (-o/--output, --out-bundle, --batch-dir, --format stg) or --propose-fixes <dir>\n";
        return 1;
    }

    if (isNativeStgMode) {
        const bool nativeBatch = hasBatchDir;
        if (explicitNoAutoSoundMap && (explicitAutoSoundMap || preferTargetUserSounds)) {
            std::cerr << "invalid flags: --no-auto-sound-map contradicts --auto-sound-map / --prefer-target-user-sounds"
                         " in native .stg export; refusing, zero files written\n";
            return 1;
        }
        if (preferTargetUserSounds && targetKstPath.empty()) {
            std::cerr << "invalid flags: --prefer-target-user-sounds requires --target-kst <dir> in native .stg export;"
                         " refusing, zero files written\n";
            return 1;
        }
        // Fail closed on every option the native path would silently ignore: non-zero exit, zero files written.
        static const std::set<std::string> kNativeFlags = {
            "--input", "--dest", "--out-dir", "--output", "-o", "--format", "--native-stg", "--stg-template",
            "--diagnostic-midi", "--emit-resource-manifest", "--overwrite", "-f", "--allow-overwrite", "--mode",
            "--target", "--ppqn", "--break-policy", "--batch-dir", "--flat", "--diagnostic-dir", "--enhance",
            "--sound-map", "--soundmap", "--target-kst", "--auto-sound-map", "--no-auto-sound-map",
            "--prefer-target-user-sounds", "--bake-rubato", "--propose-fixes", "--apply-verified-fixes"};
        // Mapping options consumed by the single-file path, but reset by --mode reference.
        static const std::set<std::string> kMapFlags = {
            "--quality-mode", "--megavoice-mode", "--drum-remap", "--normalize-source-chord", "--mix-normalize",
            "--groove-normalize", "--xg-sysex-mix", "--headroom-normalize", "--cv-split"};
        // The shared controller batch request has no field for these.
        static const std::set<std::string> kSingleOnlyFlags = {
            "--input", "--output", "-o", "--diagnostic-dir", "--sound-map", "--soundmap", "--target-kst",
            "--auto-sound-map", "--no-auto-sound-map", "--prefer-target-user-sounds", "--bake-rubato",
            "--propose-fixes", "--apply-verified-fixes"};
        for (const auto& f : seenFlags) {
            const bool mapFlag = kMapFlags.count(f) != 0;
            const char* why = nullptr;
            if (!kNativeFlags.count(f) && !mapFlag) why = "is not used by native .stg export";
            else if (nativeBatch && (mapFlag || kSingleOnlyFlags.count(f))) why = "is not supported with --batch-dir in native .stg export";
            else if (!nativeBatch && f == "--flat") why = "requires --batch-dir";
            else if (mapFlag && referenceModeRequested) why = "is ignored by --mode reference in native .stg export";
            if (why) {
                std::cerr << "invalid flags: " << f << " " << why << " (--format stg / --native-stg); refusing, zero files written\n";
                return 1;
            }
        }
        if (p5ModeArg == "adapt" || p5ModeArg == "enhance") {
            std::cerr << "invalid flags: --mode " << p5ModeArg << " is not supported by native .stg export (use reference or faithful); refusing, zero files written\n";
            return 1;
        }
        if (rawModeRequested || enhanceMode == "recommended") {
            std::cerr << "invalid flags: --format stg / --native-stg cannot be combined with --raw / --quality-mode raw or --enhance recommended\n";
            return 1;
        }
        if (!diagnosticDirArg.empty() && !diagnosticMidiFlag && !emitResourceManifestFlag) {
            std::cerr << "invalid flags: --diagnostic-dir in native .stg export only routes --diagnostic-midi / --emit-resource-manifest sidecars; refusing, zero files written\n";
            return 1;
        }
        if (!destArg.empty() && !outDir.empty()) {
            std::cerr << "invalid flags: specify either --dest or --out-dir (not both)\n";
            return 1;
        }
        if (nativeBatch) {
            if (!input.empty()) {
                std::cerr << "invalid flags: --batch-dir cannot be combined with an input style file\n";
                return 1;
            }
            if (destArg.empty() && outDir.empty()) {
                std::cerr << "invalid flags: native .stg --batch-dir requires --dest <folder>\n";
                return 1;
            }
            if (!target.empty() && target != "pa5x") {
                std::cerr << "unsupported --target '" << target << "': Native Pa5X .stg export only supports pa5x\n";
                return 1;
            }
            return runNativeStgBatchCli(batchDir, !destArg.empty() ? destArg : outDir, stgTemplatePath,
                                        referenceModeRequested, opt.ppqn, explicitPpqn,
                                        explicitBreakPolicy ? opt.break_policy : BreakPolicy::Yamaha1BarCap, flatBatch,
                                        overwriteFlag, diagnosticMidiFlag, emitResourceManifestFlag);
        }
        if (input.empty()) return usage();
        if (!target.empty() && target != "pa5x") {
            std::cerr << "unsupported --target '" << target << "': Native Pa5X .stg export only supports pa5x\n";
            return 1;
        }
        if (!output.empty() && (!destArg.empty() || !outDir.empty())) {
            std::cerr << "invalid flags: specify either --output/-o or --dest/--out-dir (not both)\n";
            return 1;
        }
        if (referenceModeRequested) {
            MapOptions refOpt = MapOptions::reference();
            refOpt.ppqn = opt.ppqn;
            refOpt.break_policy = opt.break_policy;
            opt = refOpt;
        }
        if (explicitAutoSoundMap) opt.enable_sound_matching = true;
        if (explicitNoAutoSoundMap) {
            opt.enable_sound_matching = false;
            opt.enable_gm2_family_fallback = false;
        }
        opt.prefer_target_user_sounds = preferTargetUserSounds;
        if (explicitBakeRubatoOn) {
            opt.enable_bake_rubato = true;
            opt.enable_groove_normalization = true;
        }
        const std::string effDest = !destArg.empty() ? destArg : outDir;
        return runNativeStgExportCli(
            fs::path(input), output, effDest, stgTemplatePath, soundMap, targetKstPath,
            opt, overwriteFlag || allowOverwrite, diagnosticMidiFlag, emitResourceManifestFlag, diagnosticDirArg,
            corrConfig.enabled ? &corrConfig : nullptr);
    }

    // Convenience: when --format mid is explicitly given with -o/--output and no --target, default target to pa5x.
    if (formatArg == "mid" && !output.empty() && target.empty()) {
        target = "pa5x";
    }

    if (hasValidationBundle && validationBundleDir.empty()) {
        std::cerr << "invalid flags: --validation-bundle directory must be non-empty\n";
        return 1;
    }

    if (!compareA.empty() || !compareB.empty()) {
        if (compareA.empty() || compareB.empty() || !input.empty() || !batchDir.empty() ||
            !outBundleDir.empty() || hasValidationBundle || corrConfig.enabled ||
            !analyzeQualityArg.empty() || !listeningRecordPath.empty() ||
            !p5ModeArg.empty() || !p5TargetArg.empty() || !p5ReportDirArg.empty() || !p5LockTracksArg.empty()) {
            return usage();
        }
        return compareMode(compareA, compareB);
    }

    const bool enhanceRecommended = (enhanceMode == "recommended");
    const bool anyP5Flag = !p5ModeArg.empty() || !p5TargetArg.empty() || !p5ReportDirArg.empty() || !p5LockTracksArg.empty();
    Phase5CliConfig p5Config{};
    if (anyP5Flag) {
        p5Config.enabled = true;
        if (p5ModeArg == "reference") p5Config.mode = intelligence::ArrangementMode::Mode0_Reference;
        else if (p5ModeArg == "adapt") p5Config.mode = intelligence::ArrangementMode::ModeB_IntelligentAdaptation;
        else if (p5ModeArg == "enhance") p5Config.mode = intelligence::ArrangementMode::ModeC_CreativeEnhancement;
        else p5Config.mode = intelligence::ArrangementMode::ModeA_Faithful;
        if (!p5TargetArg.empty()) {
            const auto parsedTarget = intelligence::parseTargetPlatformId(p5TargetArg);
            if (!parsedTarget.has_value()) return 1;
            p5Config.target = *parsedTarget;
        }
        if (!p5ReportDirArg.empty()) {
            p5Config.report_dir = fs::path(p5ReportDirArg);
        }
        if (!p5LockTracksArg.empty() && !parseLockTracksCsv(p5LockTracksArg, p5Config.locked_channels)) {
            std::cerr << "invalid flags: --p5-lock-tracks contains unrecognized channel '" << p5LockTracksArg << "'\n";
            return 1;
        }
    }

    // ── Phase 7.1 Standard Export dispatch (default for GUI-equivalent CLI use) ──
    {
        const std::string dest = !destArg.empty() ? destArg : (batchDir.empty() ? outDir : std::string{});
        const bool batchWantsBundle = !batchDir.empty() && diagnosticExport && diagnosticDirArg.empty();
        const bool standardSingle = batchDir.empty() && !dest.empty();
        const bool standardBatch = !batchDir.empty() && !batchWantsBundle && (!destArg.empty() || !outDir.empty());
        if (standardSingle || standardBatch) {
            const std::string batchDest = !destArg.empty() ? destArg : outDir;
            if (!output.empty() || !outBundleDir.empty() || hasValidationBundle || !analyzeQualityArg.empty() ||
                !manifestPath.empty() || !unresolvedReportPath.empty() || !reportPath.empty() || !templatePath.empty() ||
                !dumpSoundMapPath.empty() || !styleEditSheetPath.empty() || !fidelityLedgerPath.empty() ||
                (!input.empty() && !batchDir.empty())) {
                std::cerr << "invalid flags: Standard Export (--dest/--out-dir) cannot be combined with engineering output flags; use --diagnostic-export --diagnostic-dir\n";
                return 1;
            }
            if (rawModeRequested || enhanceRecommended || !soundMap.empty() || !targetKstPath.empty() || corrConfig.enabled) {
                std::cerr << "invalid flags: Standard Export does not take engineering flags (--raw, --enhance, --sound-map, --target-kst, --propose-fixes, --apply-verified-fixes)\n";
                return 1;
            }
            if (diagnosticExport && diagnosticDirArg.empty()) {
                std::cerr << "invalid flags: --diagnostic-export requires --diagnostic-dir <folder>\n";
                return 1;
            }
            if (!diagnosticExport && !diagnosticDirArg.empty()) {
                std::cerr << "invalid flags: --diagnostic-dir requires --diagnostic-export\n";
                return 1;
            }
            if (batchDir.empty() && input.empty()) return usage();
            if (!target.empty() && target != "pa5x") {
                std::cerr << "unsupported --target '" << target << "': Standard Export writes Korg Pa5X style SMF\n";
                return 1;
            }
            return runStandardExport(input, batchDir, standardBatch ? batchDest : dest, p5Config.mode, p5Config.target,
                                     p5Config.locked_channels, opt.ppqn, explicitPpqn, explicitBreakPolicy ? opt.break_policy : BreakPolicy::Yamaha1BarCap, flatBatch, overwriteFlag,
                                     diagnosticExport, diagnosticDirArg);
        }
        if (diagnosticExport && batchDir.empty()) {
            std::cerr << "invalid flags: --diagnostic-export applies to Standard Export (--dest) or engineering batch bundles\n";
            return 1;
        }
    }
    const bool isBatchMode = !batchDir.empty() || !outDir.empty();
    if (isBatchMode) {
        if (batchDir.empty() || outDir.empty()) {
            std::cerr << "invalid flags: --batch-dir and --out-dir must both be specified\n";
            return 1;
        }
        if (!input.empty() || !output.empty() || !outBundleDir.empty() || hasValidationBundle ||
            !analyzeQualityArg.empty() || !listeningRecordPath.empty() ||
            !manifestPath.empty() || !unresolvedReportPath.empty() ||
            !reportPath.empty() || !templatePath.empty() || !dumpSoundMapPath.empty() ||
            !styleEditSheetPath.empty()) {
            std::cerr << "invalid flags: --batch-dir cannot be combined with single-file input/output/validation flags\n";
            return 1;
        }
        if (!target.empty() && target != "pa5x") {
            std::cerr << "unsupported target '" << target << "' (supported: pa5x)\n";
            return 1;
        }
    } else {
        if (strictBatch || flatBatch) {
            std::cerr << "invalid flags: --strict-batch and --flat require --batch-dir\n";
            return 1;
        }
        if (hasValidationBundle && !outBundleDir.empty()) {
            std::cerr << "invalid flags: --validation-bundle cannot be combined with --out-bundle\n";
            return 1;
        }
        if (input.empty()) return usage();
        if (output.empty() && outBundleDir.empty() && !hasValidationBundle && analyzeQualityArg.empty() && p5ReportDirArg.empty() && proposeFixesDir.empty()) {
            return usage();
        }
        if (outBundleDir.empty() && !hasValidationBundle && analyzeQualityArg.empty() && p5ReportDirArg.empty() && proposeFixesDir.empty() && target.empty()) {
            return usage();
        }
        if (!target.empty() && target != "pa5x") {
            std::cerr << "unsupported target '" << target << "' (supported: pa5x)\n";
            return 1;
        }
    }

    if (rawModeRequested && enhanceRecommended) {
        std::cerr << "invalid flags: --raw / --quality-mode raw cannot be combined with --enhance recommended\n";
        return 1;
    }
    if (rawModeRequested && corrConfig.enabled) {
        std::cerr << "invalid flags: --raw / --quality-mode raw cannot be combined with --propose-fixes / --apply-verified-fixes\n";
        return 1;
    }
    if (rawModeRequested && p5Config.enabled && p5Config.mode != intelligence::ArrangementMode::ModeA_Faithful) {
        std::cerr << "invalid flags: --raw / --quality-mode raw cannot be combined with --p5-mode adapt|enhance\n";
        return 1;
    }
    if (enhanceRecommended && p5Config.enabled && p5Config.mode != intelligence::ArrangementMode::ModeA_Faithful) {
        std::cerr << "invalid flags: --enhance recommended cannot be combined with --p5-mode adapt|enhance\n";
        return 1;
    }
    if (!listeningRecordPath.empty() && !hasValidationBundle) {
        std::cerr << "invalid flags: --listening-record requires --validation-bundle <dir>\n";
        return 1;
    }

    // Fail-closed pre-validation of optional external human listening record JSON.
    quality::HumanListeningRecord listeningRecord{};
    if (!listeningRecordPath.empty()) {
        std::string rawJson;
        if (!readTextFile(fs::path(listeningRecordPath), rawJson)) {
            return 1;
        }
        const auto parsedListening = quality::parseHumanListeningRecordJson(rawJson);
        if (!parsedListening.ok) {
            std::cerr << "invalid --listening-record (" << listeningRecordPath << "): "
                      << parsedListening.error << "\n";
            return 1;
        }
        listeningRecord = parsedListening.record;
    }

    if (explicitAutoSoundMap && explicitNoAutoSoundMap) {
        std::cerr << "invalid flags: --auto-sound-map and --no-auto-sound-map are mutually exclusive\n";
        return 1;
    }
    if (rawModeRequested && explicitAutoSoundMap) {
        std::cerr << "invalid flags: --raw / --quality-mode raw cannot be combined with --auto-sound-map\n";
        return 1;
    }
    if (rawModeRequested && preferTargetUserSounds) {
        std::cerr << "invalid flags: --raw / --quality-mode raw cannot be combined with --prefer-target-user-sounds\n";
        return 1;
    }
    if (rawModeRequested && explicitQ5Enable) {
        std::cerr << "invalid flags: --raw / --quality-mode raw cannot be combined with Q5 normalization enable flags\n";
        return 1;
    }
    if (rawModeRequested && explicitBakeRubatoOn) {
        std::cerr << "invalid flags: --raw / --quality-mode raw cannot be combined with --bake-rubato\n";
        return 1;
    }
    if (preferTargetUserSounds && targetKstPath.empty()) {
        std::cerr << "invalid flags: --prefer-target-user-sounds requires --target-kst <dir>\n";
        return 1;
    }
    if (explicitNoAutoSoundMap && preferTargetUserSounds) {
        std::cerr << "invalid flags: --no-auto-sound-map cannot be combined with --prefer-target-user-sounds\n";
        return 1;
    }

    if (referenceModeRequested) {
        MapOptions refOpt = MapOptions::reference();
        refOpt.ppqn = opt.ppqn;
        refOpt.break_policy = opt.break_policy;
        opt = refOpt;
    }

    if (explicitAutoSoundMap) opt.enable_sound_matching = true;
    if (explicitNoAutoSoundMap) {
        opt.enable_sound_matching = false;
        opt.enable_gm2_family_fallback = false;
    }
    opt.prefer_target_user_sounds = preferTargetUserSounds;
    if (explicitBakeRubatoOn) { opt.enable_bake_rubato = true; opt.enable_groove_normalization = true; }  // rubato baking lives in the groove stage

    if (!soundMap.empty()) {
        std::ifstream in(soundMap);
        if (!in) { std::cerr << "cannot open sound map " << soundMap << "\n"; return 1; }
        auto sm = parseSoundMap(in, soundMap);
        if (!sm.ok) { std::cerr << sm.error << "\n"; return 1; }
        opt.sounds = std::move(sm.sounds);
        opt.element_sounds = std::move(sm.element_sounds);
    }

    // Optional strictly read-only Target KST inspection (Track A -> Track B adapter; NEVER writes to target KST).
    std::optional<quality::TargetKstReadOnlyBridge> targetBridge;
    if (!targetKstPath.empty()) {
        targetBridge = quality::inspectTargetKstReadOnly(targetKstPath);
        if (!targetBridge->valid) {
            std::cerr << "target KST inspection failed (read-only fail-closed): " << targetBridge->error << "\n";
            return 1;
        }
        opt.target_sound_catalog = &targetBridge->catalog;
        if (!targetBridge->drum_key_maps.empty()) {
            opt.target_drum_key_maps = &targetBridge->drum_key_maps;
        }
    }

    ConversionOptionsRecord optRecord{};
    optRecord.mode = referenceModeRequested ? "reference" : (rawModeRequested ? "raw" : "quality");
    optRecord.ppqn = opt.ppqn;
    optRecord.break_policy = (opt.break_policy == BreakPolicy::Yamaha1BarCap) ? "cap" : "withhold";
    optRecord.auto_sound_map = opt.enable_sound_matching;
    optRecord.prefer_target_user_sounds = opt.prefer_target_user_sounds;
    optRecord.bake_rubato = opt.enable_bake_rubato;
    optRecord.target_kst_used = !targetKstPath.empty();
    optRecord.manual_soundmap_used = !soundMap.empty();

    if (corrConfig.output_dir.has_value()) {
        std::string corrErr;
        if (!validateAndPrepareProposeFixesDir(*corrConfig.output_dir, corrErr)) {
            std::cerr << corrErr << "\n";
            return 1;
        }
    }

    if (!isBatchMode) {
        if (!validationBundleDir.empty()) {
            std::error_code vec;
            const fs::path vRoot(validationBundleDir);
            if (fs::exists(vRoot, vec) && !fs::is_directory(vRoot, vec)) {
                std::cerr << "validation bundle target exists and is not a directory: " << validationBundleDir << "\n";
                return 1;
            }
            fs::create_directories(vRoot, vec);
            if (vec) {
                std::cerr << "cannot create validation bundle directory " << validationBundleDir
                          << ": " << vec.message() << "\n";
                return 1;
            }

            // Step 1-5: Always convert Mode A (Faithful) into candidate_b_faithful/ (NEVER mutated by Mode B).
            const fs::path candBDir = vRoot / "candidate_b_faithful";
            const auto resB = convertOneStyle(
                fs::path(input), opt, optRecord,
                output.empty() ? std::nullopt : std::optional<fs::path>(output),
                candBDir,
                reportPath.empty() ? std::nullopt : std::optional<fs::path>(reportPath),
                templatePath.empty() ? std::nullopt : std::optional<fs::path>(templatePath),
                dumpSoundMapPath.empty() ? std::nullopt : std::optional<fs::path>(dumpSoundMapPath),
                styleEditSheetPath.empty() ? std::nullopt : std::optional<fs::path>(styleEditSheetPath),
                manifestPath.empty() ? std::nullopt : std::optional<fs::path>(manifestPath),
                unresolvedReportPath.empty() ? std::nullopt : std::optional<fs::path>(unresolvedReportPath),
                false,
                /*applyEnhanceRecommended=*/false,
                /*captureValidationData=*/true,
                nullptr, std::nullopt, overwriteFlag);
            if (resB.exit_code != 0) return resB.exit_code;

            const std::string baseStyleName = fs::path(input).filename().string();

            // Step 6: 12-dimension read-only musical quality analysis on Candidate B (Mode A Faithful).
            const auto mqB = quality::analyzeMusicalQuality(
                resB.korg_style, &resB.map_report, &resB.source_uasf);
            if (!writeText(vRoot / "musical_quality_faithful.json", quality::formatMusicalQualityJson(mqB)) ||
                !writeText(vRoot / "musical_quality_faithful.md", quality::formatMusicalQualityMarkdown(mqB))) {
                return 1;
            }

            // Optional standalone --analyze-musical-quality sidecar if also requested.
            if (!analyzeQualityArg.empty()) {
                fs::path aJson, aMd;
                if (!resolveAnalyzeOutputPaths(analyzeQualityArg, aJson, aMd)) return 1;
                if (!writeText(aJson, quality::formatMusicalQualityJson(mqB)) ||
                    !writeText(aMd, quality::formatMusicalQualityMarkdown(mqB))) {
                    return 1;
                }
            }

            // Step 7-8: Opt-in Mode B Enhancement (ONLY when --enhance recommended is explicitly passed).
            std::optional<quality::EnhanceResult> enhC;
            std::optional<quality::MusicalQualityReport> mqC;
            std::optional<quality::MusicalQualityDelta> deltaBC;
            std::string shaC;
            uint32_t candidateHardViolations = 0;

            if (enhanceRecommended) {
                auto enhOptC = quality::EnhanceOptions::recommended();
                {
                    intelligence::SemanticAnalyzeOptions semOptC{};
                    const auto semC = intelligence::analyzeMusicalSemantics(
                        resB.source_uasf, &resB.korg_style, &resB.map_report, semOptC);
                    enhOptC.genre_evidence = intelligence::genreEvidenceFrom(semC);
                }
                enhC = quality::enhanceStyle(
                    resB.korg_style, enhOptC, &resB.map_report, &resB.source_uasf);
                if (!enhC->ok) {
                    std::cerr << "Mode B enhancement failed (rolled back): " << enhC->error << "\n";
                    return 2;
                }
                const auto wC = write(enhC->style);
                if (!wC.ok) {
                    std::cerr << "Mode B SMF write failed: " << wC.error << "\n";
                    return 2;
                }
                const auto pC = parse(wC.bytes);
                const std::vector<std::string> errsC =
                    pC.ok ? validate(pC.style) : std::vector<std::string>{pC.error};
                if (!errsC.empty()) {
                    std::cerr << "Mode B SMF validation failed: " << errsC.front() << "\n";
                    return 2;
                }

                const fs::path candCDir = vRoot / "candidate_c_enhanced";
                fs::create_directories(candCDir, vec);
                if (vec) {
                    std::cerr << "cannot create candidate_c_enhanced directory: " << vec.message() << "\n";
                    return 1;
                }

                if (!writeBundleMid(candCDir / "converted.mid", wC.bytes)) return 1;
                shaC = manifest_detail::sha256Hex(wC.bytes.data(), wC.bytes.size());

                const std::string enhJson = quality::formatEnhancementAuditJson(*enhC);
                const std::string enhMd = quality::formatEnhancementAuditMarkdown(*enhC);
                if (!writeText(candCDir / "enhancement_actions.json", enhJson) ||
                    !writeText(candCDir / "enhancement_actions.md", enhMd)) {
                    return 1;
                }

                std::vector<ArtifactEntry> cArtifacts = {
                    {"smf", "converted.mid", static_cast<uint64_t>(wC.bytes.size()), shaC},
                    {"enhancement_actions_json", "enhancement_actions.json",
                     static_cast<uint64_t>(enhJson.size()), manifest_detail::sha256Hex(enhJson)},
                    {"enhancement_actions_md", "enhancement_actions.md",
                     static_cast<uint64_t>(enhMd.size()), manifest_detail::sha256Hex(enhMd)}
                };
                const std::string cManifest = formatEnhancedManifestJson(
                    baseStyleName, resB.manifest.input_sha256, resB.written_mid_sha256, *enhC, cArtifacts);
                if (!writeText(candCDir / "manifest.json", cManifest)) return 1;

                mqC = quality::analyzeMusicalQuality(enhC->style, &resB.map_report, &resB.source_uasf);
                if (!writeText(vRoot / "musical_quality_enhanced.json", quality::formatMusicalQualityJson(*mqC)) ||
                    !writeText(vRoot / "musical_quality_enhanced.md", quality::formatMusicalQualityMarkdown(*mqC))) {
                    return 1;
                }

                deltaBC = quality::compareMusicalQuality(mqB, *mqC);
                if (!writeText(vRoot / "comparison_b_vs_c.md",
                               formatComparisonBvsCMd(baseStyleName, mqB, *mqC, *deltaBC, *enhC,
                                                      resB.written_mid_sha256, shaC))) {
                    return 1;
                }
            }

            // Step 9: Proposed Production Acceptance Gate (Grade A / B / C / D / U).
            const quality::MusicalQualityReport* targetMq = enhanceRecommended && mqC.has_value() ? &(*mqC) : &mqB;
            const auto offlineEv = quality::buildOfflineAcceptanceEvidence(
                baseStyleName, resB.manifest, targetMq, enhanceRecommended, candidateHardViolations);
            const auto acceptance = quality::evaluateAcceptanceGate(offlineEv, listeningRecord);
            if (!writeText(vRoot / "acceptance_report.json", quality::formatAcceptanceReportJson(acceptance)) ||
                !writeText(vRoot / "acceptance_report.md", quality::formatAcceptanceReportMd(acceptance))) {
                return 1;
            }

            // Step 10: Offline-Only Hardware Session Staging (ZERO hardware writes, ZERO CoreMIDI/USB).
            const fs::path stageDir = vRoot / "hardware_session_staging";
            fs::create_directories(stageDir, vec);
            if (vec) {
                std::cerr << "cannot create hardware_session_staging directory: " << vec.message() << "\n";
                return 1;
            }

            const std::string editSheetSha =
                manifest_detail::sha256Hex(resB.map_report.style_edit_sheet_md);
            std::ostringstream shaSums;
            shaSums << resB.written_mid_sha256 << "  ../candidate_b_faithful/converted.mid\n";
            shaSums << editSheetSha << "  style_edit_sheet.md\n";
            if (enhanceRecommended) {
                shaSums << shaC << "  ../candidate_c_enhanced/converted.mid\n";
            }
            if (!writeText(stageDir / "SHA256SUMS.txt", shaSums.str()) ||
                !writeText(stageDir / "style_edit_sheet.md", resB.map_report.style_edit_sheet_md) ||
                !writeText(stageDir / "OPERATOR_PREP_NOTES.md",
                           formatOperatorPrepNotesMd(baseStyleName, enhanceRecommended,
                                                     resB.written_mid_sha256, shaC)) ||
                !writeText(stageDir / "LISTENING_RECORD_TEMPLATE.json",
                           quality::formatListeningRecordTemplateJson(
                               baseStyleName, acceptance.candidate_label,
                               enhanceRecommended ? shaC : resB.written_mid_sha256))) {
                return 1;
            }

            // Top-level 10-step summary tying all artifacts together.
            std::string valSummaryMd = formatValidationSummaryMd(
                baseStyleName, resB.manifest, mqB, enhanceRecommended,
                mqC.has_value() ? &(*mqC) : nullptr,
                deltaBC.has_value() ? &(*deltaBC) : nullptr,
                enhC.has_value() ? &(*enhC) : nullptr,
                acceptance, resB.written_mid_sha256, shaC);

            // GAP-P6-05: Support --p5-mode / --p5-target / --p5-intelligence-report cleanly in --validation-bundle!
            if (p5Config.enabled) {
                const auto& targetProf = intelligence::targetCapabilityProfile(p5Config.target);
                intelligence::SemanticAnalyzeOptions semOpt{};
                semOpt.target_platform = p5Config.target;
                const auto p5Sem = intelligence::analyzeMusicalSemantics(
                    resB.source_uasf, &resB.korg_style, &resB.map_report, semOpt);

                intelligence::ContextSoundMatchOptions csmOpt{};
                csmOpt.target_platform = p5Config.target;
                csmOpt.enabled = false;
                const auto p5Csm = intelligence::matchSoundsInContext(
                    p5Sem, targetProf, opt.sounds, opt.target_sound_catalog, csmOpt);

                intelligence::ReorchestrateOptions roOpt{};
                roOpt.mode = p5Config.mode;
                roOpt.target_platform = p5Config.target;
                roOpt.locked_channels = p5Config.locked_channels;
                roOpt.context_sounds = &p5Csm;
                const auto p5Re = intelligence::reorchestrateForTarget(
                    resB.korg_style, resB.map_report, p5Sem, targetProf, roOpt);

                std::optional<intelligence::CandidateGateDecision> p5Gate;
                intelligence::QualityIntelligenceReport p5Qi;
                const Style* p5FinalStyle = &resB.korg_style;
                std::string p5GateStr = "BASELINE_MODE_A";
                std::string p5EffMode = intelligence::arrangementModeName(intelligence::ArrangementMode::ModeA_Faithful);
                if (p5Config.mode == intelligence::ArrangementMode::ModeA_Faithful) {
                    p5Qi = intelligence::evaluateQualityIntelligence(
                        resB.korg_style, resB.map_report, targetProf,
                        intelligence::ArrangementMode::ModeA_Faithful,
                        &resB.korg_style, p5Config.locked_channels, nullptr, nullptr, &p5Sem);
                } else {
                    p5Gate = intelligence::evaluateCandidateAcceptance(
                        resB.korg_style, resB.map_report, p5Re, targetProf, {}, nullptr,
                        p5Config.locked_channels, nullptr, &p5Sem);
                    if (p5Gate->accepted) {
                        p5FinalStyle = &p5Re.style;
                        p5Qi = p5Gate->candidate_report;
                        p5GateStr = "ACCEPTED";
                        p5EffMode = intelligence::arrangementModeName(p5Re.effective_mode);
                    } else {
                        p5FinalStyle = &resB.korg_style;
                        p5Qi = p5Gate->baseline_report;
                        p5GateStr = "REJECTED_FALLBACK_TO_MODE_A";
                        p5EffMode = intelligence::arrangementModeName(intelligence::ArrangementMode::ModeA_Faithful);
                    }
                }

                const std::string nonPa5xNotice =
                    (p5Config.target != intelligence::TargetPlatformId::KorgPa5X)
                        ? ("TARGET_CAPABILITY_PLAN_ONLY — PA5X_SMF0_FORMAT_EXPORTED: Capability profile evaluated for " +
                           targetProf.display_name + "; exported SMF0 remains Korg Pa5X marker format.")
                        : "";

                auto writeP5BundleDir = [&](const fs::path& dst) -> bool {
                    std::error_code pec;
                    if (fs::exists(dst, pec) && !fs::is_directory(dst, pec)) return false;
                    fs::create_directories(dst, pec);
                    if (pec) return false;
                    if (!writeText(dst / "semantic_analysis.json", intelligence::formatSemanticAnalysisJson(p5Sem)) ||
                        !writeText(dst / "semantic_analysis.md", intelligence::formatSemanticAnalysisMd(p5Sem)) ||
                        !writeText(dst / "context_sound_match.json", intelligence::formatContextSoundMatchJson(p5Csm)) ||
                        !writeText(dst / "context_sound_match.md", intelligence::formatContextSoundMatchMd(p5Csm)) ||
                        !writeText(dst / "reorchestration_audit.json", intelligence::formatReorchestrationAuditJson(p5Re)) ||
                        !writeText(dst / "quality_intelligence.json", intelligence::formatQualityIntelligenceJson(p5Qi)) ||
                        !writeText(dst / "quality_intelligence.md", intelligence::formatQualityIntelligenceMd(p5Qi))) {
                        return false;
                    }
                    if (p5Gate.has_value()) {
                        std::ostringstream gs;
                        gs << "# Phase 5 Candidate Gate Summary\n\n";
                        gs << "- **Requested Mode:** `" << intelligence::arrangementModeName(p5Config.mode) << "`\n";
                        gs << "- **Effective Mode:** `" << p5EffMode << "`\n";
                        gs << "- **Target Profile:** `" << targetProf.key << "`\n";
                        if (!nonPa5xNotice.empty()) gs << "- **Target Export Notice:** `" << nonPa5xNotice << "`\n";
                        gs << "- **Gate Decision:** `" << p5GateStr << "`\n";
                        gs << "- **Layer 2 Musical Delta:** `" << fmtSigned2(p5Gate->musical_delta) << "`\n";
                        gs << "- **Layer 3 Target Delta:** `" << fmtSigned2(p5Gate->target_delta) << "`\n";
                        gs << "- **Identity Preservation:** `" << fmtUnsigned2(p5Gate->identity_preservation_score) << "`\n";
                        gs << "- **Epistemic Lock:** `hardwareVerified: false` | `l3Status: NOT_TESTED` | `Layer 4: NOT_TESTED`\n";
                        for (const auto& r : p5Gate->rejection_reasons) gs << "- **Rejection Reason:** " << r << "\n";
                        if (!writeText(dst / "candidate_gate_summary.md", gs.str())) return false;
                    }
                    return true;
                };

                if (!writeP5BundleDir(vRoot / "p5_intelligence")) return 1;
                if (p5Config.report_dir.has_value() && !writeP5BundleDir(*p5Config.report_dir)) return 1;

                if (p5Config.mode != intelligence::ArrangementMode::ModeA_Faithful) {
                    const auto wP5 = write(*p5FinalStyle);
                    if (!wP5.ok) return 2;
                    const auto pP5 = parse(wP5.bytes);
                    if (!pP5.ok || !validate(pP5.style).empty()) return 2;
                    const fs::path p5CandDir = vRoot / "candidate_c_p5";
                    fs::create_directories(p5CandDir, vec);
                    if (vec || !writeBundleMid(p5CandDir / "converted.mid", wP5.bytes)) return 1;
                    const std::string p5MidSha = manifest_detail::sha256Hex(wP5.bytes.data(), wP5.bytes.size());
                    valSummaryMd += "\n## Phase 5 Musical Intelligence Candidate\n\n";
                    valSummaryMd += "- **Requested Mode:** `" + std::string(intelligence::arrangementModeName(p5Config.mode)) + "`\n";
                    valSummaryMd += "- **Effective Mode:** `" + p5EffMode + "` (`" + p5GateStr + "`)\n";
                    valSummaryMd += "- **Target Profile:** `" + targetProf.key + "`\n";
                    if (!nonPa5xNotice.empty()) {
                        valSummaryMd += "- **Target Export Notice:** `" + nonPa5xNotice + "`\n";
                    }
                    valSummaryMd += "- **Phase 5 Candidate SMF SHA-256:** `" + p5MidSha + "` (`candidate_c_p5/converted.mid`)\n";
                    valSummaryMd += "- **Phase 5 Intelligence Reports:** `p5_intelligence/`\n";
                } else {
                    valSummaryMd += "\n## Phase 5 Musical Intelligence Audit\n\n";
                    valSummaryMd += "- **Mode:** `ModeA_Faithful` (`BASELINE_MODE_A`)\n";
                    valSummaryMd += "- **Target Profile:** `" + targetProf.key + "`\n";
                    if (!nonPa5xNotice.empty()) {
                        valSummaryMd += "- **Target Export Notice:** `" + nonPa5xNotice + "`\n";
                    }
                    valSummaryMd += "- **Phase 5 Intelligence Reports:** `p5_intelligence/`\n";
                }
            }

            if (!writeText(vRoot / "VALIDATION_SUMMARY.md", valSummaryMd)) {
                return 1;
            }

            std::cout << "Wrote validation bundle " << vRoot.string()
                      << " | Grade: " << quality::acceptanceGradeDisplay(acceptance.grade)
                      << " (" << acceptance.criteria_status << ")"
                      << " | hardwareVerified=" << (acceptance.hardware_verified ? "true" : "false") << "\n";
            return 0;
        }

        const bool needValidationCapture = !analyzeQualityArg.empty();
        const auto res = convertOneStyle(
            fs::path(input), opt, optRecord,
            output.empty() ? std::nullopt : std::optional<fs::path>(output),
            outBundleDir.empty() ? std::nullopt : std::optional<fs::path>(outBundleDir),
            reportPath.empty() ? std::nullopt : std::optional<fs::path>(reportPath),
            templatePath.empty() ? std::nullopt : std::optional<fs::path>(templatePath),
            dumpSoundMapPath.empty() ? std::nullopt : std::optional<fs::path>(dumpSoundMapPath),
            styleEditSheetPath.empty() ? std::nullopt : std::optional<fs::path>(styleEditSheetPath),
            manifestPath.empty() ? std::nullopt : std::optional<fs::path>(manifestPath),
            unresolvedReportPath.empty() ? std::nullopt : std::optional<fs::path>(unresolvedReportPath),
            false,
            enhanceRecommended,
            needValidationCapture,
            p5Config.enabled ? &p5Config : nullptr,
            fidelityLedgerPath.empty() ? std::nullopt : std::optional<fs::path>(fidelityLedgerPath),
            overwriteFlag,
            corrConfig.enabled ? &corrConfig : nullptr);
        if (res.exit_code != 0) return res.exit_code;

        if (!analyzeQualityArg.empty() && res.has_validation_data) {
            fs::path aJson, aMd;
            if (!resolveAnalyzeOutputPaths(analyzeQualityArg, aJson, aMd)) return 1;
            const auto mq = quality::analyzeMusicalQuality(
                res.korg_style, &res.map_report, &res.source_uasf);
            if (!writeText(aJson, quality::formatMusicalQualityJson(mq)) ||
                !writeText(aMd, quality::formatMusicalQualityMarkdown(mq))) {
                return 1;
            }
            std::cout << "Wrote musical quality report " << aJson.string()
                      << " & " << aMd.string() << "\n";
        }
        return 0;
    }

    // ── Batch Directory Conversion Mode ──
    std::error_code ec;
    const fs::path inRoot(batchDir);
    const fs::path outRoot(outDir);
    if (!fs::exists(inRoot, ec) || !fs::is_directory(inRoot, ec)) {
        std::cerr << "batch input directory does not exist or is not a directory: " << batchDir << "\n";
        return 1;
    }
    if (fs::exists(outRoot, ec) && !fs::is_directory(outRoot, ec)) {
        std::cerr << "batch output path exists and is not a directory: " << outDir << "\n";
        return 1;
    }
    // Safe overwrite & source-protection guard (P6-M4):
    // Refuse if outRoot equals or is inside inRoot, OR if outRoot already contains prior batch outputs
    // unless --allow-overwrite is explicitly passed!
    {
        auto normalizePath = [](const fs::path& p) -> fs::path {
            std::error_code nec;
            const fs::path canon = fs::weakly_canonical(p, nec);
            if (!nec && !canon.empty()) return canon.lexically_normal();
            std::error_code aec;
            const fs::path abs = fs::absolute(p, aec);
            return (!aec && !abs.empty()) ? abs.lexically_normal() : p.lexically_normal();
        };
        auto pathComponents = [](const fs::path& p) {
            std::vector<fs::path> parts;
            for (const auto& part : p) {
                if (part.empty() || part == ".") continue;
                parts.push_back(part);
            }
            return parts;
        };
        const auto inParts  = pathComponents(normalizePath(inRoot));
        const auto outParts = pathComponents(normalizePath(outRoot));
        bool outInsideIn = !inParts.empty() && outParts.size() >= inParts.size();
        for (size_t i = 0; outInsideIn && i < inParts.size(); ++i) {
            if (outParts[i] != inParts[i]) outInsideIn = false;
        }
        if (outInsideIn) {
            std::cerr << "refused: batch --out-dir must not equal or be inside --batch-dir (source protection)\n";
            return 1;
        }
        if (!allowOverwrite && fs::exists(outRoot, ec)) {
            if (fs::exists(outRoot / "batch_summary.json", ec) ||
                fs::exists(outRoot / "batch_manifest.json", ec) ||
                fs::exists(outRoot / "BATCH_SUMMARY.md", ec)) {
                std::cerr << "refused: batch output directory already contains prior conversion output ("
                          << outRoot.string() << "); choose a new directory or pass --allow-overwrite\n";
                return 1;
            }
        }
    }
    fs::create_directories(outRoot, ec);
    if (ec) {
        std::cerr << "cannot create batch output directory " << outDir << ": " << ec.message() << "\n";
        return 1;
    }

    std::vector<std::pair<std::string, fs::path>> discovered;
    std::vector<BatchUnsupportedFile> unsupportedFound;
    auto collectEntry = [&](const fs::directory_entry& de) {
        std::error_code eec;
        if (de.is_symlink(eec)) return;
        if (!de.is_regular_file(eec)) return;
        const fs::path rel = fs::relative(de.path(), inRoot, eec);
        if (eec) return;
        if (isYamahaStyleExtension(de.path())) {
            discovered.emplace_back(rel.generic_string(), de.path());
        } else {
            const std::string fname = de.path().filename().string();
            // Skip dotfiles like .DS_Store from noise; record explicit unsupported user files!
            if (!fname.empty() && fname[0] != '.') {
                BatchUnsupportedFile uf{};
                uf.input_relative_path = rel.generic_string();
                uf.extension = toLowerAscii(de.path().extension().string());
                uf.reason = "Unsupported file format for Yamaha style batch conversion (expected .sty/.prs/.sst/.bcs/.pcs/.fps)";
                unsupportedFound.push_back(std::move(uf));
            }
        }
    };
    if (flatBatch) {
        for (const auto& de : fs::directory_iterator(inRoot, ec)) collectEntry(de);
    } else {
        for (const auto& de : fs::recursive_directory_iterator(inRoot, fs::directory_options::skip_permission_denied, ec)) {
            collectEntry(de);
        }
    }
    if (ec) {
        std::cerr << "error scanning batch input directory " << batchDir << ": " << ec.message() << "\n";
        return 1;
    }
    std::sort(discovered.begin(), discovered.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    std::sort(unsupportedFound.begin(), unsupportedFound.end(),
              [](const auto& a, const auto& b) { return a.input_relative_path < b.input_relative_path; });
    if (discovered.empty()) {
        std::cerr << "no Yamaha style files (.sty/.prs/.sst/.bcs/.pcs/.fps) found in " << batchDir << "\n";
        return 1;
    }

    BatchManifest batch{};
    batch.options = optRecord;
    batch.total_files = static_cast<uint32_t>(discovered.size());
    batch.skipped_unsupported_count = static_cast<uint32_t>(unsupportedFound.size());
    batch.unsupported_files = std::move(unsupportedFound);
    if (p5Config.enabled) {
        const auto& targetProf = intelligence::targetCapabilityProfile(p5Config.target);
        batch.p5_enabled = true;
        batch.p5_requested_mode = intelligence::arrangementModeName(p5Config.mode);
        batch.p5_target_platform = targetProf.key;
        if (p5Config.target != intelligence::TargetPlatformId::KorgPa5X) {
            batch.output_format = "TARGET_CAPABILITY_PLAN_ONLY — PA5X_SMF0_FORMAT_EXPORTED";
            batch.p5_target_export_notice =
                "TARGET_CAPABILITY_PLAN_ONLY — PA5X_SMF0_FORMAT_EXPORTED: Capability profile evaluated for " +
                targetProf.display_name + "; exported SMF0 remains Korg Pa5X marker format.";
        }
    }

    std::set<std::string> usedStems;
    for (const auto& [relStr, fullPath] : discovered) {
        std::string stem;
        if (!sanitizeBatchStem(fs::path(relStr), stem)) {
            BatchItemSummary item{};
            item.input_relative_path = relStr;
            item.ok = false;
            item.error = "rejected unsafe relative path stem";
            ++batch.failed;
            batch.items.push_back(std::move(item));
            continue;
        }
        std::string uniqueStem = stem;
        for (int suffix = 2; !usedStems.insert(uniqueStem).second; ++suffix) {
            uniqueStem = stem + "_" + std::to_string(suffix);
        }

        const fs::path itemDir = outRoot / uniqueStem;
        if (!allowOverwrite && fs::exists(itemDir, ec)) {
            BatchItemSummary item{};
            item.input_relative_path = relStr;
            item.output_subdir = uniqueStem;
            item.ok = false;
            item.error = "refused to overwrite existing output directory (pass --allow-overwrite to replace)";
            ++batch.failed;
            batch.items.push_back(std::move(item));
            continue;
        }

        Phase5CliConfig itemP5 = p5Config;
        if (itemP5.enabled && itemP5.report_dir.has_value()) {
            itemP5.report_dir = *p5Config.report_dir / uniqueStem;
        }

        const auto res = convertOneStyle(
            fullPath, opt, optRecord,
            std::nullopt,
            itemDir,
            std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
            true,
            enhanceRecommended,
            false,
            itemP5.enabled ? &itemP5 : nullptr,
            std::nullopt,
            false,
            corrConfig.enabled ? &corrConfig : nullptr,
            uniqueStem);

        BatchItemSummary item{};
        item.input_relative_path = relStr;
        item.output_subdir = uniqueStem;
        item.input_size_bytes = res.manifest.input_size_bytes;
        item.input_sha256 = res.manifest.input_sha256;
        item.ok = (res.exit_code == 0 && res.manifest.ok);
        item.error = res.manifest.error;
        item.elements_exported = res.manifest.elements_exported;
        item.warning_count = static_cast<uint32_t>(res.manifest.warnings.size() + res.manifest.reader_warnings.size());
        if (itemP5.enabled) {
            item.p5_requested_mode = res.manifest.p5_requested_mode.empty()
                                         ? std::string(intelligence::arrangementModeName(itemP5.mode))
                                         : res.manifest.p5_requested_mode;
            item.p5_effective_mode = res.manifest.p5_effective_mode;
            item.p5_gate_decision = res.manifest.p5_gate_decision;
        }

        for (const auto& tr : res.manifest.track_resolutions) {
            if (quality::isResolvedMatchStatus(tr.status)) {
                ++item.resolved_tracks;
            } else if (tr.status == "UNSUPPORTED" || tr.status == "UNSUPPORTED_ARTICULATION") {
                ++item.unsupported_tracks;
            } else {
                ++item.unresolved_tracks;
            }
        }
        batch.total_unresolved_tracks += item.unresolved_tracks + item.unsupported_tracks;

        if (item.ok) {
            ++batch.succeeded;
            item.manifest_relative_path = uniqueStem + "/manifest.json";
        } else {
            ++batch.failed;
            // Record failure manifest cleanly inside subdir so every batch entry is auditable.
            std::error_code dec;
            fs::create_directories(itemDir, dec);
            if (!dec && writeText(itemDir / "manifest.json", formatConversionManifestJson(res.manifest))) {
                item.manifest_relative_path = uniqueStem + "/manifest.json";
            }
        }
        batch.items.push_back(std::move(item));
    }

    // Legacy batch_manifest.json keeps strict non-P5 backward compatibility; batch_summary.json always includes unsupportedFiles.
    if (!writeText(outRoot / "batch_manifest.json", formatBatchManifestJson(batch, batch.p5_enabled))) return 1;
    if (!writeText(outRoot / "batch_summary.json", formatBatchManifestJson(batch, true))) return 1;
    if (!writeText(outRoot / "BATCH_SUMMARY.md", formatBatchSummaryMd(batch))) return 1;

    std::cout << "Batch conversion complete: " << batch.succeeded << "/" << batch.total_files
              << " succeeded, " << batch.failed << " failed, "
              << batch.skipped_unsupported_count << " skipped unsupported, "
              << batch.total_unresolved_tracks << " unresolved/unsupported tracks\n"
              << "Summary: " << (outRoot / "BATCH_SUMMARY.md").string() << "\n"
              << "Manifest: " << (outRoot / "batch_summary.json").string() << "\n";

    if (batch.failed > 0) return 2;
    if (strictBatch && batch.total_unresolved_tracks > 0) return 2;
    return 0;
}
