// Mission NF-12A Stream 3 (Section 4) Regression Suite:
//   - Exhaustive 8-category opaque-field classification (VerifiedInvariant, StyleSpecific,
//     ElementSpecific, CvSpecific, TrackSpecific, ResourceSpecific, OsSpecific, Unknown)
//   - Fail-closed enforcement across ALL 10 unsafe template assumption families
//   - strict=false hardening & non-disableable NATIVE_SOUND_WRITE_HOLD
//   - Pipeline diagnostic surfacing (StgBuildResult, NativeStgBridgeResult, resource_manifest.json,
//     CLI aiarranger-convert, StyleConverterController)
//   - Locale determinism and zero local host path leaks in compatibility reports.

#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/sff1_route.h"
#include "importers/sff1/sff1_mapper.h"
#include "importers/sff1/sff1_reader.h"
#include "media/panative/canonical_style.h"
#include "media/panative/ccr_canonical_stg_bridge.h"
#include "media/panative/kst_builders.h"
#include "media/panative/root_tree.h"
#include "media/panative/stg_native_writer.h"
#include "media/panative/stg_template_audit.h"
#include "media/panative/stg_validator.h"
#include "ui/studio/style_converter_controller.h"

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <locale>
#include <set>
#include <string>
#include <vector>

using namespace ai_arranger;
using namespace ai_arranger::exporters::korg;
using namespace ai_arranger::media::panative;
using namespace ai_arranger::ui::studio;
namespace fs = std::filesystem;

namespace {

int g_passes = 0;
int g_failures = 0;

#define CHECK(name, expr) do { \
    if (!(expr)) { \
        std::fprintf(stderr, "  FAIL: %s (line %d)\n", (name), __LINE__); \
        ++g_failures; \
    } else { \
        std::printf("  PASS: %s\n", (name)); \
        ++g_passes; \
    } \
} while (0)

struct GroupingPunct : std::numpunct<char> {
    char do_thousands_sep() const override { return ','; }
    std::string do_grouping() const override { return "\1"; }
};

bool containsLocalHostPathLeak(const std::string& text) {
    const std::string homePrefix = std::string("/") + "Users" + "/";
    const std::string homePrefixLower = std::string("/") + "users" + "/";
    const std::string bareUsers = std::string("Users") + "/";
    const std::string scratchPrefix = std::string("/") + "tmp" + "/";
    return text.find(homePrefix) != std::string::npos ||
           text.find(homePrefixLower) != std::string::npos ||
           text.find(bareUsers) != std::string::npos ||
           text.find(scratchPrefix) != std::string::npos;
}

std::string completeUniformCv1ChordTableXml() {
    return "    <CHORD_TABLE>\n"
           "      <Aug cv=\"1\" /><Aug7 cv=\"1\" /><Augmaj7 cv=\"1\" />\n"
           "      <Dim cv=\"1\" /><Dim7 cv=\"1\" /><Dimmaj7 cv=\"1\" />\n"
           "      <Dom7 cv=\"1\" /><Dom7b5 cv=\"1\" /><Dom7sus4 cv=\"1\" />\n"
           "      <Maj cv=\"1\" /><Maj6 cv=\"1\" /><Maj7 cv=\"1\" /><Maj7b5 cv=\"1\" /><Maj7sus4 cv=\"1\" />\n"
           "      <MajNo3 cv=\"1\" /><MajNo3No5 cv=\"1\" /><Majb5 cv=\"1\" />\n"
           "      <Min cv=\"1\" /><Min6 cv=\"1\" /><Min7 cv=\"1\" /><Min7b5 cv=\"1\" /><Minmaj7 cv=\"1\" />\n"
           "      <Sus2 cv=\"1\" /><Sus4 cv=\"1\" />\n"
           "    </CHORD_TABLE>\n  ";
}

bool replaceFirst(std::string& text, const std::string& from, const std::string& to) {
    const auto pos = text.find(from);
    if (pos == std::string::npos) {
        return false;
    }
    text.replace(pos, from.size(), to);
    return true;
}

roottree::Node* findChild(roottree::Node& n, const std::string& name) {
    for (auto& c : n.children) {
        if (c.name == name) {
            return &c;
        }
    }
    return nullptr;
}

roottree::Node* findStyleClipBranch(roottree::Node& root) {
    auto* mainSsn = findChild(root, "Main.ssn");
    if (!mainSsn) {
        return nullptr;
    }
    auto* songScn = findChild(*mainSsn, "SongStyle1.scn");
    if (!songScn) {
        return nullptr;
    }
    for (auto& c : songScn->children) {
        if (c.kind == roottree::Node::Branch && c.name.size() > 4u &&
            c.name.compare(c.name.size() - 4u, 4u, ".stc") == 0) {
            return &c;
        }
    }
    return nullptr;
}

roottree::Node* findStyleSession(roottree::Node& root) {
    auto* stc = findStyleClipBranch(root);
    return stc ? findChild(*stc, "Main.ssn") : nullptr;
}

CanonicalStyle makeCleanCanonicalStyle() {
    CanonicalStyle s;
    s.identity = "NF12A_Minimal";
    s.provenance = "SYNTHETIC_NF12A";
    s.source = SourceKind::Synthetic;
    s.tempoBpm = 120.0;
    s.defaultMeter = {4, 4};
    s.ppqn = 384;

    auto populateElem = [&](size_t idx, bool loop) {
        auto& el = s.elements[idx];
        el.present = true;
        el.meter = {4, 4};
        el.bars = 1;
        el.loopStart = 0;
        el.loopEnd = 1536;
        el.loop = loop;
        el.oneShot = !loop;

        CanonicalCv cv;
        cv.cvIndex = 1;
        cv.referenceRoot = 0;
        cv.referenceChord = "Major7";

        CanonicalTrack bass;
        bass.role = 1;
        bass.sound.bankMsb = 121;
        bass.sound.bankLsb = 0;
        bass.sound.program = 33;
        bass.sound.selectionKnown = true;
        CanonicalEvent bn;
        bn.kind = EventKind::Note;
        bn.tick = 0;
        bn.duration = 384;
        bn.channel = 9;
        bn.pitch = 36;
        bn.velocity = 100;
        bass.events.push_back(bn);

        CanonicalTrack drum;
        drum.role = 2;
        drum.sound.bankMsb = 120;
        drum.sound.bankLsb = 0;
        drum.sound.program = 0;
        drum.sound.selectionKnown = true;
        CanonicalEvent dn;
        dn.kind = EventKind::Note;
        dn.tick = 0;
        dn.duration = 192;
        dn.channel = 10;
        dn.pitch = 36;
        dn.velocity = 110;
        drum.events.push_back(dn);

        cv.tracks.push_back(std::move(bass));
        cv.tracks.push_back(std::move(drum));
        el.cvs.push_back(std::move(cv));
    };

    populateElem(0u, false); // Intro1 (oneShot)
    populateElem(3u, true);  // Var1 (loop)
    return s;
}

std::string mutateTree(const std::string& baseBytes, const std::function<void(roottree::Node&)>& fn) {
    auto tree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
    if (!tree.ok) {
        return {};
    }
    fn(tree.root);
    std::string out;
    std::string err;
    if (!roottree::write(tree.root, out, err)) {
        return {};
    }
    return out;
}

bool insertBefore(std::string& xml, const std::string& marker, const std::string& snippet) {
    const auto pos = xml.find(marker);
    if (pos == std::string::npos) {
        return false;
    }
    xml.insert(pos, snippet);
    return true;
}

bool replaceChordTableBlock(std::string& xml, const std::string& replacement) {
    const auto start = xml.find("<CHORD_TABLE>");
    const auto end = xml.find("</CHORD_TABLE>");
    if (start == std::string::npos || end == std::string::npos || end < start) {
        return false;
    }
    const std::string closeTag = "</CHORD_TABLE>";
    xml.replace(start, (end + closeTag.size()) - start, replacement);
    return true;
}

bool hasBlockedFamily(const StgTemplateCompatibilityReport& rep, StgAssumptionFamily fam) {
    return std::find(rep.blockedFamilies.begin(), rep.blockedFamilies.end(), fam) != rep.blockedFamilies.end();
}

void assertBlocked(const std::string& label,
                   const std::string& mutatedTemplate,
                   const CanonicalStyle& style,
                   StgAssumptionFamily expectedFamily) {
    const auto rep = auditStgTemplateCompatibility(mutatedTemplate, style);
    const auto patchStrict = patchStgTemplate(mutatedTemplate, style, /*strict=*/true);
    const auto patchNonStrict = patchStgTemplate(mutatedTemplate, style, /*strict=*/false);

    NativeStgBridgeOptions opts;
    opts.templateBytes = mutatedTemplate;
    const auto bridgeRes = exportCanonicalStyleToNativeStg(style, opts);

    const bool ok =
        !mutatedTemplate.empty() &&
        rep.audited &&
        !rep.compatible &&
        rep.totalBlocked() > 0u &&
        hasBlockedFamily(rep, expectedFamily) &&
        !patchStrict.ok() && patchStrict.bytes.empty() &&
        !patchNonStrict.ok() && patchNonStrict.bytes.empty() &&
        !bridgeRes.ok() && bridgeRes.stgBytes.empty() &&
        bridgeRes.templateCompatibility.audited && !bridgeRes.templateCompatibility.compatible;

    CHECK(label.c_str(), ok);
}

void testPositiveCompatibleTemplateAndAll8Categories() {
    std::printf("\n[Suite 1] Clean Compatible Minimal Synthetic Template & 8-Category Classification\n");

    const CanonicalStyle style = makeCleanCanonicalStyle();
    const auto base = buildStructuralStg(style);
    CHECK("Baseline structural .stg builds cleanly", base.ok() && validateStgBytes(base.bytes).ok());

    // Enrich baseline with verified-compatible optional metadata across all domains:
    //   - StageDescription: matching Tempo=120, Signature=4/4, neutral Track9Params..Track10Params
    //   - StyleClip: matching Tempo bpm=120
    //   - Var1/Bass: Loop length=1 number=0, uniform CV1-only CHORD_TABLE, neutral ORIGINAL_CHORD/CV1,
    //                neutral OriginalKey, KeyRange enabled=0, KeyLow=0, KeyHigh=127, Pitch transposition=0,
    //                standard tick-0 GM System On reset header
    //   - Intro1/Bass: Loop length=1 number=1 (oneShot)
    const std::string richCompatible = mutateTree(base.bytes, [](roottree::Node& root) {
        if (auto* stage = findChild(root, "StageDescription.xml")) {
            (void)insertBefore(stage->payload, "</PARAMS>",
                               "    <Track9Params fxGroup=\"0\" mute=\"0\" />\n"
                               "    <Track10Params fxGroup=\"0\" mute=\"0\" />\n  ");
        }
        if (auto* sess = findStyleSession(root)) {
            if (auto* var1 = findChild(*sess, "Var1.scn")) {
                if (auto* bass = findChild(*var1, "Bass.pdc")) {
                    if (auto* cd = findChild(*bass, "ClipDescription.xml")) {
                        (void)insertBefore(cd->payload, "</PARAMS>",
                                           "    <ORIGINAL_CHORD>\n"
                                           "      <CV1 root=\"C\" chord=\"Major7\" />\n"
                                           "    </ORIGINAL_CHORD>\n"
                                           "    <OriginalKey root1=\"0\" mode1=\"Maj\" />\n"
                                           "    <Pitch transposition=\"0\" />\n"
                                           "    <KeyRange enabled=\"0\" />\n"
                                           "    <KeyLow value=\"0\" />\n"
                                           "    <KeyHigh value=\"127\" />\n  ");
                    }
                    if (auto* mid = findChild(*bass, "Main.mid")) {
                        auto h = build::detail::head(true, 120u);
                        build::detail::select(h, {121, 0, 33});
                        h.push_back({0u, 6, std::string("\xf0\x05\x7e\x7f\x09\x01\xf7", 7u)});
                        mid->payload = build::detail::smf(1u, {build::detail::track(h, 1536u),
                                                               build::detail::notesTrack({}, 1536u)});
                    }
                }
            }
        }
    });

    const auto rep = auditStgTemplateCompatibility(richCompatible, style);
    CHECK("Rich compatible minimal template audits COMPATIBLE with 0 blocks",
          rep.audited && rep.compatible && rep.templateInspectionCompleted && !rep.sourceValidationFailed &&
              rep.totalBlocked() == 0u && !rep.hardwareVerified && rep.l3Status == "NOT_TESTED" &&
              rep.nativeSoundWriteHoldActive);
    CHECK("All non-Unknown NF-12A categories populated accurately on clean template",
          rep.verifiedInvariantCount > 0u &&
              rep.styleSpecificCount > 0u &&
              rep.elementSpecificCount > 0u &&
              rep.cvSpecificCount > 0u &&
              rep.trackSpecificCount > 0u &&
              rep.resourceSpecificCount > 0u &&
              rep.osSpecificCount > 0u &&
              rep.unknownCount == 0u);
    CHECK("Standard tick-0 GM System On header classified compatible and counted in SysEx telemetry",
          rep.sysexTotalCount == 1u && rep.sysexKorg7fCount == 0u && rep.sysexKorg3fCount == 0u &&
              rep.sysexSubtypeCounts.count("gm1_system_on") == 1u &&
              rep.sysexSubtypeCounts.at("gm1_system_on") == 1u);

    const auto patchRes = patchStgTemplate(richCompatible, style, /*strict=*/true);
    CHECK("patchStgTemplate succeeds on rich compatible template and validates cleanly",
          patchRes.ok() && validateStgBytes(patchRes.bytes).ok() &&
              patchRes.templateCompatibility.compatible);

    NativeStgBridgeOptions opts;
    opts.templateBytes = richCompatible;
    const auto bridgeRes = exportCanonicalStyleToNativeStg(style, opts);
    CHECK("exportCanonicalStyleToNativeStg succeeds and embeds templateCompatibility into resourceManifestJson",
          bridgeRes.ok() && validateStgBytes(bridgeRes.stgBytes).ok() &&
              bridgeRes.templateCompatibility.compatible &&
              bridgeRes.resourceManifestJson.find("\"templateCompatibility\":{\"audited\":true,\"compatible\":true") !=
                  std::string::npos);

    // Determinism across non-classic global locale and zero host path leaks.
    const std::string jsonClassic = formatTemplateCompatibilityJson(rep);
    const std::string textClassic = formatTemplateCompatibilityText(rep);
    const std::locale origLoc = std::locale();
    std::locale::global(std::locale(origLoc, new GroupingPunct));
    const std::string jsonGrouped = formatTemplateCompatibilityJson(rep);
    const std::string textGrouped = formatTemplateCompatibilityText(rep);
    std::locale::global(origLoc);
    CHECK("Compatibility JSON/text formatters are locale-deterministic with zero local host path leaks",
          jsonClassic == jsonGrouped && textClassic == textGrouped &&
              !containsLocalHostPathLeak(jsonClassic) &&
              !containsLocalHostPathLeak(textClassic));
}

void testAll10UnsafeTemplateAssumptionFamilies() {
    std::printf("\n[Suite 2] Fail-Closed Rejection Across ALL 10 Unsafe Template Assumption Families\n");

    const CanonicalStyle style = makeCleanCanonicalStyle();
    const auto base = buildStructuralStg(style);
    CHECK("Baseline built for 10-family mutation suite", base.ok());

    // ── Family 1: Stage Tempo / Time Signature ──
    assertBlocked(
        "Family 1a: StageDescription.xml Tempo=90 vs 120 BPM rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            (void)replaceFirst(findChild(root, "StageDescription.xml")->payload,
                               "<Tempo value=\"120\" />", "<Tempo value=\"90\" />");
        }),
        style, StgAssumptionFamily::StageTempoSignature);

    assertBlocked(
        "Family 1b: StageDescription.xml Signature=3/4 vs 4/4 rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            (void)replaceFirst(findChild(root, "StageDescription.xml")->payload,
                               "<Signature value=\"4/4\" />", "<Signature value=\"3/4\" />");
        }),
        style, StgAssumptionFamily::StageTempoSignature);

    assertBlocked(
        "Family 1c: StyleClip ClipDescription.xml Tempo bpm=140 vs 120 rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findStyleClipBranch(root), "ClipDescription.xml");
            (void)replaceFirst(cd->payload, "<Tempo bpm=\"120\" />", "<Tempo bpm=\"140\" />");
        }),
        style, StgAssumptionFamily::StageTempoSignature);

    assertBlocked(
        "Family 1d: Var1 SceneDescription.xml TimeSignature 3/4 vs 4/4 rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* sd = findChild(*findChild(*findStyleSession(root), "Var1.scn"), "SceneDescription.xml");
            const auto pos = sd->payload.find("numerator=\"4\"");
            sd->payload.replace(pos, 13u, "numerator=\"3\"");
        }),
        style, StgAssumptionFamily::StageTempoSignature);

    // ── Family 2: Sync / Initialization ──
    assertBlocked(
        "Family 2a: StageDescription.xml Setupscene scene=2 rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* stage = findChild(root, "StageDescription.xml");
            const auto pos = stage->payload.find("scene=\"1\"");
            stage->payload.replace(pos, 9u, "scene=\"2\"");
        }),
        style, StgAssumptionFamily::SyncInitialization);

    assertBlocked(
        "Family 2b: StageDescription.xml Setupclip rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            (void)insertBefore(findChild(root, "StageDescription.xml")->payload, "</PARAMS>",
                               "    <Setupclip scene=\"1\" track=\"9\" />\n  ");
        }),
        style, StgAssumptionFamily::SyncInitialization);

    assertBlocked(
        "Family 2c: StyleClip Initial/Sync rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findStyleClipBranch(root), "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>",
                               "    <Initial styleelement=\"Var2\" variation=\"2\" />\n  ");
        }),
        style, StgAssumptionFamily::SyncInitialization);

    assertBlocked(
        "Family 2d: Track PadClip Sync attribute rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>", "    <Sync start=\"2\" sync=\"1\" />\n  ");
        }),
        style, StgAssumptionFamily::SyncInitialization);

    assertBlocked(
        "Family 2e: Populated NextScenes startup transition link rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* sd = findChild(*findChild(root, "Main.ssn"), "SessionDescription.xml");
            const auto pos = sd->payload.find("<NextScenes />");
            sd->payload.replace(pos, 14u, "<NextScenes Scene1=\"2\" />");
        }),
        style, StgAssumptionFamily::SyncInitialization);

    // ── Family 3: Per-Element Loop / Start / Pattern / TimeStretching ──
    assertBlocked(
        "Family 3a: Loop@length=4 mismatching canonical bars=1 rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)replaceFirst(cd->payload, "<Loop length=\"1\" number=\"0\" />", "<Loop length=\"4\" number=\"0\" />");
        }),
        style, StgAssumptionFamily::ElementLoopStartPattern);

    assertBlocked(
        "Family 3b: Loop@number=1 on looping Var1 rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)replaceFirst(cd->payload, "<Loop length=\"1\" number=\"0\" />", "<Loop length=\"1\" number=\"1\" />");
        }),
        style, StgAssumptionFamily::ElementLoopStartPattern);

    assertBlocked(
        "Family 3c: Non-zero Start@fineSlide=12 rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            const auto pos = cd->payload.find("fineSlide=\"0\"");
            cd->payload.replace(pos, 13u, "fineSlide=\"12\"");
        }),
        style, StgAssumptionFamily::ElementLoopStartPattern);

    assertBlocked(
        "Family 3d: Non-unity TimeStretching 2/1 rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            const auto pos = cd->payload.find("numerator=\"1\"");
            cd->payload.replace(pos, 13u, "numerator=\"2\"");
        }),
        style, StgAssumptionFamily::ElementLoopStartPattern);

    assertBlocked(
        "Family 3e: Unverified Pattern@type rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>", "    <Pattern type=\"2\" />\n  ");
        }),
        style, StgAssumptionFamily::ElementLoopStartPattern);

    // ── Family 4: CHORD_TABLE ──
    assertBlocked(
        "Family 4a: Non-uniform CHORD_TABLE routing Min@cv=2 rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)replaceChordTableBlock(cd->payload,
                                         "<CHORD_TABLE>\n"
                                         "      <Maj cv=\"1\" />\n"
                                         "      <Min cv=\"2\" />\n"
                                         "    </CHORD_TABLE>");
        }),
        style, StgAssumptionFamily::ChordTable);

    assertBlocked(
        "Family 4b: Empty CHORD_TABLE rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)replaceChordTableBlock(cd->payload, "<CHORD_TABLE />");
        }),
        style, StgAssumptionFamily::ChordTable);

    // ── Family 5: Extra CV2..CV6 Topology & Selection ──
    assertBlocked(
        "Family 5a: ORIGINAL_CHORD/CV2 present when source is CV1-only rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>",
                               "    <ORIGINAL_CHORD>\n"
                               "      <CV1 root=\"0\" chord=\"Maj\" />\n"
                               "      <CV2 root=\"0\" chord=\"Min\" />\n"
                               "    </ORIGINAL_CHORD>\n  ");
        }),
        style, StgAssumptionFamily::ExtraCvTopology);

    assertBlocked(
        "Family 5b: Extra populated CV2 SMF track (track index 2) inside Main.mid rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* mid = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"), "Main.mid");
            auto h = build::detail::head(true, 120u);
            build::detail::select(h, {121, 0, 33});
            const std::vector<build::Note> cv1Notes = {{0u, 384u, 36u, 100u}};
            const std::vector<build::Note> ghostCv2Notes = {{0u, 384u, 48u, 90u}};
            mid->payload = build::detail::smf(
                1u, {build::detail::track(h, 1536u),
                     build::detail::notesTrack(cv1Notes, 1536u),
                     build::detail::notesTrack(ghostCv2Notes, 1536u)});
        }),
        style, StgAssumptionFamily::ExtraCvTopology);

    assertBlocked(
        "Family 5c: Extra CV2 leaf inside track clip rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* bass = findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc");
            bass->children.push_back(build::detail::leaf("CV2.xml", "<PARAMS />"));
        }),
        style, StgAssumptionFamily::ExtraCvTopology);

    // ── Family 6: Harmonic & Key-Range Parameters ──
    assertBlocked(
        "Family 6a: Contradicting OriginalKey G Min vs C Maj rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>", "    <OriginalKey root1=\"G\" mode1=\"Min\" />\n  ");
        }),
        style, StgAssumptionFamily::HarmonicKeyRange);

    assertBlocked(
        "Family 6b: Non-zero Pitch transposition=+5 rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>", "    <Pitch transposition=\"5\" />\n  ");
        }),
        style, StgAssumptionFamily::HarmonicKeyRange);

    assertBlocked(
        "Family 6c: Restrictive KeyRange enabled=1 rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>", "    <KeyRange enabled=\"1\" />\n  ");
        }),
        style, StgAssumptionFamily::HarmonicKeyRange);

    assertBlocked(
        "Family 6d: Unverified NTT / WrapAroundDegree / GuitarMode rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>",
                               "    <NTT value=\"2\" />\n"
                               "    <WrapAroundDegree value=\"5\" />\n"
                               "    <GuitarMode value=\"1\" />\n  ");
        }),
        style, StgAssumptionFamily::HarmonicKeyRange);

    assertBlocked(
        "Family 6e: StyleClip ChordFollow & LimitKeyRange rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findStyleClipBranch(root), "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>",
                               "    <ChordFollow value=\"1\" />\n"
                               "    <LimitKeyRange bass=\"1\" />\n  ");
        }),
        style, StgAssumptionFamily::HarmonicKeyRange);

    // ── Family 7: Track Routing & Per-Track Settings ──
    assertBlocked(
        "Family 7a: StageDescription.xml Track9Params mute=1 (patched Bass muted) rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            (void)insertBefore(findChild(root, "StageDescription.xml")->payload, "</PARAMS>",
                               "    <Track9Params fxGroup=\"0\" mute=\"1\" />\n  ");
        }),
        style, StgAssumptionFamily::TrackRoutingAndSettings);

    assertBlocked(
        "Family 7b: StageDescription.xml Track9Params fxGroup=2 rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            (void)insertBefore(findChild(root, "StageDescription.xml")->payload, "</PARAMS>",
                               "    <Track9Params fxGroup=\"2\" mute=\"0\" />\n  ");
        }),
        style, StgAssumptionFamily::TrackRoutingAndSettings);

    assertBlocked(
        "Family 7c: StyleClip BassParams trackroute override rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findStyleClipBranch(root), "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>",
                               "    <BassParams trackroute=\"4\" />\n  ");
        }),
        style, StgAssumptionFamily::TrackRoutingAndSettings);

    assertBlocked(
        "Family 7d: Non-baseline EQSetting highGain=6 on patched track rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            const auto pos = cd->payload.find("highGain=\"0\"");
            cd->payload.replace(pos, 12u, "highGain=\"6\"");
        }),
        style, StgAssumptionFamily::TrackRoutingAndSettings);

    assertBlocked(
        "Family 7e: Unpatched idle Perc track with ghost notes inside Var1 rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* var1 = findChild(*findStyleSession(root), "Var1.scn");
            auto perc = build::padClipTree({120, 0, 0}, {{0u, 192u, 60u, 90u}}, 1u, 120u);
            var1->children.push_back(build::detail::branch("Perc.pdc", std::move(perc.children)));
            auto* sd = findChild(*var1, "SceneDescription.xml");
            (void)insertBefore(sd->payload, "<PARAMS>",
                               "  <RESOURCE name=\"Perc.pdc\" track=\"3\" type=\"PadClip\" />\n  ");
        }),
        style, StgAssumptionFamily::TrackRoutingAndSettings);

    // ── Family 8: Retained Korg F0 42 7F/3F SysEx Inside Patched MIDI Leaves ──
    {
        const std::string sx7f = mutateTree(base.bytes, [](roottree::Node& root) {
            auto* mid = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"), "Main.mid");
            auto h = build::detail::head(true, 120u);
            build::detail::select(h, {121, 0, 33});
            h.push_back({0u, 6, std::string("\xf0\x04\x42\x7f\x01\xf7", 6u)});
            mid->payload = build::detail::smf(1u, {build::detail::track(h, 1536u),
                                                   build::detail::notesTrack({}, 1536u)});
        });
        assertBlocked("Family 8a: Retained Korg F0 42 7F SysEx on patched track rejected fail-closed",
                      sx7f, style, StgAssumptionFamily::RetainedKorgSysex);
        const auto rep7f = auditStgTemplateCompatibility(sx7f, style);
        CHECK("Family 8a: SysEx subtype telemetry counts korg_42_7f_sub01 == 1",
              rep7f.sysexKorg7fCount == 1u && rep7f.sysexTotalCount == 1u &&
                  rep7f.sysexSubtypeCounts.count("korg_42_7f_sub01") == 1u &&
                  rep7f.sysexSubtypeCounts.at("korg_42_7f_sub01") == 1u);
    }
    {
        const std::string sx3f = mutateTree(base.bytes, [](roottree::Node& root) {
            auto* mid = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"), "Main.mid");
            auto h = build::detail::head(true, 120u);
            build::detail::select(h, {121, 0, 33});
            h.push_back({0u, 6, std::string("\xf0\x04\x42\x3f\x0a\xf7", 6u)});
            mid->payload = build::detail::smf(1u, {build::detail::track(h, 1536u),
                                                   build::detail::notesTrack({}, 1536u)});
        });
        assertBlocked("Family 8b: Retained Korg F0 42 3F SysEx on patched track rejected fail-closed",
                      sx3f, style, StgAssumptionFamily::RetainedKorgSysex);
        const auto rep3f = auditStgTemplateCompatibility(sx3f, style);
        CHECK("Family 8b: SysEx subtype telemetry counts korg_42_3f_sub0a == 1",
              rep3f.sysexKorg3fCount == 1u && rep3f.sysexTotalCount == 1u &&
                  rep3f.sysexSubtypeCounts.count("korg_42_3f_sub0a") == 1u &&
                  rep3f.sysexSubtypeCounts.at("korg_42_3f_sub0a") == 1u);
    }

    // ── Family 9: Embedded Pad / KeyboardSet / MFX / Resource State & HOLD ──
    assertBlocked(
        "Family 9a: Populated ghost notes inside embedded PadSet1/Pad1.pdc rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* pad1 = findChild(*findChild(*findChild(root, "Main.ssn"), "PadSet1.scn"), "Pad1.pdc");
            auto* mid = findChild(*pad1, "Main.mid");
            auto h = build::detail::head(true, 120u);
            build::detail::select(h, {121, 0, 0});
            mid->payload = build::detail::smf(1u, {build::detail::track(h, 1536u),
                                                   build::detail::notesTrack({{0u, 384u, 60u, 100u}}, 1536u)});
        }),
        style, StgAssumptionFamily::EmbeddedResourcesAndHold);

    assertBlocked(
        "Family 9b: Unverified KeyboardProcessing inside embedded KbdSet1.scn/.ksc rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* kbd1 = findChild(*findChild(*findChild(root, "Main.ssn"), "KbdSet1.scn"), "Keyboard1.ksc");
            auto* cd = findChild(*kbd1, "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>",
                               "    <KeyboardProcessing bassinversion=\"1\" />\n  ");
        }),
        style, StgAssumptionFamily::EmbeddedResourcesAndHold);

    assertBlocked(
        "Family 9c: Non-empty StyleClip MFX.mid CC/SysEx state rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* mfx = findChild(*findStyleClipBranch(root), "MFX.mid");
            auto h = build::detail::head(false, 0u);
            h.push_back({0u, 6, std::string("\xf0\x04\x42\x7f\x02\xf7", 6u)});
            mfx->payload = build::detail::smf(0u, {build::detail::track(h, 0u)});
        }),
        style, StgAssumptionFamily::EmbeddedResourcesAndHold);

    assertBlocked(
        "Family 9d: StageDescription.xml LiveSetLink binding rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            (void)insertBefore(findChild(root, "StageDescription.xml")->payload, "<PARAMS>",
                               "  <LiveSetLink button=\"1\" scene1=\"1\" track1=\"9\" />\n  ");
        }),
        style, StgAssumptionFamily::EmbeddedResourcesAndHold);

    assertBlocked(
        "Family 9e: NATIVE_SOUND_WRITE_HOLD User bank in embedded KbdSet1 rejected even with strict=false",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* kbd1 = findChild(*findChild(*findChild(root, "Main.ssn"), "KbdSet1.scn"), "Keyboard1.ksc");
            auto* lower = findChild(*findChild(*findChild(*kbd1, "Main.ssn"), "RTTracks.scn"), "Lower.plc");
            auto* mid = findChild(*lower, "Main.mid");
            auto h = build::detail::head(false, 0u);
            build::detail::select(h, {121, 64, 0});
            mid->payload = build::detail::smf(0u, {build::detail::track(h, 0u)});
        }),
        style, StgAssumptionFamily::EmbeddedResourcesAndHold);

    assertBlocked(
        "Family 9f: NATIVE_SOUND_WRITE_HOLD comment+entity obfuscated PCM/SAMPLE.KSF rejected even with strict=false",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* bass = findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc");
            bass->children.push_back(
                build::detail::leaf("Obfuscated.xml", "<PARAMS><ref>P&#67;M<!--x-->/SAMPLE&#46;KSF</ref></PARAMS>"));
        }),
        style, StgAssumptionFamily::EmbeddedResourcesAndHold);

    // ── Family 10: Unknown Extensions, Populated Idle Scenes, & strict=false Hardening ──
    assertBlocked(
        "Family 10a: Populated ghost Var2.scn absent from CanonicalStyle rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* var2 = findChild(*findStyleSession(root), "Var2.scn");
            auto ghostBass = build::padClipTree({121, 0, 33}, {{0u, 384u, 40u, 95u}}, 1u, 120u);
            var2->children.push_back(build::detail::branch("Bass.pdc", std::move(ghostBass.children)));
            auto* sd = findChild(*var2, "SceneDescription.xml");
            (void)insertBefore(sd->payload, "<PARAMS>",
                               "  <RESOURCE name=\"Bass.pdc\" track=\"1\" type=\"PadClip\" />\n  ");
        }),
        style, StgAssumptionFamily::UnknownExtensionsAndScenes);

    {
        const std::string unkLeaf = mutateTree(base.bytes, [](roottree::Node& root) {
            auto* bass = findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc");
            bass->children.push_back(build::detail::leaf("CustomVendorExt.xml", "<PARAMS custom=\"1\" />"));
        });
        assertBlocked("Family 10b: Unknown container leaf outside verified allowlist classified Unknown & rejected",
                      unkLeaf, style, StgAssumptionFamily::UnknownExtensionsAndScenes);
        const auto unkRep = auditStgTemplateCompatibility(unkLeaf, style);
        CHECK("Family 10b: Unknown category count >= 1 on unrecognized container leaf",
              unkRep.unknownCount >= 1u && unkRep.blockedUnverifiedOpaqueCount >= 1u);
    }

    {
        const std::string unkAttr = mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            const auto pos = cd->payload.find("trim=\"99\"");
            cd->payload.replace(pos, 9u, "trim=\"99\" unverifiedExtAttr=\"42\"");
        });
        assertBlocked("Family 10c: Unknown XML attribute outside verified allowlist classified Unknown & rejected",
                      unkAttr, style, StgAssumptionFamily::UnknownExtensionsAndScenes);
        const auto attrRep = auditStgTemplateCompatibility(unkAttr, style);
        CHECK("Family 10c: Unknown category count >= 1 on unrecognized XML attribute",
              attrRep.unknownCount >= 1u && attrRep.blockedUnverifiedOpaqueCount >= 1u);
    }
}

fs::path makeTempWorkDir(const char* tag) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path d = fs::temp_directory_path() /
                       (std::string("aiarr_nf12a_") + tag + "_" +
                        std::to_string(static_cast<long>(::getpid())) + "_" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d, ec);
    return d;
}

std::string slurpString(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) {
        return {};
    }
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

bool writeStringFile(const fs::path& p, const std::string& data) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) {
        return false;
    }
    if (!data.empty()) {
        f.write(data.data(), static_cast<std::streamsize>(data.size()));
    }
    f.close();
    return static_cast<bool>(f);
}

size_t countDirEntries(const fs::path& dir) {
    size_t count = 0u;
    std::error_code ec;
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) {
        return 0u;
    }
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        ++count;
    }
    return count;
}

struct CliResult {
    int exitCode = -1;
    std::string stdoutText;
    std::string stderrText;
};

CliResult runConvertCli(const std::vector<std::string>& args, const fs::path& logDir) {
    CliResult res;
    const fs::path outLog = logDir / "out.txt";
    const fs::path errLog = logDir / "err.txt";
    std::vector<std::string> argvStorage;
    argvStorage.emplace_back(CONVERT_BIN);
    for (const auto& a : args) {
        argvStorage.push_back(a);
    }
    std::vector<char*> argvPtrs;
    for (auto& s : argvStorage) {
        argvPtrs.push_back(s.data());
    }
    argvPtrs.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid == 0) {
        const int fdOut = ::open(outLog.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        const int fdErr = ::open(errLog.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fdOut >= 0) {
            ::dup2(fdOut, STDOUT_FILENO);
            ::close(fdOut);
        }
        if (fdErr >= 0) {
            ::dup2(fdErr, STDERR_FILENO);
            ::close(fdErr);
        }
        ::execv(CONVERT_BIN, argvPtrs.data());
        ::_exit(127);
    }
    if (pid > 0) {
        int status = 0;
        if (::waitpid(pid, &status, 0) == pid && WIFEXITED(status)) {
            res.exitCode = WEXITSTATUS(status);
        }
        res.stdoutText = slurpString(outLog);
        res.stderrText = slurpString(errLog);
    }
    std::error_code ec;
    fs::remove(outLog, ec);
    fs::remove(errLog, ec);
    return res;
}

void testCliAndGuiDiagnosticsSurfacing() {
    std::printf("\n[Suite 3] CLI, GUI Controller, & resource_manifest.json Compatibility Surfacing\n");

    const fs::path work = makeTempWorkDir("pipeline");
    const fs::path logDir = work / "logs";
    fs::create_directories(logDir);
    const fs::path styPath = fs::path(REPO_DIR) / "fixtures" / "synthetic" / "SYNTH_FULL_SFF2.sty";

    // Build clean structural baseline for SYNTH_FULL_SFF2.sty via CLI first.
    const fs::path outBase = work / "base";
    const auto rBase = runConvertCli({styPath.string(), "--format", "stg", "--dest", outBase.string()}, logDir);
    const std::string baseStg = slurpString(outBase / "SYNTH_FULL_SFF2.stg");
    CHECK("CLI baseline .stg created for SYNTH_FULL_SFF2.sty", rBase.exitCode == 0 && !baseStg.empty());

    // 1. CLI + resource_manifest.json with clean compatible template
    const fs::path goodTpl = work / "good_tpl.stg";
    CHECK("Write clean compatible template", writeStringFile(goodTpl, baseStg));
    const fs::path outGood = work / "out_good";
    const auto rGood = runConvertCli(
        {styPath.string(), "--format", "stg", "--stg-template", goodTpl.string(),
         "--emit-resource-manifest", "--dest", outGood.string()},
        logDir);
    const std::string manJson = slurpString(outGood / "SYNTH_FULL_SFF2.resource_manifest.json");
    CHECK("CLI clean template succeeds, prints TemplateCompatibility: COMPATIBLE, embeds audit into resource_manifest.json",
          rGood.exitCode == 0 &&
              rGood.stdoutText.find("TemplateCompatibility: COMPATIBLE") != std::string::npos &&
              manJson.find("\"templateCompatibility\":{\"audited\":true,\"compatible\":true,\"templateInspectionCompleted\":true,\"sourceValidationFailed\":false") != std::string::npos &&
              manJson.find("\"VerifiedInvariant\":") != std::string::npos &&
              manJson.find("\"OsSpecific\":") != std::string::npos &&
              !containsLocalHostPathLeak(manJson));

    // 2. CLI fail-closed with unsafe CHORD_TABLE template (Family 4)
    const std::string badChordBytes = mutateTree(baseStg, [](roottree::Node& root) {
        auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                             "ClipDescription.xml");
        (void)replaceChordTableBlock(cd->payload, "<CHORD_TABLE><Maj cv=\"1\" /><Min cv=\"2\" /></CHORD_TABLE>");
    });
    const fs::path badTpl = work / "bad_chord_tpl.stg";
    CHECK("Write unsafe CHORD_TABLE template", writeStringFile(badTpl, badChordBytes));
    const fs::path outBadCli = work / "out_bad_cli";
    const auto rBad = runConvertCli(
        {styPath.string(), "--format", "stg", "--stg-template", badTpl.string(), "--dest", outBadCli.string()},
        logDir);
    CHECK("CLI rejects unsafe CHORD_TABLE template fail-closed with Family4_ChordTable diagnostic and ZERO files written",
          rBad.exitCode != 0 &&
              countDirEntries(outBadCli) == 0u &&
              rBad.stderrText.find("TemplateCompatibility: BLOCKED") != std::string::npos &&
              rBad.stderrText.find("Family4_ChordTable") != std::string::npos &&
              rBad.stderrText.find("UNSAFE_TEMPLATE_CHORD_TABLE") != std::string::npos);

    // 3. StyleConverterController (GUI backend) surfaces exact blocked family and writes ZERO files
    StyleConverterController ctl;
    const fs::path outBadGui = work / "out_bad_gui";
    StyleConvertRequest req;
    req.source_path = styPath;
    req.output_dir = outBadGui;
    req.output_format = ExportOutputFormat::NativePa5xStg;
    req.stg_template_path = badTpl;
    const auto snap = ctl.exportNativeStg(req);
    CHECK("GUI controller rejects unsafe template fail-closed and surfaces Family4_ChordTable in snapshot & summary report",
          snap.finished && !snap.ok &&
              snap.status == ExportStatus::Rejected &&
              snap.output_stg_path.empty() &&
              countDirEntries(outBadGui) == 0u &&
              snap.template_compatibility_audited &&
              !snap.template_compatibility_ok &&
              std::find(snap.template_blocked_families.begin(), snap.template_blocked_families.end(),
                        "Family4_ChordTable") != snap.template_blocked_families.end() &&
              snap.summary_report_text.find("Family4_ChordTable") != std::string::npos &&
              !containsLocalHostPathLeak(snap.template_compatibility_json));

    std::error_code ec;
    fs::remove_all(work, ec);
}

void testRound1ReviewP1Regressions() {
    std::printf("\n[Suite 4] Round-1 Cross-Model Review Regressions (P1-1 through P1-6)\n");

    const CanonicalStyle style = makeCleanCanonicalStyle();
    const auto base = buildStructuralStg(style);
    CHECK("R1: baseline structural .stg built", base.ok());

    // ── P1-1: CHORD_TABLE completeness & uniqueness ──
    assertBlocked(
        "R1 P1-1a: partial <Maj cv=1/>-only CHORD_TABLE rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)replaceChordTableBlock(cd->payload, "<CHORD_TABLE><Maj cv=\"1\" /></CHORD_TABLE>");
        }),
        style, StgAssumptionFamily::ChordTable);

    assertBlocked(
        "R1 P1-1b: duplicate chord entry inside CHORD_TABLE rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            std::string tbl = completeUniformCv1ChordTableXml();
            (void)replaceFirst(tbl, "<Sus4 cv=\"1\" />", "<Maj cv=\"1\" /><Sus4 cv=\"1\" />");
            (void)replaceChordTableBlock(cd->payload, tbl);
        }),
        style, StgAssumptionFamily::ChordTable);

    assertBlocked(
        "R1 P1-1c: duplicate <CHORD_TABLE> blocks rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>", completeUniformCv1ChordTableXml());
        }),
        style, StgAssumptionFamily::ChordTable);

    // ── P1-2: Mandatory exact-once Tempo, Signature, and PARAMS ──
    assertBlocked(
        "R1 P1-2a: missing <Tempo> in StageDescription.xml rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            (void)replaceFirst(findChild(root, "StageDescription.xml")->payload, "<Tempo value=\"120\" />", "");
        }),
        style, StgAssumptionFamily::StageTempoSignature);

    assertBlocked(
        "R1 P1-2b: missing <Signature> in StageDescription.xml rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            (void)replaceFirst(findChild(root, "StageDescription.xml")->payload, "<Signature value=\"4/4\" />", "");
        }),
        style, StgAssumptionFamily::StageTempoSignature);

    assertBlocked(
        "R1 P1-2c: missing <PARAMS> in StageDescription.xml rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* stage = findChild(root, "StageDescription.xml");
            stage->payload =
                "<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"yes\"?>\n"
                "<STAGE type=\"1\" version=\"1\" release=\"2\">\n"
                "  <RESOURCE mainsessionname=\"Main.ssn\" />\n"
                "</STAGE>\n";
        }),
        style, StgAssumptionFamily::StageTempoSignature);

    assertBlocked(
        "R1 P1-2d: duplicate <Tempo> in StageDescription.xml rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            (void)insertBefore(findChild(root, "StageDescription.xml")->payload, "</PARAMS>",
                               "    <Tempo value=\"120\" />\n  ");
        }),
        style, StgAssumptionFamily::StageTempoSignature);

    assertBlocked(
        "R1 P1-2e: missing <Tempo> in StyleClip ClipDescription.xml rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findStyleClipBranch(root), "ClipDescription.xml");
            (void)replaceFirst(cd->payload, "<Tempo bpm=\"120\" />", "");
        }),
        style, StgAssumptionFamily::StageTempoSignature);

    assertBlocked(
        "R1 P1-2f: missing <PARAMS> in StyleClip ClipDescription.xml rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findStyleClipBranch(root), "ClipDescription.xml");
            cd->payload =
                "<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"yes\"?>\n"
                "<CLIP type=\"StyleClip\" version=\"0\" release=\"7\">\n"
                "  <RESOURCE name=\"Main.ssn\" complement=\"MFX.mid\" />\n"
                "</CLIP>\n";
        }),
        style, StgAssumptionFamily::StageTempoSignature);

    assertBlocked(
        "R1 P1-2g: duplicate <Tempo> in StyleClip ClipDescription.xml rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findStyleClipBranch(root), "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>", "    <Tempo bpm=\"120\" />\n  ");
        }),
        style, StgAssumptionFamily::StageTempoSignature);

    // ── P1-3: Zero child elements / unexpected text on allowlisted scalar XML nodes ──
    assertBlocked(
        "R1 P1-3a: <Tempo value=120><Unknown override=1/></Tempo> in StageDescription rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            (void)replaceFirst(findChild(root, "StageDescription.xml")->payload,
                               "<Tempo value=\"120\" />",
                               "<Tempo value=\"120\"><Unknown override=\"1\" /></Tempo>");
        }),
        style, StgAssumptionFamily::StageTempoSignature);

    assertBlocked(
        "R1 P1-3b: <Tempo value=120>extra</Tempo> unexpected text in StageDescription rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            (void)replaceFirst(findChild(root, "StageDescription.xml")->payload,
                               "<Tempo value=\"120\" />",
                               "<Tempo value=\"120\">extra</Tempo>");
        }),
        style, StgAssumptionFamily::StageTempoSignature);

    assertBlocked(
        "R1 P1-3c: <Tempo bpm=120><Unknown override=1/></Tempo> in StyleClip rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findStyleClipBranch(root), "ClipDescription.xml");
            (void)replaceFirst(cd->payload,
                               "<Tempo bpm=\"120\" />",
                               "<Tempo bpm=\"120\"><Unknown override=\"1\" /></Tempo>");
        }),
        style, StgAssumptionFamily::StageTempoSignature);

    assertBlocked(
        "R1 P1-3d: <Signature value=4/4><Nested/></Signature> rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            (void)replaceFirst(findChild(root, "StageDescription.xml")->payload,
                               "<Signature value=\"4/4\" />",
                               "<Signature value=\"4/4\"><Nested /></Signature>");
        }),
        style, StgAssumptionFamily::StageTempoSignature);

    assertBlocked(
        "R1 P1-3e: <Loop length=1 number=0>unexpected</Loop> rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)replaceFirst(cd->payload, "<Loop length=\"1\" number=\"0\" />",
                               "<Loop length=\"1\" number=\"0\">unexpected</Loop>");
        }),
        style, StgAssumptionFamily::ElementLoopStartPattern);

    assertBlocked(
        "R1 P1-3f: child element inside CHORD_TABLE entry <Maj cv=1><X/></Maj> rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            std::string tbl = completeUniformCv1ChordTableXml();
            (void)replaceFirst(tbl, "<Maj cv=\"1\" />", "<Maj cv=\"1\"><X /></Maj>");
            (void)replaceChordTableBlock(cd->payload, tbl);
        }),
        style, StgAssumptionFamily::ChordTable);

    // ── P1-4: Distinct chord qualities in ORIGINAL_CHORD ──
    assertBlocked(
        "R1 P1-4a: ORIGINAL_CHORD/CV1 chord=Maj rejected against canonical Major7",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>",
                               "    <ORIGINAL_CHORD><CV1 root=\"C\" chord=\"Maj\" /></ORIGINAL_CHORD>\n  ");
        }),
        style, StgAssumptionFamily::HarmonicKeyRange);

    {
        CanonicalStyle majorTriadStyle = style;
        majorTriadStyle.elements[3u].cvs[0u].referenceChord = "Major";
        assertBlocked(
            "R1 P1-4b: ORIGINAL_CHORD/CV1 chord=Maj7 rejected against canonical Major triad",
            mutateTree(base.bytes, [](roottree::Node& root) {
                auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                     "ClipDescription.xml");
                (void)insertBefore(cd->payload, "</PARAMS>",
                                   "    <ORIGINAL_CHORD><CV1 root=\"C\" chord=\"Maj7\" /></ORIGINAL_CHORD>\n  ");
            }),
            majorTriadStyle, StgAssumptionFamily::HarmonicKeyRange);

        const std::string matchingTriad = mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>",
                               "    <ORIGINAL_CHORD><CV1 root=\"C\" chord=\"Maj\" /></ORIGINAL_CHORD>\n  ");
        });
        CHECK("R1 P1-4c: ORIGINAL_CHORD/CV1 chord=Maj accepted against canonical Major triad",
              auditStgTemplateCompatibility(matchingTriad, majorTriadStyle).compatible);
    }

    // ── P1-5: Sanitize/redact host-path-like strings across ALL diagnostics, errors, and manifests ──
    {
        const std::string hostPathTree = mutateTree(base.bytes, [](roottree::Node& root) {
            auto macBranch = build::detail::branch("mac", {build::detail::leaf("bad.pcg", "dummy")});
            auto usersBranch = build::detail::branch("Users", {std::move(macBranch)});
            root.children.push_back(std::move(usersBranch));
        });
        const auto valRaw = validateNativeStg(hostPathTree, /*enforceNativeSoundWriteHold=*/true);
        const auto valBridge = validateStgBytes(hostPathTree);
        const auto auditRep = auditStgTemplateCompatibility(hostPathTree, style);
        const auto auditJson = formatTemplateCompatibilityJson(auditRep);
        const auto auditText = formatTemplateCompatibilityText(auditRep);
        const auto patchRes = patchStgTemplate(hostPathTree, style, true);

        NativeStgBridgeOptions opts;
        opts.templateBytes = hostPathTree;
        opts.readOnlyInventory.push_back(
            {{121, 64, 1}, std::string("/") + "Users" + "/mac/private/slot"});
        const auto bridgeRes = exportCanonicalStyleToNativeStg(style, opts);

        bool allSanitized =
            !valRaw.ok() && !containsLocalHostPathLeak(valRaw.error) &&
            !valBridge.ok() && !containsLocalHostPathLeak(valBridge.error) &&
            !auditRep.compatible &&
            !containsLocalHostPathLeak(auditJson) &&
            !containsLocalHostPathLeak(auditText) &&
            !patchRes.ok() && !containsLocalHostPathLeak(patchRes.message) &&
            !bridgeRes.ok() && !containsLocalHostPathLeak(bridgeRes.message) &&
            !containsLocalHostPathLeak(bridgeRes.resourceManifestJson) &&
            !containsLocalHostPathLeak(bridgeRes.templateCompatibilityJson);
        for (const auto& f : auditRep.findings) {
            if (containsLocalHostPathLeak(f.path) || containsLocalHostPathLeak(f.valueSummary) ||
                containsLocalHostPathLeak(f.reason)) {
                allSanitized = false;
            }
        }
        for (const auto& br : auditRep.blockingReasons) {
            if (containsLocalHostPathLeak(br)) {
                allSanitized = false;
            }
        }
        CHECK("R1 P1-5: RootTree Users/mac/bad.pcg emits ZERO host-path leaks across validator, audit, patcher, bridge, and resource_manifest.json",
              allSanitized);
    }

    // ── P1-6: Unconditional NATIVE_SOUND_WRITE_HOLD inside validateNativeStg(bytes, false) ──
    {
        const std::string userBankStg = mutateTree(base.bytes, [](roottree::Node& root) {
            auto* mid = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"), "Main.mid");
            auto h = build::detail::head(true, 120u);
            build::detail::select(h, {121, 64, 0});
            mid->payload = build::detail::smf(1u, {build::detail::track(h, 1536u),
                                                   build::detail::notesTrack({}, 1536u)});
        });
        const auto vUserFalse = validateNativeStg(userBankStg, /*enforceNativeSoundWriteHold=*/false);
        CHECK("R1 P1-6a: validateNativeStg(bytes, false) unconditionally rejects User-bank MIDI select",
              !vUserFalse.ok() && vUserFalse.code == StgValidationCode::UserBankRejected);

        const std::string pcgArtifactStg = mutateTree(base.bytes, [](roottree::Node& root) {
            root.children.push_back(build::detail::leaf("USER01.PCG", "dummy"));
        });
        const auto vPcgFalse = validateNativeStg(pcgArtifactStg, /*enforceNativeSoundWriteHold=*/false);
        CHECK("R1 P1-6b: validateNativeStg(bytes, false) unconditionally rejects .PCG forbidden artifact",
              !vPcgFalse.ok() && vPcgFalse.code == StgValidationCode::UserBankRejected);

        const std::string obfKsfStg = mutateTree(base.bytes, [](roottree::Node& root) {
            auto* bass = findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc");
            bass->children.push_back(
                build::detail::leaf("Obf.xml", "<PARAMS><ref>P&#67;M<!--x-->/SAMPLE&#46;KSF</ref></PARAMS>"));
        });
        const auto vObfFalse = validateNativeStg(obfKsfStg, /*enforceNativeSoundWriteHold=*/false);
        CHECK("R1 P1-6c: validateNativeStg(bytes, false) unconditionally rejects entity+comment obfuscated PCM/SAMPLE.KSF",
              !vObfFalse.ok() && vObfFalse.code == StgValidationCode::UserBankRejected);
    }
}

void testRound2ReviewP1Regressions() {
    std::printf("\n[Suite 5] Round-2 Cross-Model Review Regressions (P1-1 through P1-3)\n");

    const CanonicalStyle style = makeCleanCanonicalStyle();
    const auto base = buildStructuralStg(style);
    CHECK("R2: baseline structural .stg built and compatible",
          base.ok() && auditStgTemplateCompatibility(base.bytes, style).compatible);

    // ── R2 P1-1: Mandatory exact-once CHORD_TABLE inside patched PadClip PARAMS ──
    {
        const std::string missingChordTableStg = mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)replaceChordTableBlock(cd->payload, "");
        });
        CHECK("R2 P1-1a: template with <CHORD_TABLE> removed remains structurally valid RootTree/STG",
              validateNativeStg(missingChordTableStg).ok());
        assertBlocked(
            "R2 P1-1a: missing <CHORD_TABLE> inside patched PadClip PARAMS rejected fail-closed",
            missingChordTableStg,
            style, StgAssumptionFamily::ChordTable);
    }

    // ── R2 P1-2: Explicit parsed Loop@number matching canonical playback mode ──
    assertBlocked(
        "R2 P1-2a: <Loop length=1/> missing number attribute on looping Var1 rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)replaceFirst(cd->payload, "<Loop length=\"1\" number=\"0\" />", "<Loop length=\"1\" />");
        }),
        style, StgAssumptionFamily::ElementLoopStartPattern);

    assertBlocked(
        "R2 P1-2b: <Loop length=1/> missing number attribute on one-shot Intro1 rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Intro1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)replaceFirst(cd->payload, "<Loop length=\"1\" number=\"1\" />", "<Loop length=\"1\" />");
        }),
        style, StgAssumptionFamily::ElementLoopStartPattern);

    assertBlocked(
        "R2 P1-2c: <Loop length=1 number=abc/> malformed number attribute rejected fail-closed",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)replaceFirst(cd->payload, "<Loop length=\"1\" number=\"0\" />",
                               "<Loop length=\"1\" number=\"abc\" />");
        }),
        style, StgAssumptionFamily::ElementLoopStartPattern);

    // ── R2 P1-3: Unconditional unified path redaction across ALL resource_manifest.json strings ──
    {
        CanonicalStyle userBankStyle = style;
        userBankStyle.elements[3u].cvs[0u].tracks[0u].sound.bankMsb = 121;
        userBankStyle.elements[3u].cvs[0u].tracks[0u].sound.bankLsb = 64;
        userBankStyle.elements[3u].cvs[0u].tracks[0u].sound.program = 1;

        const auto mLinux = resolveResourceDependencies(
            userBankStyle, {{{121, 64, 1}, "/home/alice/private"}});
        const std::string jLinux = formatManifestJson(mLinux);
        CHECK("R2 P1-3a: formatManifestJson unconditionally redacts Linux /home/alice/private in observedSlot",
              jLinux.find("/home/alice/private") == std::string::npos &&
                  jLinux.find("alice") == std::string::npos &&
                  jLinux.find("<redacted-path>") != std::string::npos);

        const auto mWin = resolveResourceDependencies(
            userBankStyle, {{{121, 64, 1}, "C:\\secret\\style.stg"}});
        const std::string jWin = formatManifestJson(mWin);
        CHECK("R2 P1-3b: formatManifestJson unconditionally redacts Windows C:\\secret\\style.stg in observedSlot",
              jWin.find("C:") == std::string::npos &&
                  jWin.find("secret") == std::string::npos &&
                  jWin.find("<redacted-path>") != std::string::npos);

        const std::vector<std::string> adversarialPaths = {
            "/srv/private/bank.pcg",
            "/opt/studio/secrets/style.stg",
            "~/Documents/private.stg",
            "file:///etc/passwd",
            "\\\\corp-nas\\share\\style.stg",
            "D:/private/demo.stg"
        };
        bool allAdversarialRedacted = true;
        for (const auto& p : adversarialPaths) {
            const auto mAdv = resolveResourceDependencies(userBankStyle, {{{121, 64, 1}, p}});
            const std::string jAdv = formatManifestJson(mAdv);
            if (jAdv.find("<redacted-path>") == std::string::npos ||
                jAdv.find("private") != std::string::npos ||
                jAdv.find("passwd") != std::string::npos ||
                jAdv.find("corp-nas") != std::string::npos ||
                jAdv.find("secrets") != std::string::npos ||
                jAdv.find("Documents") != std::string::npos) {
                allAdversarialRedacted = false;
            }
        }
        CHECK("R2 P1-3c: formatManifestJson redacts /srv, arbitrary POSIX, ~/, file://, UNC, and Windows drive paths",
              allAdversarialRedacted);

        const auto mPreserve = resolveResourceDependencies(
            userBankStyle, {{{121, 64, 1}, "caf\xc3\xa9 meter 4/4"}});
        const std::string jPreserve = formatManifestJson(mPreserve);
        CHECK("R2 P1-3d: formatManifestJson preserves valid UTF-8 and numeric ratios like 4/4",
              jPreserve.find("caf\xc3\xa9 meter 4/4") != std::string::npos &&
                  jPreserve.find("<redacted-path>") == std::string::npos);
    }
}

void testRound3ReviewP1Regressions() {
    std::printf("\n[Suite 6] Round-3 Cross-Model Review Regressions (Mandatory Exact-Once PadClip Loop)\n");

    const CanonicalStyle style1Bar = makeCleanCanonicalStyle();
    const auto base1Bar = buildStructuralStg(style1Bar);
    CHECK("R3: 1-bar structural .stg builds cleanly and audits compatible",
          base1Bar.ok() && auditStgTemplateCompatibility(base1Bar.bytes, style1Bar).compatible);

    // 1. Removing <Loop> entirely from a patched PadClip PARAMS fails closed
    {
        const std::string missingLoopStg = mutateTree(base1Bar.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)replaceFirst(cd->payload, "<Loop length=\"1\" number=\"0\" />", "");
        });
        CHECK("R3 P1-1a: template with <Loop> removed remains structurally valid RootTree/STG",
              validateNativeStg(missingLoopStg).ok());
        assertBlocked(
            "R3 P1-1a: missing <Loop> inside patched PadClip PARAMS rejected fail-closed",
            missingLoopStg,
            style1Bar, StgAssumptionFamily::ElementLoopStartPattern);
    }

    // 2. Duplicate <Loop> inside patched PadClip PARAMS fails closed
    assertBlocked(
        "R3 P1-1b: duplicate <Loop> inside patched PadClip PARAMS rejected fail-closed",
        mutateTree(base1Bar.bytes, [](roottree::Node& root) {
            auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                 "ClipDescription.xml");
            (void)insertBefore(cd->payload, "</PARAMS>", "    <Loop length=\"1\" number=\"0\" />\n  ");
        }),
        style1Bar, StgAssumptionFamily::ElementLoopStartPattern);

    // 3. Patching a 2-bar source (bars=2, loopEnd=3072) against a 1-bar structural template fails closed
    {
        CanonicalStyle style2Bar = style1Bar;
        style2Bar.elements[3u].bars = 2;
        style2Bar.elements[3u].loopEnd = 3072;
        assertBlocked(
            "R3 P1-1c: 2-bar source (bars=2, loopEnd=3072) rejected fail-closed against 1-bar structural template",
            base1Bar.bytes,
            style2Bar, StgAssumptionFamily::ElementLoopStartPattern);
    }
}

void testRound4ReviewP1Regressions() {
    std::printf("\n[Suite 7] Round-4 Cross-Model Review Regressions (Canonical Duration & XOR Playback Mode)\n");

    const CanonicalStyle cleanStyle = makeCleanCanonicalStyle();
    const auto base = buildStructuralStg(cleanStyle);
    CHECK("R4: baseline structural .stg builds cleanly and validates",
          base.ok() && validateCanonicalStyle(cleanStyle).empty() &&
              auditStgTemplateCompatibility(base.bytes, cleanStyle).compatible);

    auto assertCanonicalInvalidEverywhere = [&](const std::string& label, const CanonicalStyle& badStyle) {
        const auto errs = validateCanonicalStyle(badStyle);
        const auto auditRep = auditStgTemplateCompatibility(base.bytes, badStyle);
        const auto buildRes = buildStructuralStg(badStyle);
        const auto patchStrict = patchStgTemplate(base.bytes, badStyle, /*strict=*/true);
        const auto patchNonStrict = patchStgTemplate(base.bytes, badStyle, /*strict=*/false);

        NativeStgBridgeOptions opts;
        opts.templateBytes = base.bytes;
        const auto bridgeRes = exportCanonicalStyleToNativeStg(badStyle, opts);

        const bool ok =
            !errs.empty() &&
            auditRep.audited && !auditRep.compatible && !auditRep.templateInspectionCompleted &&
            auditRep.sourceValidationFailed && auditRep.blockedFamilies.empty() &&
            auditRep.elementSpecificCount == 0u && auditRep.totalBlocked() > 0u &&
            !buildRes.ok() && buildRes.error == StgBuildError::InvalidCanonicalStyle && buildRes.bytes.empty() &&
            !patchStrict.ok() && patchStrict.error == StgBuildError::InvalidCanonicalStyle && patchStrict.bytes.empty() &&
            !patchNonStrict.ok() && patchNonStrict.error == StgBuildError::InvalidCanonicalStyle && patchNonStrict.bytes.empty() &&
            !bridgeRes.ok() && bridgeRes.stgBytes.empty();
        CHECK(label.c_str(), ok);
    };

    // 1. 4/4, bars=1, loopStart=0, loopEnd=3072 with second-bar note -> fails everywhere
    {
        CanonicalStyle badDuration = cleanStyle;
        auto& var1 = badDuration.elements[3u];
        var1.meter = {4, 4};
        var1.bars = 1;
        var1.loopStart = 0;
        var1.loopEnd = 3072;
        CanonicalEvent bar2Note;
        bar2Note.kind = EventKind::Note;
        bar2Note.tick = 1536;
        bar2Note.duration = 384;
        bar2Note.channel = 9;
        bar2Note.pitch = 43;
        bar2Note.velocity = 100;
        var1.cvs[0u].tracks[0u].events.push_back(bar2Note);
        assertCanonicalInvalidEverywhere(
            "R4 P1-1a: 4/4 bars=1 loopEnd=3072 with bar-2 note rejected across validate, audit, build, patch, and bridge",
            badDuration);
    }

    // 2. loop == false && oneShot == false -> fails everywhere
    {
        CanonicalStyle neitherMode = cleanStyle;
        neitherMode.elements[3u].loop = false;
        neitherMode.elements[3u].oneShot = false;
        assertCanonicalInvalidEverywhere(
            "R4 P1-1b: loop==false && oneShot==false rejected across validate, audit, build, patch, and bridge",
            neitherMode);
    }

    // 3. loop == true && oneShot == true -> fails everywhere
    {
        CanonicalStyle bothModes = cleanStyle;
        bothModes.elements[3u].loop = true;
        bothModes.elements[3u].oneShot = true;
        assertCanonicalInvalidEverywhere(
            "R4 P1-1c: loop==true && oneShot==true rejected across validate, audit, build, patch, and bridge",
            bothModes);
    }

    // 4. Overflow guard: bars = INT_MAX -> fails cleanly with zero signed overflow
    {
        CanonicalStyle overflowBars = cleanStyle;
        overflowBars.elements[3u].bars = std::numeric_limits<int>::max();
        assertCanonicalInvalidEverywhere(
            "R4 P1-1d: bars=INT_MAX overflow rejected cleanly across validate, audit, build, patch, and bridge",
            overflowBars);
    }
}

void testRound5ReviewP2Regressions() {
    std::printf("\n[Suite 8] Round-5 Cross-Model Review Regressions (Pre-Inspection Canonical Error Classification)\n");

    const CanonicalStyle cleanStyle = makeCleanCanonicalStyle();
    const auto base = buildStructuralStg(cleanStyle);
    const auto cleanRep = auditStgTemplateCompatibility(base.bytes, cleanStyle);
    const std::string cleanJson = formatTemplateCompatibilityJson(cleanRep);
    CHECK("R5 P2-1a: clean template audit sets templateInspectionCompleted=true and sourceValidationFailed=false in report and JSON",
          base.ok() && cleanRep.compatible && cleanRep.templateInspectionCompleted && !cleanRep.sourceValidationFailed &&
              cleanJson.find("\"templateInspectionCompleted\":true") != std::string::npos &&
              cleanJson.find("\"sourceValidationFailed\":false") != std::string::npos);

    CanonicalStyle zeroTempoStyle = cleanStyle;
    zeroTempoStyle.tempoBpm = 0.0;
    const auto rep = auditStgTemplateCompatibility(base.bytes, zeroTempoStyle);
    const std::string repJson = formatTemplateCompatibilityJson(rep);
    const std::string repSummary = formatTemplateCompatibilityOneLineSummary(rep);
    const bool hasFamily3 =
        std::find(rep.blockedFamilies.begin(), rep.blockedFamilies.end(),
                  StgAssumptionFamily::ElementLoopStartPattern) != rep.blockedFamilies.end();
    CHECK("R5 P2-1b: tempoBpm=0 fails pre-inspection without misclassifying as ElementSpecific or Family3_ElementLoopStartPattern",
          rep.audited && !rep.compatible && !rep.templateInspectionCompleted && rep.sourceValidationFailed &&
              rep.elementSpecificCount == 0u && rep.blockedFamilies.empty() && !hasFamily3 &&
              rep.unknownCount >= 1u &&
              repJson.find("\"templateInspectionCompleted\":false") != std::string::npos &&
              repJson.find("\"sourceValidationFailed\":true") != std::string::npos &&
              repJson.find("Family3_ElementLoopStartPattern") == std::string::npos &&
              repSummary.find("templateInspectionCompleted=false") != std::string::npos &&
              repSummary.find("sourceValidationFailed=true") != std::string::npos);
}

void testScanDeduplicationFailClosedAndEntityFastPath() {
    std::printf("\n[Suite 9] Scan-Deduplication Fail-Closed Parity & XML Entity Fast-Path Regressions\n");

    const CanonicalStyle style = makeCleanCanonicalStyle();
    const auto base = buildStructuralStg(style);
    CHECK("S9: baseline structural .stg builds cleanly", base.ok() && validateNativeStg(base.bytes, false).ok());

    auto assertHoldRejectedEverywhere = [&](const std::string& label,
                                            const std::string& mutatedStg,
                                            BridgeError expectedBridgeError) {
        const auto vFalse = validateNativeStg(mutatedStg, /*enforceNativeSoundWriteHold=*/false);
        const auto vTrue = validateNativeStg(mutatedStg, /*enforceNativeSoundWriteHold=*/true);
        const auto vBridge = validateStgBytes(mutatedStg);
        const auto auditRep = auditStgTemplateCompatibility(mutatedStg, style);
        const auto patchStrict = patchStgTemplate(mutatedStg, style, /*strict=*/true);
        const auto patchNonStrict = patchStgTemplate(mutatedStg, style, /*strict=*/false);

        NativeStgBridgeOptions opts;
        opts.templateBytes = mutatedStg;
        const auto bridgeRes = exportCanonicalStyleToNativeStg(style, opts);

        const bool hasHoldFamily =
            std::find(auditRep.blockedFamilies.begin(), auditRep.blockedFamilies.end(),
                      StgAssumptionFamily::EmbeddedResourcesAndHold) != auditRep.blockedFamilies.end();

        const bool ok =
            !vFalse.ok() && vFalse.code == StgValidationCode::UserBankRejected &&
            !vTrue.ok() && vTrue.code == StgValidationCode::UserBankRejected &&
            !vBridge.ok() && vBridge.code == StgValidationCode::UserBankRejected &&
            auditRep.audited && !auditRep.compatible && hasHoldFamily &&
            auditRep.resourceSpecificCount >= 1u &&
            !patchStrict.ok() && patchStrict.error == StgBuildError::UserBankRejected &&
            patchStrict.bytes.empty() && patchStrict.templateCompatibility.audited &&
            !patchStrict.templateCompatibility.compatible &&
            !patchNonStrict.ok() && patchNonStrict.error == StgBuildError::UserBankRejected &&
            patchNonStrict.bytes.empty() &&
            !bridgeRes.ok() && bridgeRes.error == expectedBridgeError &&
            bridgeRes.validationCode == StgValidationCode::UserBankRejected &&
            bridgeRes.stgBytes.empty() &&
            bridgeRes.templateCompatibility.audited && !bridgeRes.templateCompatibility.compatible;
        CHECK(label.c_str(), ok);
    };

    // 1. Forbidden sound artifacts across ALL public entry points (including unmatched '&' fast-path edge cases).
    assertHoldRejectedEverywhere(
        "S9-1a: .PCG leaf unconditionally rejected by validateNativeStg(false), validateStgBytes, audit, patch, and bridge",
        mutateTree(base.bytes, [](roottree::Node& root) {
            root.children.push_back(build::detail::leaf("SOUND01.PCG", "dummy"));
        }),
        BridgeError::ForbiddenSoundArtifactDetected);

    assertHoldRejectedEverywhere(
        "S9-1b: unmatched '&&&' prefixing entity-encoded PCM/SAMPLE.KSF caught across all entry points",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* bass = findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc");
            bass->children.push_back(build::detail::leaf("AmpObf.bin", "&&&;&1P&#67;M/SAMPLE&#46;KSF"));
        }),
        BridgeError::ForbiddenSoundArtifactDetected);

    assertHoldRejectedEverywhere(
        "S9-1c: unmatched '&' immediately before valid named entity &amp; + forbidden token caught across all entry points",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* bass = findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc");
            bass->children.push_back(build::detail::leaf("AmpNamed.bin", "&&amp;PCM/BANK.KMP"));
        }),
        BridgeError::ForbiddenSoundArtifactDetected);

    assertHoldRejectedEverywhere(
        "S9-1d: valid XML named entities (&quot;/&apos;/&lt;/&gt;/&amp;) around forbidden token decoded & rejected",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* bass = findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc");
            bass->children.push_back(
                build::detail::leaf("NamedEnt.xml", "<PARAMS note=\"&quot;USERDK&apos;&lt;&gt;&amp;\"/>"));
        }),
        BridgeError::ForbiddenSoundArtifactDetected);

    assertHoldRejectedEverywhere(
        "S9-1e: User-bank MIDI select (MSB 121 LSB 64) rejected across validateNativeStg(false), audit, patch, and bridge",
        mutateTree(base.bytes, [](roottree::Node& root) {
            auto* mid = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"), "Main.mid");
            auto h = build::detail::head(true, 120u);
            build::detail::select(h, {121, 64, 0});
            mid->payload = build::detail::smf(1u, {build::detail::track(h, 1536u),
                                                   build::detail::notesTrack({}, 1536u)});
        }),
        BridgeError::UserBankRejected);

    // 2. Non-XML opaque leaf with unmatched '&', '&;', '&1', '&unknown' has zero HOLD false positive
    // in validateNativeStg(false)/validateStgBytes, while Family 10 still blocks it in audit/patch/bridge.
    {
        const std::string benignAmpOpaque = mutateTree(base.bytes, [](roottree::Node& root) {
            auto* bass = findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc");
            bass->children.push_back(build::detail::leaf("BenignAmp.bin", "&&&;&1&amp;&lt;&gt;&quot;&apos;&bogus;&"));
        });
        CHECK("S9-2a: benign unmatched '&' opaque leaf passes validateNativeStg(false) and validateStgBytes",
              validateNativeStg(benignAmpOpaque, false).ok() && validateStgBytes(benignAmpOpaque).ok());
        assertBlocked(
            "S9-2b: benign unmatched '&' opaque leaf still blocked as Family 10 across audit, patch, and bridge",
            benignAmpOpaque, style, StgAssumptionFamily::UnknownExtensionsAndScenes);
    }

    // 3. Report parity & byte-identical compatible patching between direct patchStgTemplate and bridge.
    {
        const auto directAudit = auditStgTemplateCompatibility(base.bytes, style);
        const auto directPatch = patchStgTemplate(base.bytes, style, /*strict=*/true);
        NativeStgBridgeOptions opts;
        opts.templateBytes = base.bytes;
        const auto bridgeRes = exportCanonicalStyleToNativeStg(style, opts);

        CHECK("S9-3: compatible template produces byte-identical valid .stg and identical audit reports across audit/patch/bridge",
              directAudit.compatible && directPatch.ok() && bridgeRes.ok() &&
                  directPatch.bytes == bridgeRes.stgBytes &&
                  validateNativeStg(bridgeRes.stgBytes, false).ok() &&
                  formatTemplateCompatibilityJson(directAudit) == formatTemplateCompatibilityJson(directPatch.templateCompatibility) &&
                  formatTemplateCompatibilityJson(directAudit) == bridgeRes.templateCompatibilityJson);
    }

    // 4. Explicit audit/patch/bridge parity check across all 10 unsafe assumption families after deduplication.
    struct FamilyCase {
        const char* label;
        StgAssumptionFamily family;
        std::string bytes;
    };
    const std::vector<FamilyCase> all10 = {
        {"S9-4 F1 StageTempoSignature", StgAssumptionFamily::StageTempoSignature,
         mutateTree(base.bytes, [](roottree::Node& root) {
             (void)replaceFirst(findChild(root, "StageDescription.xml")->payload,
                                "<Tempo value=\"120\" />", "<Tempo value=\"95\" />");
         })},
        {"S9-4 F2 SyncInitialization", StgAssumptionFamily::SyncInitialization,
         mutateTree(base.bytes, [](roottree::Node& root) {
             (void)insertBefore(findChild(root, "StageDescription.xml")->payload, "</PARAMS>",
                                "    <Setupclip scene=\"1\" track=\"9\" />\n  ");
         })},
        {"S9-4 F3 ElementLoopStartPattern", StgAssumptionFamily::ElementLoopStartPattern,
         mutateTree(base.bytes, [](roottree::Node& root) {
             auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                  "ClipDescription.xml");
             (void)replaceFirst(cd->payload, "<Loop length=\"1\" number=\"0\" />", "<Loop length=\"2\" number=\"0\" />");
         })},
        {"S9-4 F4 ChordTable", StgAssumptionFamily::ChordTable,
         mutateTree(base.bytes, [](roottree::Node& root) {
             auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                  "ClipDescription.xml");
             (void)replaceChordTableBlock(cd->payload, "<CHORD_TABLE><Maj cv=\"1\" /><Min cv=\"2\" /></CHORD_TABLE>");
         })},
        {"S9-4 F5 ExtraCvTopology", StgAssumptionFamily::ExtraCvTopology,
         mutateTree(base.bytes, [](roottree::Node& root) {
             auto* var1 = findChild(*findStyleSession(root), "Var1.scn");
             var1->children.push_back(build::detail::branch("Bass_CV2.pdc", {}));
         })},
        {"S9-4 F6 HarmonicKeyRange", StgAssumptionFamily::HarmonicKeyRange,
         mutateTree(base.bytes, [](roottree::Node& root) {
             auto* cd = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"),
                                  "ClipDescription.xml");
             (void)insertBefore(cd->payload, "</PARAMS>", "    <Pitch transposition=\"2\" />\n  ");
         })},
        {"S9-4 F7 TrackRoutingAndSettings", StgAssumptionFamily::TrackRoutingAndSettings,
         mutateTree(base.bytes, [](roottree::Node& root) {
             (void)replaceFirst(findChild(root, "StageDescription.xml")->payload,
                                "<Track1Params fxGroup=\"0\" mute=\"0\" />",
                                "<Track1Params fxGroup=\"0\" mute=\"1\" />");
         })},
        {"S9-4 F8 RetainedKorgSysex", StgAssumptionFamily::RetainedKorgSysex,
         mutateTree(base.bytes, [](roottree::Node& root) {
             auto* mid = findChild(*findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc"), "Main.mid");
             auto h = build::detail::head(true, 120u);
             build::detail::select(h, {121, 0, 33});
             h.push_back({0u, 6, std::string("\xf0\x04\x42\x7f\x01\xf7", 6u)});
             mid->payload = build::detail::smf(1u, {build::detail::track(h, 1536u),
                                                    build::detail::notesTrack({}, 1536u)});
         })},
        {"S9-4 F9 EmbeddedResourcesAndHold", StgAssumptionFamily::EmbeddedResourcesAndHold,
         mutateTree(base.bytes, [](roottree::Node& root) {
             root.children.push_back(build::detail::leaf("KIT.KMP", "dummy"));
         })},
        {"S9-4 F10 UnknownExtensionsAndScenes", StgAssumptionFamily::UnknownExtensionsAndScenes,
         mutateTree(base.bytes, [](roottree::Node& root) {
             auto* bass = findChild(*findChild(*findStyleSession(root), "Var1.scn"), "Bass.pdc");
             bass->children.push_back(build::detail::leaf("OpaqueExt.bin", "opaque"));
         })},
    };
    for (const auto& tc : all10) {
        const auto directAudit = auditStgTemplateCompatibility(tc.bytes, style);
        const auto directPatch = patchStgTemplate(tc.bytes, style, /*strict=*/false);
        NativeStgBridgeOptions opts;
        opts.templateBytes = tc.bytes;
        const auto bridgeRes = exportCanonicalStyleToNativeStg(style, opts);
        const bool hasFam =
            std::find(directAudit.blockedFamilies.begin(), directAudit.blockedFamilies.end(), tc.family) !=
            directAudit.blockedFamilies.end();
        CHECK(tc.label,
              directAudit.audited && !directAudit.compatible && hasFam &&
                  !directPatch.ok() && directPatch.bytes.empty() &&
                  !bridgeRes.ok() && bridgeRes.stgBytes.empty() &&
                  formatTemplateCompatibilityJson(directAudit) ==
                      formatTemplateCompatibilityJson(directPatch.templateCompatibility) &&
                  formatTemplateCompatibilityJson(directAudit) == bridgeRes.templateCompatibilityJson);
    }
}

} // namespace

int main() {
    testPositiveCompatibleTemplateAndAll8Categories();
    testAll10UnsafeTemplateAssumptionFamilies();
    testCliAndGuiDiagnosticsSurfacing();
    testRound1ReviewP1Regressions();
    testRound2ReviewP1Regressions();
    testRound3ReviewP1Regressions();
    testRound4ReviewP1Regressions();
    testRound5ReviewP2Regressions();
    testScanDeduplicationFailClosedAndEntityFastPath();

    std::printf("\n=== NF-12A Stream 3 Template Hardening Test Summary ===\n");
    std::printf("Passed: %d, Failed: %d\n", g_passes, g_failures);
    return g_failures == 0 ? 0 : 1;
}
