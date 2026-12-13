// Mission NF-12A Stream 2: Controlled .stg Differential Analyzer & CLI Integration Tests.
//
// Strictly clean-room: synthetic in-repo .stg fixtures only, zero private corpus names/bytes,
// zero hardware communication, zero hardcoded local paths.

#include "media/panative/canonical_style.h"
#include "media/panative/ccr_canonical_stg_bridge.h"
#include "media/panative/kst_builders.h"
#include "media/panative/root_tree.h"
#include "media/panative/stg_differential_analyzer.h"
#include "media/panative/stg_native_writer.h"
#include "media/panative/stg_validator.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <locale>
#include <string>
#include <thread>
#include <vector>

using namespace ai_arranger::media::panative;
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

struct HostileGroupingPunct : std::numpunct<char> {
    char do_thousands_sep() const override { return ','; }
    std::string do_grouping() const override { return "\1"; }
};

bool isValidUtf8(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const uint8_t b0 = static_cast<uint8_t>(s[i]);
        if (b0 < 0x80u) {
            ++i;
        } else if (b0 >= 0xC2u && b0 <= 0xDFu) {
            if (i + 1 >= s.size() || (static_cast<uint8_t>(s[i + 1]) & 0xC0u) != 0x80u) {
                return false;
            }
            i += 2;
        } else if (b0 >= 0xE0u && b0 <= 0xEFu) {
            if (i + 2 >= s.size()) {
                return false;
            }
            const uint8_t b1 = static_cast<uint8_t>(s[i + 1]);
            const uint8_t b2 = static_cast<uint8_t>(s[i + 2]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
                return false;
            }
            const uint32_t cp =
                (uint32_t(b0 & 0x0Fu) << 12) | (uint32_t(b1 & 0x3Fu) << 6) | uint32_t(b2 & 0x3Fu);
            if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
                return false;
            }
            i += 3;
        } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
            if (i + 3 >= s.size()) {
                return false;
            }
            const uint8_t b1 = static_cast<uint8_t>(s[i + 1]);
            const uint8_t b2 = static_cast<uint8_t>(s[i + 2]);
            const uint8_t b3 = static_cast<uint8_t>(s[i + 3]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) {
                return false;
            }
            const uint32_t cp =
                (uint32_t(b0 & 0x07u) << 18) | (uint32_t(b1 & 0x3Fu) << 12) |
                (uint32_t(b2 & 0x3Fu) << 6) | uint32_t(b3 & 0x3Fu);
            if (cp < 0x10000u || cp > 0x10FFFFu) {
                return false;
            }
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

bool isValidJson(const std::string& s) {
    if (!isValidUtf8(s)) {
        return false;
    }
    size_t pos = 0;
    auto skipWs = [&]() {
        while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n')) {
            ++pos;
        }
    };
    auto parseString = [&]() -> bool {
        if (pos >= s.size() || s[pos] != '"') {
            return false;
        }
        ++pos;
        while (pos < s.size()) {
            const unsigned char c = static_cast<unsigned char>(s[pos++]);
            if (c == '"') {
                return true;
            }
            if (c < 0x20u) {
                return false;
            }
            if (c == '\\') {
                if (pos >= s.size()) {
                    return false;
                }
                const char esc = s[pos++];
                if (esc == '"' || esc == '\\' || esc == '/' || esc == 'b' ||
                    esc == 'f' || esc == 'n' || esc == 'r' || esc == 't') {
                    continue;
                }
                if (esc == 'u') {
                    if (pos + 4 > s.size()) {
                        return false;
                    }
                    for (int i = 0; i < 4; ++i) {
                        const char h = s[pos++];
                        const bool isHex = (h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F');
                        if (!isHex) {
                            return false;
                        }
                    }
                    continue;
                }
                return false;
            }
        }
        return false;
    };
    auto parseNumber = [&]() -> bool {
        if (pos < s.size() && s[pos] == '-') {
            ++pos;
        }
        if (pos >= s.size() || s[pos] < '0' || s[pos] > '9') {
            return false;
        }
        if (s[pos] == '0') {
            ++pos;
        } else {
            while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') {
                ++pos;
            }
        }
        if (pos < s.size() && s[pos] == '.') {
            ++pos;
            if (pos >= s.size() || s[pos] < '0' || s[pos] > '9') {
                return false;
            }
            while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') {
                ++pos;
            }
        }
        if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
            ++pos;
            if (pos < s.size() && (s[pos] == '+' || s[pos] == '-')) {
                ++pos;
            }
            if (pos >= s.size() || s[pos] < '0' || s[pos] > '9') {
                return false;
            }
            while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') {
                ++pos;
            }
        }
        return true;
    };
    auto parseValue = [&](auto&& self) -> bool {
        skipWs();
        if (pos >= s.size()) {
            return false;
        }
        const char c = s[pos];
        if (c == '"') {
            return parseString();
        }
        if (c == '{') {
            ++pos;
            skipWs();
            if (pos < s.size() && s[pos] == '}') {
                ++pos;
                return true;
            }
            while (true) {
                skipWs();
                if (!parseString()) {
                    return false;
                }
                skipWs();
                if (pos >= s.size() || s[pos] != ':') {
                    return false;
                }
                ++pos;
                if (!self(self)) {
                    return false;
                }
                skipWs();
                if (pos < s.size() && s[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (pos < s.size() && s[pos] == '}') {
                    ++pos;
                    return true;
                }
                return false;
            }
        }
        if (c == '[') {
            ++pos;
            skipWs();
            if (pos < s.size() && s[pos] == ']') {
                ++pos;
                return true;
            }
            while (true) {
                if (!self(self)) {
                    return false;
                }
                skipWs();
                if (pos < s.size() && s[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (pos < s.size() && s[pos] == ']') {
                    ++pos;
                    return true;
                }
                return false;
            }
        }
        if (s.compare(pos, 4, "true") == 0) {
            pos += 4;
            return true;
        }
        if (s.compare(pos, 5, "false") == 0) {
            pos += 5;
            return true;
        }
        if (s.compare(pos, 4, "null") == 0) {
            pos += 4;
            return true;
        }
        return parseNumber();
    };
    if (!parseValue(parseValue)) {
        return false;
    }
    skipWs();
    return pos == s.size();
}

fs::path makeTempWorkDir(const char* tag) {
    std::error_code ec;
    fs::path baseTemp = fs::canonical(fs::temp_directory_path(), ec);
    if (ec || baseTemp.empty()) {
        baseTemp = fs::temp_directory_path();
    }
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path d = baseTemp /
                       (std::string("aiarr_nf12a_diff_") + tag + "_" +
                        std::to_string(static_cast<long>(::getpid())) + "_" + std::to_string(stamp));
    fs::remove_all(d, ec);
    fs::create_directories(d, ec);
    return d;
}

bool writeFileBytes(const fs::path& p, const std::string& data) {
    std::ofstream f(p, std::ios::binary);
    if (!f) {
        return false;
    }
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
    f.close();
    return static_cast<bool>(f);
}

std::string readFileBytes(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) {
        return {};
    }
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

size_t countTempOrBackupFiles(const fs::path& dir) {
    size_t count = 0;
    std::error_code ec;
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) {
        return 0;
    }
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.find(".tmp.") != std::string::npos || name.find(".bak.") != std::string::npos) {
            ++count;
        }
    }
    return count;
}

int runSubprocess(const std::vector<std::string>& args, std::string& combinedOut) {
    combinedOut.clear();
    if (args.empty()) {
        return -1;
    }
    // Prepare argv BEFORE fork() so the child calls only async-signal-safe syscalls.
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) {
        argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);

    int pipeFd[2];
    if (::pipe(pipeFd) != 0) {
        return -1;
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipeFd[0]);
        ::close(pipeFd[1]);
        return -1;
    }
    if (pid == 0) {
        ::close(pipeFd[0]);
        ::dup2(pipeFd[1], STDOUT_FILENO);
        ::dup2(pipeFd[1], STDERR_FILENO);
        ::close(pipeFd[1]);
        ::execv(argv[0], argv.data());
        ::_exit(127);
    }
    ::close(pipeFd[1]);
    char buf[1024];
    while (true) {
        const ssize_t n = ::read(pipeFd[0], buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        combinedOut.append(buf, static_cast<size_t>(n));
    }
    ::close(pipeFd[0]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    return -1;
}

roottree::Node* findChild(roottree::Node& n, const std::string& name) {
    for (auto& c : n.children) {
        if (c.name == name) {
            return &c;
        }
    }
    return nullptr;
}

roottree::Node* getStyleSession(roottree::Node& root) {
    auto* m = findChild(root, "Main.ssn");
    auto* s = m ? findChild(*m, "SongStyle1.scn") : nullptr;
    auto* c = s ? findChild(*s, "Synthetic.stc") : nullptr;
    return c ? findChild(*c, "Main.ssn") : nullptr;
}

std::string buildValidSyntheticStgBytes() {
    CanonicalStyle s;
    s.identity = "nf12a_synthetic";
    s.provenance = "TEST_SYNTHETIC";
    s.tempoBpm = 120.0;
    for (size_t idx = 0; idx < s.elements.size(); ++idx) {
        auto& el = s.elements[idx];
        el.present = true;
        el.loop = (idx >= 3u && idx <= 6u);
        el.oneShot = !el.loop;
        el.bars = 1;
        el.loopStart = 0;
        el.loopEnd = 1536;
        CanonicalCv cv;
        cv.cvIndex = 1;
        CanonicalTrack drum;
        drum.role = 2;
        drum.sound.selectionKnown = true;
        drum.sound.bankMsb = 120;
        drum.sound.bankLsb = 0;
        drum.sound.program = 0;
        CanonicalEvent note;
        note.kind = EventKind::Note;
        note.tick = 0;
        note.duration = 384;
        note.pitch = 36;
        note.velocity = 100;
        drum.events.push_back(note);
        cv.tracks.push_back(drum);
        el.cvs.push_back(cv);
    }
    const auto built = buildStructuralStg(s);
    if (!built.ok()) {
        return {};
    }
    return built.bytes;
}

std::string encodeTree(const roottree::Node& root) {
    std::string out;
    std::string err;
    if (!roottree::write(root, out, err)) {
        return {};
    }
    return out;
}

std::string makeSmfSysexEvent(const std::vector<uint8_t>& bodyWithoutF0) {
    std::string out;
    out += static_cast<char>(0xF0u);
    build::detail::vlq(out, static_cast<uint32_t>(bodyWithoutF0.size()));
    for (uint8_t b : bodyWithoutF0) {
        out += static_cast<char>(b);
    }
    return out;
}

std::string makeSmfContinuationEvent(const std::vector<uint8_t>& body) {
    std::string out;
    out += static_cast<char>(0xF7u);
    build::detail::vlq(out, static_cast<uint32_t>(body.size()));
    for (uint8_t b : body) {
        out += static_cast<char>(b);
    }
    return out;
}

void testSuite1IdenticalPair(const std::string& baseBytes) {
    std::printf("\n[Suite 1] Identical .stg pair\n");
    StgDiffOptions opts;
    opts.pairLabel = "identical_baseline_check";
    opts.baselineLabel = "base.stg";
    opts.variantLabel = "base.stg";

    const StgDiffReport r = diffStgBytes(baseBytes, baseBytes, opts);
    CHECK("identicalBytes is true", r.summary.identicalBytes);
    CHECK("totalDiffCount is 0", r.summary.totalDiffCount == 0);
    CHECK("rootTreeDiff deltas empty", r.rootTreeDiff.deltas.empty());
    CHECK("xmlDiff changes empty", r.xmlDiff.changes.empty());
    CHECK("xmlDiff opaqueBinaryDiffs empty", r.xmlDiff.opaqueBinaryDiffs.empty());
    CHECK("parameterDiff deltas empty", r.parameterDiff.deltas.empty());
    CHECK("elementDiff changedElementCount is 0", r.elementDiff.changedElementCount == 0);
    CHECK("elementDiff covers all 15 observed elements", r.elementDiff.elements.size() == 15u);
    CHECK("cvDiff deltas empty", r.cvDiff.deltas.empty());
    CHECK("timingDiff leafDiffs empty", r.timingDiff.leafDiffs.empty());
    CHECK("resourceRefDiff deltas empty", r.resourceRefDiff.deltas.empty());
    CHECK("midiSysexDiff leafDiffs empty", r.midiSysexDiff.leafDiffs.empty());
    CHECK("hygiene is clean", r.hygiene.clean && r.hygiene.violations.empty());
    CHECK("baseline validation PASS & round-trip exact",
          r.validation.baseline.validateStgOk && r.validation.baseline.roundTripByteExact);
    CHECK("variant validation PASS & round-trip exact",
          r.validation.variant.validateStgOk && r.validation.variant.roundTripByteExact);
    CHECK("honest epistemic markers stamped",
          !r.hardwareVerified && r.l3Status == "NOT_TESTED" &&
          r.epistemicLabel == "NF-12A DIFFERENTIAL EVIDENCE ONLY" &&
          r.nativeSoundWriteHoldActive);
    CHECK("engineeringHypotheses empty by default", r.engineeringHypotheses.empty());
    CHECK("Suite 1 JSON is strict valid RFC-8259 JSON", isValidJson(formatStgDiffJson(r)));
}

void testSuite2XmlAndParamsDiff(const std::string& baseBytes) {
    std::printf("\n[Suite 2] Single-variable XML/PARAMS diff + epistemic separation\n");
    auto bTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
    auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
    CHECK("parsed trees", bTree.ok && vTree.ok);

    auto* bVar1 = findChild(*getStyleSession(bTree.root), "Var1.scn");
    auto* vVar1 = findChild(*getStyleSession(vTree.root), "Var1.scn");
    auto* bDesc = findChild(*bVar1, "SceneDescription.xml");
    auto* vDesc = findChild(*vVar1, "SceneDescription.xml");

    const std::string baseXml =
        "<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"yes\"?>\n"
        "<SCENE>\n"
        "  <RESOURCE name=\"Drum.pdc\" track=\"2\" type=\"PadClip\" />\n"
        "  <PARAMS>\n"
        "    <TimeSignature beatsubdivisions=\"1\" denominator=\"2\" numerator=\"4\" />\n"
        "    <OctaveTuning tracks=\"0\" />\n"
        "    <ChordFollow mode=\"0\" />\n"
        "    <LimitKeyRange low=\"24\" high=\"96\" />\n"
        "    <CHORD_TABLE>0,4,7,11</CHORD_TABLE>\n"
        "  </PARAMS>\n"
        "</SCENE>\n";
    const std::string varXml =
        "<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"yes\"?>\n"
        "<SCENE>\n"
        "  <RESOURCE name=\"Drum.pdc\" track=\"2\" type=\"PadClip\" />\n"
        "  <PARAMS>\n"
        "    <TimeSignature beatsubdivisions=\"1\" denominator=\"2\" numerator=\"3\" />\n"
        "    <OctaveTuning tracks=\"0\" />\n"
        "    <ChordFollow mode=\"1\" />\n"
        "    <LimitKeyRange low=\"24\" high=\"84\" />\n"
        "    <CHORD_TABLE>0,3,7,10</CHORD_TABLE>\n"
        "  </PARAMS>\n"
        "</SCENE>\n";

    bDesc->payload = baseXml;
    vDesc->payload = varXml;

    // Also add a non-XML opaque leaf change and an unparseable XML leaf to verify honest reporting.
    bVar1->children.push_back(build::detail::leaf("OpaqueBlob.bin", std::string("\x01\x02\x03\x04", 4)));
    vVar1->children.push_back(build::detail::leaf("OpaqueBlob.bin", std::string("\x01\x02\xFF\x04", 4)));
    vVar1->children.push_back(build::detail::leaf("Broken.xml", "<UNCLOSED>"));

    const std::string bBytes = encodeTree(bTree.root);
    const std::string vBytes = encodeTree(vTree.root);

    StgDiffOptions opts;
    opts.pairLabel = "pair_xml_params";
    opts.changedProperty = "CHORD_TABLE";
    const StgDiffReport r = diffStgBytes(bBytes, vBytes, opts);

    auto hasParamDelta = [&](const std::string& param, const std::string& attr,
                             const std::string& from, const std::string& to) {
        for (const auto& d : r.parameterDiff.deltas) {
            if (d.paramName == param && d.attributeName == attr &&
                d.baselineValue == from && d.variantValue == to && d.isTrackedNativeParam) {
                return true;
            }
        }
        return false;
    };

    CHECK("CHORD_TABLE text delta captured", hasParamDelta("CHORD_TABLE", "#text", "0,4,7,11", "0,3,7,10"));
    CHECK("ChordFollow attribute delta captured", hasParamDelta("ChordFollow", "@mode", "0", "1"));
    CHECK("LimitKeyRange attribute delta captured", hasParamDelta("LimitKeyRange", "@high", "96", "84"));
    CHECK("TimeSignature numerator delta captured", hasParamDelta("TimeSignature", "@numerator", "4", "3"));

    bool foundXmlTextChange = false;
    for (const auto& c : r.xmlDiff.changes) {
        if (c.changeKind == "text_changed" &&
            c.elementPath == "SCENE::PARAMS::CHORD_TABLE::#text" &&
            c.baselineValue == "0,4,7,11" && c.variantValue == "0,3,7,10") {
            foundXmlTextChange = true;
        }
    }
    CHECK("Semantic XML text_changed with canonical path", foundXmlTextChange);

    bool foundOpaqueBin = false;
    for (const auto& o : r.xmlDiff.opaqueBinaryDiffs) {
        if (o.leafPath.find("OpaqueBlob.bin") != std::string::npos &&
            o.changeKind == "bytes_changed" && o.baselineSha256 != o.variantSha256) {
            foundOpaqueBin = true;
        }
    }
    CHECK("Opaque non-XML leaf reported honestly as binary diff", foundOpaqueBin);
    bool foundUnparseableXml = false;
    for (const auto& u : r.xmlDiff.unparseableXmlLeaves) {
        if (u.side == "variant" && u.leafPath.find("Broken.xml") != std::string::npos) {
            foundUnparseableXml = true;
        }
    }
    CHECK("Unparseable XML leaf reported honestly in unparseableXmlLeaves", foundUnparseableXml);

    bool var1MeterChanged = false;
    for (const auto& el : r.elementDiff.elements) {
        if (el.name == "Var1") {
            var1MeterChanged = el.changed && el.baseline.meter == "4/4" && el.variant.meter == "3/4";
        }
    }
    CHECK("Element diff reports Var1 meter 4/4 -> 3/4", var1MeterChanged);
    CHECK("engineeringHypotheses empty when not supplied", r.engineeringHypotheses.empty());

    // Verify caller-supplied hypothesis stays strictly separated from confirmedObservations.
    opts.engineeringHypotheses = {"CHORD_TABLE text may encode semitone offsets for minor7"};
    const StgDiffReport rWithHyp = diffStgBytes(bBytes, vBytes, opts);
    const std::string json = formatStgDiffJson(rWithHyp);
    const std::string md = formatStgDiffMarkdown(rWithHyp);
    const size_t obsPos = json.find("\"confirmedObservations\"");
    const size_t hypPos = json.find("\"engineeringHypotheses\"");
    const size_t stmtPos = json.find("semitone offsets for minor7");
    CHECK("JSON strictly separates confirmedObservations and engineeringHypotheses",
          isValidJson(json) &&
          obsPos != std::string::npos && hypPos != std::string::npos &&
          stmtPos != std::string::npos && obsPos < hypPos && stmtPos > hypPos);
    const size_t mdObs = md.find("## Confirmed Observations");
    const size_t mdHyp = md.find("## Engineering Hypotheses");
    const size_t mdStmt = md.find("semitone offsets for minor7");
    CHECK("Markdown strictly separates Confirmed Observations and Engineering Hypotheses",
          mdObs != std::string::npos && mdHyp != std::string::npos &&
          mdStmt != std::string::npos && mdObs < mdHyp && mdStmt > mdHyp);
}

void testSuite3CvElementAndRootTreeDiff(const std::string& baseBytes) {
    std::printf("\n[Suite 3] Added/modified CV2, extra scene/track, RootTree reorder & duplicate disambiguation\n");
    auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
    CHECK("parsed variant tree", vTree.ok);

    auto* sess = getStyleSession(vTree.root);
    auto* var1 = findChild(*sess, "Var1.scn");
    auto* drumCopy = findChild(*var1, "Drum.pdc");
    CHECK("found Var1 Drum.pdc", drumCopy != nullptr);

    // Copy Drum.pdc by value BEFORE mutating var1->children (push_back may reallocate).
    const roottree::Node drumTemplate = *drumCopy;

    // Add a CV2 branch + an extra Bass.pdc track linked in Var1.scn.
    roottree::Node cv2Branch = drumTemplate;
    cv2Branch.name = "CV2.pdc";
    var1->children.push_back(cv2Branch);

    roottree::Node bassBranch = drumTemplate;
    bassBranch.name = "Bass.pdc";
    var1->children.push_back(bassBranch);

    auto* var1Desc = findChild(*var1, "SceneDescription.xml");
    const std::string needle = "<RESOURCE name=\"Drum.pdc\" track=\"2\" type=\"PadClip\" />";
    const size_t at = var1Desc->payload.find(needle);
    CHECK("found Drum.pdc link in Var1 SceneDescription.xml", at != std::string::npos);
    var1Desc->payload.replace(
        at, needle.size(),
        needle + "\n  <RESOURCE name=\"Bass.pdc\" track=\"1\" type=\"PadClip\" />");

    // Add an extra unrecognized scene in style session (re-fetch var1 afterwards because push_back may reallocate).
    roottree::Node extraScene = *var1;
    extraScene.name = "ExtraScene.scn";
    sess->children.push_back(extraScene);
    var1 = findChild(*sess, "Var1.scn");
    CHECK("re-fetched Var1 after push_back", var1 != nullptr);

    // Add duplicate-named leaves under Var1 to verify duplicate-name disambiguation.
    var1->children.push_back(build::detail::leaf("Dup.bin", "first"));
    var1->children.push_back(build::detail::leaf("Dup.bin", "second"));

    // Reorder two children at root level (swap Main.ssn and StageDescription.xml).
    if (vTree.root.children.size() >= 2) {
        std::swap(vTree.root.children[0], vTree.root.children[1]);
    }

    const std::string vBytes = encodeTree(vTree.root);
    const StgDiffReport r = diffStgBytes(baseBytes, vBytes);

    bool sawCv2AddedInRoot = false;
    bool sawReorderedInRoot = false;
    bool sawDup0 = false;
    bool sawDup1 = false;
    for (const auto& d : r.rootTreeDiff.deltas) {
        if (d.path.find("::Var1.scn::CV2.pdc") != std::string::npos && d.changeKind == "added") {
            sawCv2AddedInRoot = true;
        }
        if (d.changeKind == "reordered" || d.changeKind == "bytes_and_order_changed") {
            sawReorderedInRoot = true;
        }
        if (d.path.find("::Var1.scn::Dup.bin[0]") != std::string::npos) {
            sawDup0 = true;
        }
        if (d.path.find("::Var1.scn::Dup.bin[1]") != std::string::npos) {
            sawDup1 = true;
        }
    }
    CHECK("RootTree detects added CV2.pdc", sawCv2AddedInRoot);
    CHECK("RootTree detects reordered siblings", sawReorderedInRoot);
    CHECK("RootTree disambiguates duplicate sibling names [0] and [1]", sawDup0 && sawDup1);

    bool var1TrackAndCvUp = false;
    for (const auto& el : r.elementDiff.elements) {
        if (el.name == "Var1") {
            var1TrackAndCvUp = el.changed && el.baseline.trackCount == 1u && el.variant.trackCount == 2u &&
                               el.baseline.cvCount == 1u && el.variant.cvCount == 2u;
        }
    }
    CHECK("Element diff detects Var1 trackCount 1->2 and cvCount 1->2", var1TrackAndCvUp);
    CHECK("Element diff detects ExtraScene.scn added",
          r.elementDiff.extraScenes.size() == 1u &&
          r.elementDiff.extraScenes[0].sceneName == "ExtraScene.scn" &&
          r.elementDiff.extraScenes[0].changeKind == "added");

    bool var1CvIndicesExpanded = false;
    for (const auto& pe : r.cvDiff.perElement) {
        if (pe.elementName == "Var1" && pe.changed &&
            pe.baselineCvIndices == std::vector<int>{1} &&
            pe.variantCvIndices == std::vector<int>({1, 2})) {
            var1CvIndicesExpanded = true;
        }
    }
    CHECK("CV diff reports Var1 CV indices [1] -> [1, 2]", var1CvIndicesExpanded);

    bool cv2DeltaAdded = false;
    for (const auto& d : r.cvDiff.deltas) {
        if (d.elementName == "Var1" && d.cvIndex == 2 && d.changeKind == "added") {
            cv2DeltaAdded = true;
        }
    }
    CHECK("CV diff reports CV2 node added", cv2DeltaAdded);

    // Now modify CV2's Main.mid and compare vBytes vs vBytes2 to verify CV2 modified detection.
    auto vTree2 = roottree::parse(reinterpret_cast<const uint8_t*>(vBytes.data()), vBytes.size());
    auto* cv2Node = findChild(*findChild(*getStyleSession(vTree2.root), "Var1.scn"), "CV2.pdc");
    auto* cv2Mid = findChild(*cv2Node, "Main.mid");
    auto head = build::detail::head(true, 120);
    build::detail::select(head, {120, 0, 8});
    cv2Mid->payload = build::detail::smf(1, {build::detail::track(head, 1536), build::detail::notesTrack({}, 1536)});
    const std::string vBytes2 = encodeTree(vTree2.root);
    const StgDiffReport rMod = diffStgBytes(vBytes, vBytes2);
    bool cv2DeltaModified = false;
    for (const auto& d : rMod.cvDiff.deltas) {
        if (d.elementName == "Var1" && d.cvIndex == 2 && d.changeKind == "modified") {
            cv2DeltaModified = true;
        }
    }
    CHECK("CV diff reports CV2 modified when CV2 leaf bytes change", cv2DeltaModified);
    CHECK("Suite 3 JSON is strict valid RFC-8259 JSON", isValidJson(formatStgDiffJson(r)));
}

void testSuite4MidiSysexAndTimingDiff(const std::string& baseBytes) {
    std::printf("\n[Suite 4] Korg SysEx (F0 42 7F / 3F) byte-offset diff, VLQ >127, channel events & timing\n");
    auto bTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
    auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());

    auto* bMid = findChild(*findChild(*findChild(*getStyleSession(bTree.root), "Intro1.scn"), "Drum.pdc"), "Main.mid");
    auto* vMid = findChild(*findChild(*findChild(*getStyleSession(vTree.root), "Intro1.scn"), "Drum.pdc"), "Main.mid");

    // Baseline format-1 MIDI: F0 42 7F 01 02 03 F7 at (track 0, tick 0), F0 42 3F 10 20 F7 at (track 0, tick 384).
    auto bHead = build::detail::head(true, 120);
    build::detail::select(bHead, {120, 0, 0});
    bHead.push_back({0, 6, makeSmfSysexEvent({0x42, 0x7F, 0x01, 0x02, 0x03, 0xF7})});
    bHead.push_back({384, 6, makeSmfSysexEvent({0x42, 0x3F, 0x10, 0x20, 0xF7})});
    std::vector<build::detail::Ev> bNotes = {
        {0, 1, {char(0x90), char(36), char(100)}},
        {384, 0, {char(0x80), char(36), char(64)}}
    };
    bMid->payload = build::detail::smf(1, {build::detail::track(bHead, 1536), build::detail::track(bNotes, 1536)});

    // Variant format-1 MIDI:
    //  - Tempo 120 -> 132 BPM
    //  - Modifies F0 42 7F byte at offset 4: 0x02 -> 0x09 (F0 42 7F 01 09 03 F7)
    //  - Keeps F0 42 3F at (track 0, tick 384) and adds new F0 42 3F 40 50 60 F7 at (track 1, tick 768)
    //  - Changes note 36 -> 38, adds CC74=100, adds PitchBend, extends track span to 1920
    auto vHead = build::detail::head(true, 132);
    build::detail::select(vHead, {120, 0, 0});
    vHead.push_back({0, 6, makeSmfSysexEvent({0x42, 0x7F, 0x01, 0x09, 0x03, 0xF7})});
    vHead.push_back({384, 6, makeSmfSysexEvent({0x42, 0x3F, 0x10, 0x20, 0xF7})});
    std::vector<build::detail::Ev> vNotes = {
        {0, 1, {char(0x90), char(38), char(100)}},
        {384, 0, {char(0x80), char(38), char(64)}},
        {576, 1, {char(0xB0), char(74), char(100)}},
        {640, 1, {char(0xE0), char(0x10), char(0x44)}},
        {768, 6, makeSmfSysexEvent({0x42, 0x3F, 0x40, 0x50, 0x60, 0xF7})}
    };
    vMid->payload = build::detail::smf(1, {build::detail::track(vHead, 1920), build::detail::track(vNotes, 1920)});

    // Also test a >127-byte SysEx payload (2-byte SMF VLQ) inside format-0 MFX.mid!
    auto* bMfx = findChild(*findChild(*findChild(*findChild(bTree.root, "Main.ssn"), "SongStyle1.scn"), "Synthetic.stc"), "MFX.mid");
    auto* vMfx = findChild(*findChild(*findChild(*findChild(vTree.root, "Main.ssn"), "SongStyle1.scn"), "Synthetic.stc"), "MFX.mid");
    std::vector<uint8_t> longBody(140, 0x11);
    longBody[0] = 0x42;
    longBody[1] = 0x7F;
    longBody.back() = 0xF7;
    std::vector<uint8_t> longBodyVar = longBody;
    longBodyVar[130] = 0x55; // Logical offset 131 (after prepended 0xF0)
    auto bMfxEv = build::detail::head(false, 0);
    bMfxEv.push_back({0, 6, makeSmfSysexEvent(longBody)});
    auto vMfxEv = build::detail::head(false, 0);
    vMfxEv.push_back({0, 6, makeSmfSysexEvent(longBodyVar)});
    bMfx->payload = build::detail::smf(0, {build::detail::track(bMfxEv, 0)});
    vMfx->payload = build::detail::smf(0, {build::detail::track(vMfxEv, 0)});

    const std::string bBytes = encodeTree(bTree.root);
    const std::string vBytes = encodeTree(vTree.root);
    const StgDiffReport r = diffStgBytes(bBytes, vBytes);

    CHECK("both baseline and variant pass validateStgBytes with Korg SysEx",
          r.validation.baseline.validateStgOk && r.validation.variant.validateStgOk);

    bool found7fModified = false;
    bool found3fAdded = false;
    bool foundLongVlqDiff = false;
    bool foundChannelDeltas = false;
    for (const auto& ld : r.midiSysexDiff.leafDiffs) {
        if (ld.leafPath.find("Intro1.scn::Drum.pdc::Main.mid") != std::string::npos) {
            for (const auto& sd : ld.sysexDeltas) {
                if (sd.changeKind == "modified" && sd.trackIdx == 0 && sd.absTick == 0 &&
                    sd.korgClass == "KORG_SYSEX_F0_42_7F" &&
                    sd.manufacturerId == "0x42" &&
                    sd.modelOrFormatId == "0x7F" &&
                    sd.subtypeId == "0x01" &&
                    sd.baselineByteSize == 7u && sd.variantByteSize == 7u &&
                    !sd.baselineSha256.empty() && !sd.variantSha256.empty() &&
                    sd.baselineSha256 != sd.variantSha256 &&
                    sd.changedByteCount == 1u &&
                    sd.changedByteOffsets == std::vector<size_t>{4u}) {
                    found7fModified = true;
                }
                if (sd.changeKind == "added" && sd.trackIdx == 1 && sd.absTick == 768 &&
                    sd.korgClass == "KORG_SYSEX_F0_42_3F" &&
                    sd.manufacturerId == "0x42" && sd.modelOrFormatId == "0x3F" &&
                    sd.variantByteSize == 7u && !sd.variantSha256.empty()) {
                    found3fAdded = true;
                }
            }
            foundChannelDeltas = (ld.notesAdded == 1u && ld.notesRemoved == 1u &&
                                  ld.noteOffsAdded == 1u && ld.noteOffsRemoved == 1u &&
                                  ld.ccAdded == 1u && ld.pitchBendAdded == 1u);
        }
        if (ld.leafPath.find("MFX.mid") != std::string::npos) {
            for (const auto& sd : ld.sysexDeltas) {
                if (sd.changeKind == "modified" && sd.changedByteCount == 1u &&
                    sd.changedByteOffsets == std::vector<size_t>{131u}) {
                    foundLongVlqDiff = true;
                }
            }
        }
    }
    CHECK("Format-1 Korg F0 42 7F modified with header metadata, SHA-256 & exact offset (@4)", found7fModified);
    CHECK("Format-1 Korg F0 42 3F added at (track 1, tick 768) with metadata & SHA-256", found3fAdded);
    CHECK("Format-0 multi-byte VLQ (>127 B) SysEx changed offset (@131)", foundLongVlqDiff);
    CHECK("Channel event deltas (noteOn, noteOff, CC, pitch-bend) exact", foundChannelDeltas);

    bool foundTimingDiff = false;
    for (const auto& td : r.timingDiff.leafDiffs) {
        if (td.leafPath.find("Intro1.scn::Drum.pdc::Main.mid") != std::string::npos) {
            const bool hasTempo = std::find(td.changedFields.begin(), td.changedFields.end(), "tempos") != td.changedFields.end();
            const bool hasSpan = std::find(td.changedFields.begin(), td.changedFields.end(), "trackSpans") != td.changedFields.end();
            foundTimingDiff = hasTempo && hasSpan && td.baseline.ppqn == 384 && td.variant.ppqn == 384;
        }
    }
    CHECK("Timing diff detects Tempo and trackSpans changes", foundTimingDiff);
    CHECK("Suite 4 JSON (SysEx + timing + channel deltas) is strict valid RFC-8259 JSON",
          isValidJson(formatStgDiffJson(r)));
}

void testSuite5FactoryResourceRefDiff(const std::string& baseBytes) {
    std::printf("\n[Suite 5] Factory Sound/DrumKit CC0/CC32/PC Resource-Reference diff\n");
    auto bTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
    auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());

    auto* bMid = findChild(*findChild(*findChild(*getStyleSession(bTree.root), "Var2.scn"), "Drum.pdc"), "Main.mid");
    auto* vMid = findChild(*findChild(*findChild(*getStyleSession(vTree.root), "Var2.scn"), "Drum.pdc"), "Main.mid");

    auto bHead = build::detail::head(true, 120);
    build::detail::select(bHead, {120, 0, 0});
    bHead.push_back({384, 3, {char(0xB0), 0, char(120)}});
    bHead.push_back({384, 4, {char(0xB0), 32, char(0)}});
    bHead.push_back({384, 5, {char(0xC0), char(16)}});
    bMid->payload = build::detail::smf(1, {build::detail::track(bHead, 1536), build::detail::notesTrack({}, 1536)});

    auto vHead = build::detail::head(true, 120);
    build::detail::select(vHead, {120, 0, 8});
    vHead.push_back({384, 3, {char(0xB0), 0, char(120)}});
    vHead.push_back({384, 4, {char(0xB0), 32, char(0)}});
    vHead.push_back({384, 5, {char(0xC0), char(24)}});
    vMid->payload = build::detail::smf(1, {build::detail::track(vHead, 1536), build::detail::notesTrack({}, 1536)});

    const StgDiffReport r = diffStgBytes(encodeTree(bTree.root), encodeTree(vTree.root));
    CHECK("Factory resource changes keep hygiene CLEAN", r.hygiene.clean);

    bool foundTick0 = false;
    bool foundInClip = false;
    for (const auto& d : r.resourceRefDiff.deltas) {
        if (d.leafPath.find("Var2.scn::Drum.pdc::Main.mid") != std::string::npos) {
            if (d.scope == "tick0" && d.changeKind == "changed" &&
                d.baselineMsb == 120 && d.baselineLsb == 0 && d.baselineProgram == 0 &&
                d.variantMsb == 120 && d.variantLsb == 0 && d.variantProgram == 8) {
                foundTick0 = true;
            }
            if (d.scope == "in_clip" && d.absTick == 384 && d.changeKind == "changed" &&
                d.baselineProgram == 16 && d.variantProgram == 24) {
                foundInClip = true;
            }
        }
    }
    CHECK("Resource-reference diff reports tick0 DrumKit change 120:0:0 -> 120:0:8", foundTick0);
    CHECK("Resource-reference diff reports in-clip PC change at tick 384 (16 -> 24)", foundInClip);
    CHECK("Suite 5 JSON is strict valid RFC-8259 JSON", isValidJson(formatStgDiffJson(r)));
}

void testSuite6HygieneFailClosed(const std::string& baseBytes) {
    std::printf("\n[Suite 6] NATIVE_SOUND_WRITE_HOLD fixture hygiene fail-closed (library + CLI)\n");
    const fs::path workDir = makeTempWorkDir("hygiene");
    const fs::path basePath = workDir / "baseline.stg";
    CHECK("write baseline fixture", writeFileBytes(basePath, baseBytes));

    auto verifyCliFailsClosed = [&](const std::string& label, const std::string& badVariantBytes,
                                    const std::string& expectedCategory, bool passAllowUnvalidated) {
        const StgDiffReport r = diffStgBytes(baseBytes, badVariantBytes);
        bool sawCat = false;
        for (const auto& v : r.hygiene.violations) {
            if (v.category == expectedCategory && v.side == "variant") {
                sawCat = true;
            }
        }
        CHECK((label + ": library flags " + expectedCategory).c_str(),
              !r.hygiene.clean && sawCat && isValidJson(formatStgDiffJson(r)));

        const fs::path varPath = workDir / (label + ".stg");
        const fs::path jsonOut = workDir / (label + ".json");
        const fs::path mdOut = workDir / (label + ".md");
        CHECK((label + ": write bad variant").c_str(), writeFileBytes(varPath, badVariantBytes));

        std::vector<std::string> cmd = {
            STG_DIFF_BIN,
            "--baseline", basePath.string(),
            "--variant", varPath.string(),
            "--json-out", jsonOut.string(),
            "--md-out", mdOut.string()
        };
        if (passAllowUnvalidated) {
            cmd.push_back("--allow-unvalidated");
        }
        std::string out;
        const int rc = runSubprocess(cmd, out);
        CHECK((label + ": CLI exits non-zero & writes zero output files").c_str(),
              rc != 0 && !fs::exists(jsonOut) && !fs::exists(mdOut) && countTempOrBackupFiles(workDir) == 0);
    };

    // Case A: User-bank MSB 121 LSB 64 with PC (even under --allow-unvalidated!)
    {
        auto t = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* mid = findChild(*findChild(*findChild(*getStyleSession(t.root), "Intro1.scn"), "Drum.pdc"), "Main.mid");
        auto h = build::detail::head(true, 120);
        build::detail::select(h, {121, 64, 5});
        mid->payload = build::detail::smf(1, {build::detail::track(h, 1536), build::detail::notesTrack({}, 1536)});
        verifyCliFailsClosed("user_bank_121_64", encodeTree(t.root), "USER_BANK", true);
    }

    // Case B: Dangling User-bank MSB 120 LSB 75 without PC
    {
        auto t = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* mid = findChild(*findChild(*findChild(*getStyleSession(t.root), "Intro1.scn"), "Drum.pdc"), "Main.mid");
        auto h = build::detail::head(true, 120);
        build::detail::select(h, {120, 0, 0});
        h.push_back({192, 6, {char(0xB1), 0, char(120)}});
        h.push_back({193, 6, {char(0xB1), 32, char(75)}});
        mid->payload = build::detail::smf(1, {build::detail::track(h, 1536), build::detail::notesTrack({}, 1536)});
        verifyCliFailsClosed("dangling_user_bank_120_75", encodeTree(t.root), "USER_BANK", true);
    }

    // Case C: XML-entity-encoded PCM/SAMPLE.KSF
    {
        auto t = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* drum = findChild(*findChild(*getStyleSession(t.root), "Intro1.scn"), "Drum.pdc");
        drum->children.push_back(build::detail::leaf(
            "Note.xml", "<PARAMS ref=\"&#80;CM/SAMPLE.KSF\"/>"));
        verifyCliFailsClosed("entity_encoded_pcm_ksf", encodeTree(t.root), "FORBIDDEN_ARTIFACT", true);
    }

    // Case D: Comment-split PCM<!--x-->/SAMPLE.KSF + USERDK + RAM.KMP + OC31 binary header
    {
        auto t = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* drum = findChild(*findChild(*getStyleSession(t.root), "Intro1.scn"), "Drum.pdc");
        drum->children.push_back(build::detail::leaf("Obf.xml", "<PARAMS>PCM<!--x-->/SAMPLE.KSF</PARAMS>"));
        verifyCliFailsClosed("comment_split_pcm_ksf", encodeTree(t.root), "FORBIDDEN_ARTIFACT", false);
    }
    {
        auto t = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* drum = findChild(*findChild(*getStyleSession(t.root), "Intro1.scn"), "Drum.pdc");
        drum->children.push_back(build::detail::leaf("Ref.xml", "<PARAMS kit=\"USERDK01.PCG\"/>"));
        verifyCliFailsClosed("userdk_pcg_token", encodeTree(t.root), "FORBIDDEN_ARTIFACT", true);
    }
    {
        auto t = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* drum = findChild(*findChild(*getStyleSession(t.root), "Intro1.scn"), "Drum.pdc");
        drum->children.push_back(build::detail::leaf("Raw.bin", std::string("OC31\x00\x01\x02\x03", 8)));
        verifyCliFailsClosed("oc31_binary_header", encodeTree(t.root), "FORBIDDEN_ARTIFACT", true);
    }

    // Case E: Disguised MIDI / malformed RootTree fails closed even with --allow-unvalidated
    {
        const fs::path badPath = workDir / "disguised.stg";
        const fs::path jsonOut = workDir / "disguised.json";
        CHECK("write disguised SMF", writeFileBytes(badPath, "MThd\x00\x00\x00\x06\x00\x00\x00\x01\x01\x80"));
        std::string out;
        const int rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", badPath.string(),
            "--json-out", jsonOut.string(), "--allow-unvalidated"
        }, out);
        CHECK("Disguised SMF fails closed with zero output", rc != 0 && !fs::exists(jsonOut));
    }

    std::error_code ec;
    fs::remove_all(workDir, ec);
}

void testSuite7DeterminismLocalePathLeakAndCliSafety(const std::string& baseBytes) {
    std::printf("\n[Suite 7] Determinism, classic locale, zero path leaks, atomic non-overwrite & TSan concurrency\n");

    // Create a clean single-property variant.
    auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
    auto* vDesc = findChild(*findChild(*getStyleSession(vTree.root), "Var1.scn"), "SceneDescription.xml");
    const size_t at = vDesc->payload.find("numerator=\"4\"");
    CHECK("found numerator in Var1", at != std::string::npos);
    vDesc->payload.replace(at, 13, "numerator=\"3\"");
    const std::string varBytes = encodeTree(vTree.root);

    // Classic-locale determinism under a hostile comma-grouping global locale.
    {
        const std::locale prevGlobal = std::locale::global(std::locale(std::locale::classic(), new HostileGroupingPunct()));
        StgDiffOptions opts;
        opts.pairLabel = "locale_det_pair";
        opts.changedProperty = "TimeSignature";
        opts.baselineLabel = std::string("/") + "fake_host" + "/deep/dir/base_pair.stg";
        opts.variantLabel = std::string("/") + "fake_host" + "/deep/dir/var_pair.stg";

        const StgDiffReport r1 = diffStgBytes(baseBytes, varBytes, opts);
        const StgDiffReport r2 = diffStgBytes(baseBytes, varBytes, opts);
        const std::string j1 = formatStgDiffJson(r1);
        const std::string j2 = formatStgDiffJson(r2);
        const std::string m1 = formatStgDiffMarkdown(r1);
        const std::string m2 = formatStgDiffMarkdown(r2);
        std::locale::global(prevGlobal);

        CHECK("JSON serialization is deterministic under hostile locale", j1 == j2 && !j1.empty());
        CHECK("Markdown serialization is deterministic under hostile locale", m1 == m2 && !m1.empty());
        CHECK("JSON numbers are classic-locale ungrouped (no comma-grouped byteSize)",
              j1.find("\"baselineByteSize\": " + std::to_string(baseBytes.size())) != std::string::npos);
        CHECK("Sanitized labels strip directory prefixes",
              r1.baselineLabel == "base_pair.stg" && r1.variantLabel == "var_pair.stg" &&
              j1.find("fake_host") == std::string::npos && m1.find("fake_host") == std::string::npos);
    }

    // CLI subprocess: atomic output, zero path leaks, non-overwrite, transactional safety, --overwrite, --allow-unvalidated.
    const fs::path workDir = makeTempWorkDir("cli_safety");
    const fs::path basePath = workDir / "pair01_base.stg";
    const fs::path varPath = workDir / "pair01_var.stg";
    const fs::path jsonOut = workDir / "evidence.json";
    const fs::path mdOut = workDir / "evidence.md";
    CHECK("write CLI test fixtures", writeFileBytes(basePath, baseBytes) && writeFileBytes(varPath, varBytes));

    std::string out;
    int rc = runSubprocess({
        STG_DIFF_BIN,
        "--baseline", basePath.string(),
        "--variant", varPath.string(),
        "--label", "pair01_meter",
        "--property", "TimeSignature",
        "--json-out", jsonOut.string(),
        "--md-out", mdOut.string()
    }, out);
    CHECK("CLI succeeds on valid pair", rc == 0 && fs::exists(jsonOut) && fs::exists(mdOut));
    CHECK("CLI leaves zero temp/backup files", countTempOrBackupFiles(workDir) == 0);

    const std::string savedJson = readFileBytes(jsonOut);
    const std::string savedMd = readFileBytes(mdOut);
    const std::string dirToken = workDir.filename().string();
    const std::string parentDirStr = workDir.parent_path().string();
    CHECK("Saved JSON has zero local directory path leaks",
          isValidJson(savedJson) &&
          savedJson.find(workDir.string()) == std::string::npos &&
          savedJson.find(dirToken) == std::string::npos &&
          savedJson.find(parentDirStr) == std::string::npos &&
          savedJson.find("\"baselineLabel\": \"pair01_base.stg\"") != std::string::npos &&
          savedJson.find("\"variantLabel\": \"pair01_var.stg\"") != std::string::npos);
    CHECK("Saved Markdown has zero local directory path leaks",
          savedMd.find(workDir.string()) == std::string::npos &&
          savedMd.find(dirToken) == std::string::npos &&
          savedMd.find(parentDirStr) == std::string::npos &&
          savedMd.find("NF-12A DIFFERENTIAL EVIDENCE ONLY") != std::string::npos);

    // Non-overwrite protection & transactional rollback: replace mdOut with sentinel, remove jsonOut, run without --overwrite.
    const std::string sentinel = "SENTINEL_DO_NOT_CLOBBER\n";
    fs::remove(jsonOut);
    CHECK("write sentinel to mdOut", writeFileBytes(mdOut, sentinel));
    rc = runSubprocess({
        STG_DIFF_BIN,
        "--baseline", basePath.string(),
        "--variant", varPath.string(),
        "--json-out", jsonOut.string(),
        "--md-out", mdOut.string()
    }, out);
    CHECK("Non-overwrite fails closed transactionally (neither jsonOut created nor mdOut clobbered)",
          rc != 0 && !fs::exists(jsonOut) && readFileBytes(mdOut) == sentinel &&
          countTempOrBackupFiles(workDir) == 0);

    // Explicit --overwrite replaces sentinel atomically.
    rc = runSubprocess({
        STG_DIFF_BIN,
        "--baseline", basePath.string(),
        "--variant", varPath.string(),
        "--json-out", jsonOut.string(),
        "--md-out", mdOut.string(),
        "--overwrite"
    }, out);
    CHECK("Explicit --overwrite succeeds atomically",
          rc == 0 && fs::exists(jsonOut) && readFileBytes(mdOut) != sentinel &&
          countTempOrBackupFiles(workDir) == 0);

    // Refuses to overwrite protected input .stg even with --overwrite!
    rc = runSubprocess({
        STG_DIFF_BIN,
        "--baseline", basePath.string(),
        "--variant", varPath.string(),
        "--json-out", basePath.string(),
        "--overwrite"
    }, out);
    CHECK("Refuses to overwrite input .stg even with --overwrite",
          rc != 0 && readFileBytes(basePath) == baseBytes && countTempOrBackupFiles(workDir) == 0);

    // Clean-hygiene experimental CV2 .stg: fails without --allow-unvalidated, succeeds with --allow-unvalidated.
    auto cv2Tree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
    auto* cv2Var1 = findChild(*getStyleSession(cv2Tree.root), "Var1.scn");
    roottree::Node cv2Branch = *findChild(*cv2Var1, "Drum.pdc");
    cv2Branch.name = "CV2.pdc";
    cv2Var1->children.push_back(cv2Branch);
    const fs::path cv2Path = workDir / "exp_cv2.stg";
    const fs::path cv2Json = workDir / "exp_cv2.json";
    CHECK("write clean experimental CV2 .stg", writeFileBytes(cv2Path, encodeTree(cv2Tree.root)));

    rc = runSubprocess({
        STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", cv2Path.string(),
        "--json-out", cv2Json.string()
    }, out);
    CHECK("Unvalidated experimental CV2 fails closed by default", rc != 0 && !fs::exists(cv2Json));

    rc = runSubprocess({
        STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", cv2Path.string(),
        "--json-out", cv2Json.string(), "--allow-unvalidated"
    }, out);
    CHECK("Clean-hygiene experimental CV2 succeeds with --allow-unvalidated",
          rc == 0 && fs::exists(cv2Json) &&
          readFileBytes(cv2Json).find("\"cvDiffCount\"") != std::string::npos);

    // Multi-threaded read-only concurrency check (for Gate D TSan).
    {
        const std::string expectedJson = formatStgDiffJson(diffStgBytes(baseBytes, varBytes));
        std::vector<std::thread> threads;
        std::vector<uint8_t> okFlags(8, 0u);
        for (size_t t = 0; t < 8; ++t) {
            threads.emplace_back([&, t]() {
                bool localOk = true;
                for (int iter = 0; iter < 6; ++iter) {
                    const auto r = diffStgBytes(baseBytes, varBytes);
                    if (formatStgDiffJson(r) != expectedJson) {
                        localOk = false;
                    }
                }
                okFlags[t] = localOk ? 1u : 0u;
            });
        }
        for (auto& th : threads) {
            th.join();
        }
        bool allOk = true;
        for (uint8_t b : okFlags) {
            allOk = allOk && (b != 0u);
        }
        CHECK("8-thread concurrent read-only diffStgBytes is deterministic & race-free", allOk);
    }

    std::error_code ec;
    fs::remove_all(workDir, ec);
}

void testSuite8ReviewP1Regressions(const std::string& baseBytes) {
    std::printf("\n[Suite 8] Cross-model review P1 #1..#9 regressions\n");
    const fs::path workDir = makeTempWorkDir("p1_reg");
    const fs::path basePath = workDir / "base.stg";
    CHECK("P1 setup: write baseline", writeFileBytes(basePath, baseBytes));

    // P1 #1a: Non-.mid leaf with MThd magic header carrying User-bank is detected & blocked (even --allow-unvalidated)
    {
        auto t = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* var1 = findChild(*getStyleSession(t.root), "Var1.scn");
        auto h = build::detail::head(true, 120);
        build::detail::select(h, {121, 64, 3});
        const std::string smfBytes = build::detail::smf(1, {build::detail::track(h, 1536), build::detail::notesTrack({}, 1536)});
        var1->children.push_back(build::detail::leaf("DisguisedMidi.bin", smfBytes));
        const std::string varBytes = encodeTree(t.root);

        const StgDiffReport r = diffStgBytes(baseBytes, varBytes);
        bool sawUserBank = false;
        for (const auto& v : r.hygiene.violations) {
            if (v.side == "variant" && v.category == "USER_BANK" &&
                v.path.find("DisguisedMidi.bin") != std::string::npos) {
                sawUserBank = true;
            }
        }
        CHECK("P1 #1a: MThd magic leaf without .mid suffix triggers USER_BANK hygiene violation",
              !r.hygiene.clean && sawUserBank);

        const fs::path varPath = workDir / "p1_magic_ub.stg";
        const fs::path jsonOut = workDir / "p1_magic_ub.json";
        CHECK("P1 #1a: write magic MThd variant", writeFileBytes(varPath, varBytes));
        std::string out;
        const int rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", varPath.string(),
            "--json-out", jsonOut.string(), "--allow-unvalidated"
        }, out);
        CHECK("P1 #1a: CLI fails closed on non-.mid MThd User-bank even with --allow-unvalidated",
              rc != 0 && !fs::exists(jsonOut));
    }

    // P1 #1b: Truncated SMF track after User-bank CC0/CC32 resolves incrementally AND fails hygiene closed
    {
        auto t = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* mid = findChild(*findChild(*findChild(*getStyleSession(t.root), "Intro1.scn"), "Drum.pdc"), "Main.mid");
        auto h = build::detail::head(true, 120);
        build::detail::select(h, {121, 64, 2});
        std::string smf = build::detail::smf(1, {build::detail::track(h, 1536), build::detail::notesTrack({}, 1536)});
        // Truncate track 2 so SMF parse fails after track 1 already emitted User-bank 121:64:2.
        smf.resize(smf.size() - 5);
        mid->payload = smf;
        const std::string varBytes = encodeTree(t.root);

        const StgDiffReport r = diffStgBytes(baseBytes, varBytes);
        bool sawUb = false;
        bool sawParseFail = false;
        for (const auto& v : r.hygiene.violations) {
            if (v.side == "variant" && v.category == "USER_BANK") {
                sawUb = true;
            }
            if (v.side == "variant" && v.category == "MIDI_PARSE_FAILED") {
                sawParseFail = true;
            }
        }
        CHECK("P1 #1b: truncated SMF flags BOTH incremental USER_BANK and MIDI_PARSE_FAILED",
              !r.hygiene.clean && sawUb && sawParseFail);

        const fs::path varPath = workDir / "p1_trunc.stg";
        const fs::path jsonOut = workDir / "p1_trunc.json";
        CHECK("P1 #1b: write truncated SMF variant", writeFileBytes(varPath, varBytes));
        std::string out;
        const int rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", varPath.string(),
            "--json-out", jsonOut.string(), "--allow-unvalidated"
        }, out);
        CHECK("P1 #1b: CLI fails closed on truncated SMF even with --allow-unvalidated",
              rc != 0 && !fs::exists(jsonOut));
    }

    // P1 #2: Zero raw private SysEx payload dumps in JSON or Markdown
    {
        auto bTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* bMid = findChild(*findChild(*findChild(*getStyleSession(bTree.root), "Intro1.scn"), "Drum.pdc"), "Main.mid");
        auto* vMid = findChild(*findChild(*findChild(*getStyleSession(vTree.root), "Intro1.scn"), "Drum.pdc"), "Main.mid");
        auto bH = build::detail::head(true, 120);
        build::detail::select(bH, {120, 0, 0});
        bH.push_back({0, 6, makeSmfSysexEvent({0x42, 0x7F, 0x05, 0x5A, 0x5B, 0x5C, 0x5D, 0xF7})});
        auto vH = build::detail::head(true, 120);
        build::detail::select(vH, {120, 0, 0});
        vH.push_back({0, 6, makeSmfSysexEvent({0x42, 0x7F, 0x05, 0x5A, 0x6E, 0x5C, 0x5D, 0xF7})});
        bMid->payload = build::detail::smf(1, {build::detail::track(bH, 1536), build::detail::notesTrack({}, 1536)});
        vMid->payload = build::detail::smf(1, {build::detail::track(vH, 1536), build::detail::notesTrack({}, 1536)});

        const StgDiffReport r = diffStgBytes(encodeTree(bTree.root), encodeTree(vTree.root));
        const std::string json = formatStgDiffJson(r);
        const std::string md = formatStgDiffMarkdown(r);
        CHECK("P1 #2: JSON/MD emit metadata + SHA-256 + offset without raw SysEx payload bytes",
              isValidJson(json) &&
              json.find("5A 5B") == std::string::npos &&
              json.find("5B 5C") == std::string::npos &&
              json.find("6E 5C") == std::string::npos &&
              md.find("5A 5B") == std::string::npos &&
              md.find("6E 5C") == std::string::npos &&
              json.find("\"changedByteOffsets\": [5]") != std::string::npos &&
              json.find("\"manufacturerId\": \"0x42\"") != std::string::npos);
    }

    // P1 #3: Path sanitization across ALL rendered output fields (hypotheses, XML attr/text, labels)
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* var1 = findChild(*getStyleSession(vTree.root), "Var1.scn");
        const std::string macHomePath = std::string("/") + "Users" + "/alice/private/style.stg";
        const std::string unixTmpPath = std::string("/") + "tmp" + "/scratch_dir/out.stg";
        const std::string macVarPath = std::string("/") + "var" + "/folders/ab/cd/T/temp.stg";
        const std::string winPath = "C:\\Work\\Secret\\pair.stg";

        var1->children.push_back(build::detail::leaf(
            "MetaLeak.xml",
            "<PARAMS pathAttr=\"" + macHomePath + "\" winAttr=\"" + winPath + "\">" +
                "note " + unixTmpPath + " and " + macVarPath + "</PARAMS>"));

        StgDiffOptions opts;
        opts.pairLabel = macHomePath;
        opts.changedProperty = unixTmpPath;
        opts.baselineLabel = winPath;
        opts.variantLabel = macVarPath;
        opts.engineeringHypotheses = {
            "Compare " + macHomePath + " against " + unixTmpPath + " and " + macVarPath + " or " + winPath
        };
        const StgDiffReport r = diffStgBytes(baseBytes, encodeTree(vTree.root), opts);
        const std::string json = formatStgDiffJson(r);
        const std::string md = formatStgDiffMarkdown(r);
        const std::string usersPrefix = std::string("/") + "Users" + "/";
        const std::string tmpPrefix = std::string("/") + "tmp" + "/";
        const std::string varFoldersPrefix = std::string("/") + "var" + "/folders/";

        CHECK("P1 #3: JSON redacts sensitive OS paths across labels & XML and rejects path-bearing hypotheses fail-closed",
              isValidJson(json) &&
              !r.hypothesisValidationOk && r.engineeringHypotheses.empty() &&
              json.find(usersPrefix) == std::string::npos &&
              json.find(tmpPrefix) == std::string::npos &&
              json.find(varFoldersPrefix) == std::string::npos &&
              json.find("C:\\\\Work") == std::string::npos &&
              json.find("alice") == std::string::npos &&
              json.find("[REDACTED_SENSITIVE_PATH:sha256=") != std::string::npos);
        CHECK("P1 #3: Markdown redacts sensitive OS paths across labels & XML and rejects path-bearing hypotheses fail-closed",
              md.find(usersPrefix) == std::string::npos &&
              md.find(tmpPrefix) == std::string::npos &&
              md.find(varFoldersPrefix) == std::string::npos &&
              md.find("C:\\Work") == std::string::npos &&
              md.find("alice") == std::string::npos &&
              md.find("[REDACTED_SENSITIVE_PATH:sha256=") != std::string::npos);
    }

    // P1 #4 & P1 #5: Dirfd O_NOFOLLOW symlink ancestor/target rejection & (st_dev, st_ino) input hard-link aliasing
    {
        const fs::path realDir = workDir / "real_out_dir";
        const fs::path symDir = workDir / "sym_out_dir";
        fs::create_directories(realDir);
        fs::create_directory_symlink(realDir, symDir);
        const fs::path symAncJson = symDir / "blocked.json";
        std::string out;
        int rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--json-out", symAncJson.string()
        }, out);
        CHECK("P1 #4a: CLI rejects symlink ancestor directory via dirfd O_NOFOLLOW",
              rc != 0 && !fs::exists(realDir / "blocked.json") && countTempOrBackupFiles(realDir) == 0);

        const fs::path victimFile = workDir / "victim.txt";
        const fs::path symTarget = workDir / "sym_target.json";
        CHECK("P1 #4b: write victim sentinel", writeFileBytes(victimFile, "VICTIM_INTACT\n"));
        fs::create_symlink(victimFile, symTarget);
        rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--json-out", symTarget.string(), "--overwrite"
        }, out);
        CHECK("P1 #4b: CLI rejects symlink target even with --overwrite",
              rc != 0 && readFileBytes(victimFile) == "VICTIM_INTACT\n" && countTempOrBackupFiles(workDir) == 0);

        const fs::path hardLinkAlias = workDir / "alias_to_baseline.json";
        fs::create_hard_link(basePath, hardLinkAlias);
        rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--json-out", hardLinkAlias.string(), "--overwrite"
        }, out);
        CHECK("P1 #4c: CLI rejects hard-linked alias to input via (st_dev, st_ino) even with --overwrite",
              rc != 0 && readFileBytes(basePath) == baseBytes && countTempOrBackupFiles(workDir) == 0);
        fs::remove(hardLinkAlias);
    }

    // P1 #6: Unambiguous duplicate-sibling path encoding (x, x, and literal x[0] never collide or drop)
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* var1 = findChild(*getStyleSession(vTree.root), "Var1.scn");
        var1->children.push_back(build::detail::leaf("x", "dup_first"));
        var1->children.push_back(build::detail::leaf("x", "dup_second"));
        var1->children.push_back(build::detail::leaf("x[0]", "literal_bracket"));
        var1->children.push_back(build::detail::leaf("a%b", "literal_percent"));

        const StgDiffReport r = diffStgBytes(baseBytes, encodeTree(vTree.root));
        bool sawX0 = false;
        bool sawX1 = false;
        bool sawLitBracket = false;
        bool sawLitPercent = false;
        for (const auto& d : r.rootTreeDiff.deltas) {
            if (d.path.find("::Var1.scn::x[0]") != std::string::npos && d.changeKind == "added") {
                sawX0 = true;
            }
            if (d.path.find("::Var1.scn::x[1]") != std::string::npos && d.changeKind == "added") {
                sawX1 = true;
            }
            if (d.path.find("::Var1.scn::x%5B0%5D") != std::string::npos && d.changeKind == "added") {
                sawLitBracket = true;
            }
            if (d.path.find("::Var1.scn::a%25b") != std::string::npos && d.changeKind == "added") {
                sawLitPercent = true;
            }
        }
        CHECK("P1 #6: siblings x, x, x[0], and a%b encoded unambiguously with zero dropped nodes",
              sawX0 && sawX1 && sawLitBracket && sawLitPercent &&
              r.rootTreeDiff.variantNodeCount == r.rootTreeDiff.baselineNodeCount + 4u);
    }

    // P1 #7: Ordered mixed-text XML preservation
    {
        auto bTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* bVar1 = findChild(*getStyleSession(bTree.root), "Var1.scn");
        auto* vVar1 = findChild(*getStyleSession(vTree.root), "Var1.scn");
        bVar1->children.push_back(build::detail::leaf("Mixed1.xml", "<a>before<b/>after</a>"));
        vVar1->children.push_back(build::detail::leaf("Mixed1.xml", "<a>after<b/>before</a>"));
        bVar1->children.push_back(build::detail::leaf("Mixed2.xml", "<a>before<b/></a>"));
        vVar1->children.push_back(build::detail::leaf("Mixed2.xml", "<a><b/>before</a>"));

        const StgDiffReport r = diffStgBytes(encodeTree(bTree.root), encodeTree(vTree.root));
        bool sawText0Swap = false;
        bool sawText1Swap = false;
        bool sawMixedReorder = false;
        for (const auto& c : r.xmlDiff.changes) {
            if (c.leafPath.find("Mixed1.xml") != std::string::npos &&
                c.elementPath == "a::#text[0]" && c.changeKind == "text_changed" &&
                c.baselineValue == "before" && c.variantValue == "after") {
                sawText0Swap = true;
            }
            if (c.leafPath.find("Mixed1.xml") != std::string::npos &&
                c.elementPath == "a::#text[1]" && c.changeKind == "text_changed" &&
                c.baselineValue == "after" && c.variantValue == "before") {
                sawText1Swap = true;
            }
            if (c.leafPath.find("Mixed2.xml") != std::string::npos &&
                c.elementPath == "a" && c.changeKind == "mixed_content_reordered" &&
                c.baselineValue == "#text,<b>" && c.variantValue == "<b>,#text") {
                sawMixedReorder = true;
            }
        }
        CHECK("P1 #7: <a>before<b/>after</a> vs <a>after<b/>before</a> distinguished",
              sawText0Swap && sawText1Swap);
        CHECK("P1 #7: <a>before<b/></a> vs <a><b/>before</a> reports mixed_content_reordered",
              sawMixedReorder);
    }

    // P1 #8: Multi-packet F0/F7 SysEx continuation reassembly (byte change + packetization change)
    {
        auto bTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto vModTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto vPktTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());

        auto* bMid = findChild(*findChild(*findChild(*getStyleSession(bTree.root), "Intro1.scn"), "Drum.pdc"), "Main.mid");
        auto* vModMid = findChild(*findChild(*findChild(*getStyleSession(vModTree.root), "Intro1.scn"), "Drum.pdc"), "Main.mid");
        auto* vPktMid = findChild(*findChild(*findChild(*getStyleSession(vPktTree.root), "Intro1.scn"), "Drum.pdc"), "Main.mid");

        // Baseline: 2-packet SysEx -> F0 42 7F 01 10 (tick 0) + F7 20 30 F7 (tick 48) => logical F0 42 7F 01 10 20 30 F7 (8 bytes)
        auto bH = build::detail::head(true, 120);
        build::detail::select(bH, {120, 0, 0});
        bH.push_back({0, 6, makeSmfSysexEvent({0x42, 0x7F, 0x01, 0x10})});
        bH.push_back({48, 6, makeSmfContinuationEvent({0x20, 0x30, 0xF7})});
        bMid->payload = build::detail::smf(1, {build::detail::track(bH, 1536), build::detail::notesTrack({}, 1536)});

        // Variant 1: 2-packet SysEx with byte at logical offset 6 changed (0x30 -> 0x44)
        auto vModH = build::detail::head(true, 120);
        build::detail::select(vModH, {120, 0, 0});
        vModH.push_back({0, 6, makeSmfSysexEvent({0x42, 0x7F, 0x01, 0x10})});
        vModH.push_back({48, 6, makeSmfContinuationEvent({0x20, 0x44, 0xF7})});
        vModMid->payload = build::detail::smf(1, {build::detail::track(vModH, 1536), build::detail::notesTrack({}, 1536)});

        // Variant 2: identical logical bytes in 1 single packet at tick 0 -> packetization_changed
        auto vPktH = build::detail::head(true, 120);
        build::detail::select(vPktH, {120, 0, 0});
        vPktH.push_back({0, 6, makeSmfSysexEvent({0x42, 0x7F, 0x01, 0x10, 0x20, 0x30, 0xF7})});
        vPktMid->payload = build::detail::smf(1, {build::detail::track(vPktH, 1536), build::detail::notesTrack({}, 1536)});

        const StgDiffReport rMod = diffStgBytes(encodeTree(bTree.root), encodeTree(vModTree.root));
        bool sawMultiMod = false;
        for (const auto& ld : rMod.midiSysexDiff.leafDiffs) {
            for (const auto& sd : ld.sysexDeltas) {
                if (sd.changeKind == "modified" && sd.korgClass == "KORG_SYSEX_F0_42_7F" &&
                    sd.baselineByteSize == 8u && sd.variantByteSize == 8u &&
                    sd.baselinePacketCount == 2u && sd.variantPacketCount == 2u &&
                    sd.baselinePacketTicks == std::vector<uint64_t>({0u, 48u}) &&
                    sd.changedByteCount == 1u &&
                    sd.changedByteOffsets == std::vector<size_t>{6u}) {
                    sawMultiMod = true;
                }
            }
        }
        CHECK("P1 #8a: multi-packet F0/F7 SysEx reassembles, classifies, and reports exact logical offset (@6)",
              sawMultiMod && isValidJson(formatStgDiffJson(rMod)));

        const StgDiffReport rPkt = diffStgBytes(encodeTree(bTree.root), encodeTree(vPktTree.root));
        bool sawPktChange = false;
        for (const auto& ld : rPkt.midiSysexDiff.leafDiffs) {
            for (const auto& sd : ld.sysexDeltas) {
                if (sd.changeKind == "packetization_changed" &&
                    sd.baselineSha256 == sd.variantSha256 &&
                    sd.baselinePacketCount == 2u && sd.variantPacketCount == 1u &&
                    sd.baselinePacketTicks == std::vector<uint64_t>({0u, 48u}) &&
                    sd.variantPacketTicks == std::vector<uint64_t>({0u}) &&
                    sd.changedByteCount == 0u) {
                    sawPktChange = true;
                }
            }
        }
        CHECK("P1 #8b: multi-packet vs single-packet identical logical SysEx reports packetization_changed",
              sawPktChange);
    }

    // P1 #9: Independent Note-Off delta accounting even when 2048-entry detail list is saturated
    {
        auto bTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* bMid = findChild(*findChild(*findChild(*getStyleSession(bTree.root), "Var3.scn"), "Drum.pdc"), "Main.mid");
        auto* vMid = findChild(*findChild(*findChild(*getStyleSession(vTree.root), "Var3.scn"), "Drum.pdc"), "Main.mid");

        auto head = build::detail::head(true, 120);
        build::detail::select(head, {120, 0, 0});

        std::vector<build::detail::Ev> bEv = {
            {1000, 0, {char(0x80), char(40), char(64)}},
            {1010, 0, {char(0x80), char(41), char(64)}}
        };
        std::vector<build::detail::Ev> vEv;
        for (uint32_t i = 0; i < 2100; ++i) {
            vEv.push_back({i, 1, {char(0xB0), char(74), char(i % 128)}});
        }
        vEv.push_back({2200, 0, {char(0x80), char(50), char(64)}});
        vEv.push_back({2210, 0, {char(0x80), char(51), char(64)}});
        vEv.push_back({2220, 0, {char(0x80), char(52), char(64)}});

        bMid->payload = build::detail::smf(1, {build::detail::track(head, 2300), build::detail::track(bEv, 2300)});
        vMid->payload = build::detail::smf(1, {build::detail::track(head, 2300), build::detail::track(vEv, 2300)});

        const StgDiffReport r = diffStgBytes(encodeTree(bTree.root), encodeTree(vTree.root));
        bool sawExactNoteOffs = false;
        for (const auto& ld : r.midiSysexDiff.leafDiffs) {
            if (ld.leafPath.find("Var3.scn::Drum.pdc::Main.mid") != std::string::npos) {
                sawExactNoteOffs =
                    ld.channelEventDeltasTruncated &&
                    ld.channelEventDeltas.size() == 2048u &&
                    ld.ccAdded == 2100u &&
                    ld.noteOffsAdded == 3u &&
                    ld.noteOffsRemoved == 2u &&
                    r.midiSysexDiff.totalChannelEventDeltas == 2105u;
            }
        }
        const std::string json = formatStgDiffJson(r);
        CHECK("P1 #9: Note-Off counts (+3/-2) and totalChannelEventDeltas (2105) stay exact past 2048 detail cap",
              sawExactNoteOffs && isValidJson(json) &&
              json.find("\"noteOffsAdded\": 3") != std::string::npos &&
              json.find("\"noteOffsRemoved\": 2") != std::string::npos);
    }

    std::error_code ec;
    fs::remove_all(workDir, ec);
}

void testSuite9Round2ReviewRegressions(const std::string& baseBytes) {
    std::printf("\n[Suite 9] Cross-model Round-2 review P1 #1..#8 + P2 #9 regressions\n");
    const fs::path workDir = makeTempWorkDir("r2_reg");
    const fs::path basePath = workDir / "base.stg";
    CHECK("R2 setup: write baseline", writeFileBytes(basePath, baseBytes));

    // R2 P1 #1: Unconditional absolute-path redaction regardless of preceding char & across all roots
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* var1 = findChild(*getStyleSession(vTree.root), "Var1.scn");
        const std::string adv1 = std::string("source=/opt/project/") + "Users" + "/alice/file";
        const std::string adv2 = std::string("prefix/") + "Users" + "/bob/secret.stg";
        const std::string adv3 = "dir=/usr/local/share/priv and log=/var/log/a.log and home=~/priv/b.stg";
        const std::string adv4 = "win=D:\\Secret\\pair.stg and unc=\\\\filesrv\\share\\a.stg";

        var1->children.push_back(build::detail::leaf(
            "AdvPaths.xml",
            "<PARAMS src=\"" + adv1 + "\" emb=\"" + adv2 + "\">" + adv3 + " " + adv4 + "</PARAMS>"));

        StgDiffOptions opts;
        opts.pairLabel = "r2_path_redaction";
        opts.engineeringHypotheses = {
            adv1 + " vs " + adv2 + " and " + adv3 + " and " + adv4
        };
        const StgDiffReport r = diffStgBytes(baseBytes, encodeTree(vTree.root), opts);
        const std::string json = formatStgDiffJson(r);
        const std::string md = formatStgDiffMarkdown(r);

        auto noLeaks = [&](const std::string& text) {
            return text.find("/opt/project") == std::string::npos &&
                   text.find("alice") == std::string::npos &&
                   text.find("bob") == std::string::npos &&
                   text.find("/usr/local") == std::string::npos &&
                   text.find("/var/log") == std::string::npos &&
                   text.find("~/priv") == std::string::npos &&
                   text.find("Secret") == std::string::npos &&
                   text.find("filesrv") == std::string::npos &&
                   text.find("[REDACTED_SENSITIVE_PATH:sha256=") != std::string::npos;
        };
        CHECK("R2 P1 #1: JSON redacts sensitive OS paths, percent-encodes slashes, and rejects path-bearing hypotheses",
              isValidJson(json) && !r.hypothesisValidationOk && noLeaks(json));
        CHECK("R2 P1 #1: Markdown redacts sensitive OS paths, percent-encodes slashes, and rejects path-bearing hypotheses",
              isValidUtf8(md) && !r.hypothesisValidationOk && noLeaks(md));
    }

    // R2 P1 #2: True zero-ENOENT atomic overwrite (concurrent stat probe never observes ENOENT)
    {
        const fs::path targetJson = workDir / "live_overwrite.json";
        CHECK("R2 P1 #2: create initial live target", writeFileBytes(targetJson, "{\"initial\": true}\n"));

        std::atomic<bool> stopProbe{false};
        std::atomic<int> enoentCount{0};
        std::atomic<int> probeCount{0};
        std::thread probe([&]() {
            while (!stopProbe.load(std::memory_order_relaxed)) {
                struct stat st {};
                if (::stat(targetJson.c_str(), &st) != 0 && errno == ENOENT) {
                    enoentCount.fetch_add(1, std::memory_order_relaxed);
                }
                probeCount.fetch_add(1, std::memory_order_relaxed);
            }
        });

        bool allOverwritesOk = true;
        for (int iter = 0; iter < 4; ++iter) {
            std::string out;
            const int rc = runSubprocess({
                STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
                "--label", "overwrite_iter_" + std::to_string(iter),
                "--json-out", targetJson.string(), "--overwrite"
            }, out);
            if (rc != 0) {
                allOverwritesOk = false;
            }
        }
        stopProbe.store(true, std::memory_order_relaxed);
        probe.join();

        CHECK("R2 P1 #2: atomic --overwrite produces 0 ENOENT observations and 0 leftover backups",
              allOverwritesOk && enoentCount.load() == 0 && probeCount.load() > 0 &&
              isValidJson(readFileBytes(targetJson)) && countTempOrBackupFiles(workDir) == 0);
    }

    // R2 P1 #5: Strict RFC 8259 valid UTF-8 lossless JSON escaping (raw 0xFF in RootTree node name & label)
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* var1 = findChild(*getStyleSession(vTree.root), "Var1.scn");
        const std::string rawLatinName = std::string("Lat1_") + static_cast<char>(0xFF) + "_caf\xC3\xA9.bin";
        var1->children.push_back(build::detail::leaf(rawLatinName, "opaque_bytes"));

        StgDiffOptions opts;
        opts.pairLabel = std::string("pair_") + static_cast<char>(0xFF) + "_caf\xC3\xA9";
        opts.baselineLabel = std::string("base_") + static_cast<char>(0xFF) + ".stg";
        opts.variantLabel = "var_caf\xC3\xA9.stg";

        const StgDiffReport r = diffStgBytes(baseBytes, encodeTree(vTree.root), opts);
        const std::string json = formatStgDiffJson(r);
        const std::string md = formatStgDiffMarkdown(r);

        CHECK("R2 P1 #5: JSON with raw 0xFF in node name & label is strictly valid UTF-8 RFC 8259 JSON",
              isValidJson(json) &&
              json.find("Lat1_%FF_caf\xC3\xA9.bin") != std::string::npos &&
              json.find("pair_%FF_caf\xC3\xA9") != std::string::npos);
        CHECK("R2 P1 #5: Markdown with raw 0xFF in node name & label is strictly valid UTF-8",
              isValidUtf8(md) &&
              md.find("Lat1_%FF_caf\xC3\xA9.bin") != std::string::npos &&
              md.find("pair_%FF_caf\xC3\xA9") != std::string::npos);
    }

    // R2 P1 #6: Unterminated F0 at End-of-Track AND F0 interrupted by another F0 fail closed
    {
        // Case 6a: Unterminated F0 before End-of-Track
        auto tEof = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* midEof = findChild(*findChild(*findChild(*getStyleSession(tEof.root), "Intro1.scn"), "Drum.pdc"), "Main.mid");
        auto hEof = build::detail::head(true, 120);
        build::detail::select(hEof, {120, 0, 0});
        hEof.push_back({0, 6, makeSmfSysexEvent({0x42, 0x7F, 0x01})}); // NO terminating 0xF7!
        midEof->payload = build::detail::smf(1, {build::detail::track(hEof, 1536), build::detail::notesTrack({}, 1536)});
        const std::string bytesEof = encodeTree(tEof.root);
        const StgDiffReport rEof = diffStgBytes(baseBytes, bytesEof);

        bool sawEofFail = false;
        for (const auto& v : rEof.hygiene.violations) {
            if (v.side == "variant" && v.category == "MIDI_PARSE_FAILED" &&
                v.detail.find("unterminated SysEx") != std::string::npos) {
                sawEofFail = true;
            }
        }
        const fs::path pEof = workDir / "unterm_eof.stg";
        const fs::path oEof = workDir / "unterm_eof.json";
        CHECK("R2 P1 #6a: write unterminated F0 fixture", writeFileBytes(pEof, bytesEof));
        std::string out;
        const int rcEof = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", pEof.string(),
            "--json-out", oEof.string(), "--allow-unvalidated"
        }, out);
        CHECK("R2 P1 #6a: unterminated F0 at EoT fails parse & hygiene closed (even --allow-unvalidated)",
              !rEof.hygiene.clean && sawEofFail && rcEof != 0 && !fs::exists(oEof));

        // Case 6b: F0 interrupted by a second F0 before terminating F7
        auto tInt = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* midInt = findChild(*findChild(*findChild(*getStyleSession(tInt.root), "Intro1.scn"), "Drum.pdc"), "Main.mid");
        auto hInt = build::detail::head(true, 120);
        build::detail::select(hInt, {120, 0, 0});
        hInt.push_back({0, 6, makeSmfSysexEvent({0x42, 0x7F, 0x01})});              // Unterminated F0
        hInt.push_back({48, 6, makeSmfSysexEvent({0x42, 0x7F, 0x02, 0xF7})});       // Interrupted by new F0!
        midInt->payload = build::detail::smf(1, {build::detail::track(hInt, 1536), build::detail::notesTrack({}, 1536)});
        const std::string bytesInt = encodeTree(tInt.root);
        const StgDiffReport rInt = diffStgBytes(baseBytes, bytesInt);

        bool sawIntFail = false;
        for (const auto& v : rInt.hygiene.violations) {
            if (v.side == "variant" && v.category == "MIDI_PARSE_FAILED" &&
                v.detail.find("interrupted SysEx") != std::string::npos) {
                sawIntFail = true;
            }
        }
        const fs::path pInt = workDir / "interrupted_f0.stg";
        const fs::path oInt = workDir / "interrupted_f0.json";
        CHECK("R2 P1 #6b: write interrupted F0 fixture", writeFileBytes(pInt, bytesInt));
        const int rcInt = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", pInt.string(),
            "--json-out", oInt.string(), "--allow-unvalidated"
        }, out);
        CHECK("R2 P1 #6b: F0 interrupted by F0 fails parse & hygiene closed (even --allow-unvalidated)",
              !rInt.hygiene.clean && sawIntFail && rcInt != 0 && !fs::exists(oInt));
    }

    // R2 P1 #7: Preserve meaningful mixed-content XML whitespace (<a>x <b/> y</a> vs <a>x<b/>y</a>)
    {
        auto bTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* bVar1 = findChild(*getStyleSession(bTree.root), "Var1.scn");
        auto* vVar1 = findChild(*getStyleSession(vTree.root), "Var1.scn");
        bVar1->children.push_back(build::detail::leaf("MixedWs.xml", "<a>x <b/> y</a>"));
        vVar1->children.push_back(build::detail::leaf("MixedWs.xml", "<a>x<b/>y</a>"));

        const StgDiffReport r = diffStgBytes(encodeTree(bTree.root), encodeTree(vTree.root));
        bool sawRun0 = false;
        bool sawRun1 = false;
        for (const auto& c : r.xmlDiff.changes) {
            if (c.leafPath.find("MixedWs.xml") != std::string::npos &&
                c.elementPath == "a::#text[0]" && c.changeKind == "text_changed" &&
                c.baselineValue == "x " && c.variantValue == "x") {
                sawRun0 = true;
            }
            if (c.leafPath.find("MixedWs.xml") != std::string::npos &&
                c.elementPath == "a::#text[1]" && c.changeKind == "text_changed" &&
                c.baselineValue == " y" && c.variantValue == "y") {
                sawRun1 = true;
            }
        }
        CHECK("R2 P1 #7: <a>x <b/> y</a> vs <a>x<b/>y</a> preserves meaningful mixed-content whitespace",
              sawRun0 && sawRun1);
    }

    // R2 P1 #8: Multi-packet SysEx with identical bytes & identical ticks but different split offsets
    {
        auto bTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* bMid = findChild(*findChild(*findChild(*getStyleSession(bTree.root), "Intro1.scn"), "Drum.pdc"), "Main.mid");
        auto* vMid = findChild(*findChild(*findChild(*getStyleSession(vTree.root), "Intro1.scn"), "Drum.pdc"), "Main.mid");

        // Baseline: [5, 3] split at ticks [0, 0]
        auto bH = build::detail::head(true, 120);
        build::detail::select(bH, {120, 0, 0});
        bH.push_back({0, 6, makeSmfSysexEvent({0x42, 0x7F, 0x01, 0x10})});
        bH.push_back({0, 7, makeSmfContinuationEvent({0x20, 0x30, 0xF7})});
        bMid->payload = build::detail::smf(1, {build::detail::track(bH, 1536), build::detail::notesTrack({}, 1536)});

        // Variant: [4, 4] split at ticks [0, 0] (same logical bytes, same ticks, different packet lengths!)
        auto vH = build::detail::head(true, 120);
        build::detail::select(vH, {120, 0, 0});
        vH.push_back({0, 6, makeSmfSysexEvent({0x42, 0x7F, 0x01})});
        vH.push_back({0, 7, makeSmfContinuationEvent({0x10, 0x20, 0x30, 0xF7})});
        vMid->payload = build::detail::smf(1, {build::detail::track(vH, 1536), build::detail::notesTrack({}, 1536)});

        const StgDiffReport r = diffStgBytes(encodeTree(bTree.root), encodeTree(vTree.root));
        bool sawSplitDiff = false;
        for (const auto& ld : r.midiSysexDiff.leafDiffs) {
            for (const auto& sd : ld.sysexDeltas) {
                if (sd.changeKind == "packetization_changed" &&
                    sd.baselineSha256 == sd.variantSha256 &&
                    sd.baselinePacketTicks == std::vector<uint64_t>({0u, 0u}) &&
                    sd.variantPacketTicks == std::vector<uint64_t>({0u, 0u}) &&
                    sd.baselinePacketLengths == std::vector<size_t>({5u, 3u}) &&
                    sd.variantPacketLengths == std::vector<size_t>({4u, 4u})) {
                    sawSplitDiff = true;
                }
            }
        }
        const std::string json = formatStgDiffJson(r);
        CHECK("R2 P1 #8: identical bytes & ticks with different split offsets ([5,3] vs [4,4]) detected",
              sawSplitDiff && isValidJson(json) &&
              json.find("\"baselinePacketLengths\": [5, 3]") != std::string::npos &&
              json.find("\"variantPacketLengths\": [4, 4]") != std::string::npos);
    }

    std::error_code ec;
    fs::remove_all(workDir, ec);
}

void testSuite10Round3ReviewRegressions(const std::string& baseBytes) {
    std::printf("\n[Suite 10] Cross-model Round-3 review P1 #1..#6 + P2 #7 regressions\n");
    const fs::path workDir = makeTempWorkDir("r3_reg");
    const fs::path basePath = workDir / "base.stg";
    CHECK("R3 setup: write baseline", writeFileBytes(basePath, baseBytes));

    // R3 P1 #1: Trusted structured RootTree paths & XML paths MUST NOT be host-path redacted
    // (/Root/Variation and /Root/Intro must remain distinct and intact, never collapsed to [REDACTED_PATH]).
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());

        roottree::Node rootBranch;
        rootBranch.kind = roottree::Node::Branch;
        rootBranch.name = "Root";

        roottree::Node varBranch;
        varBranch.kind = roottree::Node::Branch;
        varBranch.name = "Variation";
        varBranch.children.push_back(build::detail::leaf(
            "Desc.xml", "<Root><Variation meter=\"4/4\" tag=\"v1\"/></Root>"));

        roottree::Node introBranch;
        introBranch.kind = roottree::Node::Branch;
        introBranch.name = "Intro";
        introBranch.children.push_back(build::detail::leaf(
            "Desc.xml", "<Root><Intro meter=\"3/4\" tag=\"i1\"/></Root>"));

        roottree::Node clipBranch;
        clipBranch.kind = roottree::Node::Branch;
        clipBranch.name = "StyleClip";
        clipBranch.children.push_back(build::detail::leaf(
            "Desc.xml", "<Root><StyleClip name=\"ClipA\"/></Root>"));

        rootBranch.children.push_back(std::move(varBranch));
        rootBranch.children.push_back(std::move(introBranch));
        rootBranch.children.push_back(std::move(clipBranch));
        vTree.root.children.push_back(std::move(rootBranch));

        const StgDiffReport r = diffStgBytes(baseBytes, encodeTree(vTree.root));
        const std::string json = formatStgDiffJson(r);
        const std::string md = formatStgDiffMarkdown(r);

        CHECK("R3 P1 #1: JSON preserves Root::Variation, Root::Intro, Root::StyleClip and XML paths unredacted",
              isValidJson(json) &&
              json.find("\"Root::Variation\"") != std::string::npos &&
              json.find("\"Root::Intro\"") != std::string::npos &&
              json.find("\"Root::Variation::Desc.xml\"") != std::string::npos &&
              json.find("\"Root::Intro::Desc.xml\"") != std::string::npos &&
              json.find("\"Root::StyleClip::Desc.xml\"") != std::string::npos &&
              json.find("\"Root::Variation::@meter\"") != std::string::npos &&
              json.find("\"Root::Intro::@meter\"") != std::string::npos &&
              json.find("[REDACTED_SENSITIVE_PATH:") == std::string::npos);

        const size_t obsPos = md.find("## Confirmed Observations");
        CHECK("R3 P1 #1: Markdown preserves Root::Variation, Root::Intro, Root::StyleClip unredacted",
              isValidUtf8(md) && obsPos != std::string::npos &&
              md.find("`Root::Variation`", obsPos) != std::string::npos &&
              md.find("`Root::Intro`", obsPos) != std::string::npos &&
              md.find("`Root::Variation::Desc.xml`", obsPos) != std::string::npos &&
              md.find("`Root::Intro::Desc.xml`", obsPos) != std::string::npos &&
              md.find("`Root::StyleClip::Desc.xml`", obsPos) != std::string::npos &&
              md.find("[REDACTED_SENSITIVE_PATH:", obsPos) == std::string::npos);
    }

    // R3 P1 #2: Sensitive OS leak redaction + bijective-percent-v1 encoding on untrusted XML values
    // and fail-closed rejection on path-bearing caller hypotheses.
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* var1 = findChild(*getStyleSession(vTree.root), "Var1.scn");
        const std::string srvPath = "/srv/private/style.stg";
        const std::string dataPath = "/data/private/style.stg";
        const std::string gluedWinBack = "abcC:\\secret\\pair.stg";
        const std::string gluedWinFwd = "xyzD:/hidden/pair.stg";
        const std::string uncPath = "\\\\corp\\vault\\pair.stg";
        const std::string tildePath = "~/mysecret/pair.stg";
        const std::string fileUri = "file:///srv/other/pair.stg";

        var1->children.push_back(build::detail::leaf(
            "GeneralPaths.xml",
            "<PARAMS srv=\"" + srvPath + "\" data=\"" + dataPath + "\" win=\"" + gluedWinBack +
                "\" winFwd=\"" + gluedWinFwd + "\" meter=\"4/4\">" +
                "unc=" + uncPath + " home=" + tildePath + " uri=" + fileUri + "</PARAMS>"));

        StgDiffOptions opts;
        opts.pairLabel = "r3_general_redaction";
        opts.engineeringHypotheses = {
            "Check " + srvPath + " and " + dataPath + " and " + gluedWinBack + " and " + gluedWinFwd
        };
        const StgDiffReport r = diffStgBytes(baseBytes, encodeTree(vTree.root), opts);
        const std::string json = formatStgDiffJson(r);
        const std::string md = formatStgDiffMarkdown(r);

        auto noSensitiveLeaks = [](const std::string& text) {
            return text.find("/srv/") == std::string::npos &&
                   text.find("/data/") == std::string::npos &&
                   text.find("secret") == std::string::npos &&
                   text.find("hidden") == std::string::npos &&
                   text.find("corp") == std::string::npos &&
                   text.find("vault") == std::string::npos &&
                   text.find("mysecret") == std::string::npos &&
                   text.find("file://") == std::string::npos &&
                   text.find("[REDACTED_SENSITIVE_PATH:sha256=") != std::string::npos;
        };

        CHECK("R3 P1 #2: JSON redacts sensitive OS paths, percent-encodes /srv & /data & 4/4, and rejects bad hypothesis",
              isValidJson(json) && !r.hypothesisValidationOk && noSensitiveLeaks(json) &&
              json.find("\"%2Fsrv%2Fprivate%2Fstyle.stg\"") != std::string::npos &&
              json.find("\"4%2F4\"") != std::string::npos);
        CHECK("R3 P1 #2: Markdown redacts sensitive OS paths, percent-encodes /srv & /data & 4/4, and rejects bad hypothesis",
              isValidUtf8(md) && !r.hypothesisValidationOk && noSensitiveLeaks(md) &&
              md.find("`%2Fsrv%2Fprivate%2Fstyle.stg`") != std::string::npos &&
              md.find("`4%2F4`") != std::string::npos);
    }

    // R3 P1 #4: Preserve ALL XML text nodes verbatim, including whitespace-only nodes
    // (<a><b/> <c/></a> != <a><b/><c/></a> and <a>x <b/> y</a> != <a>x<b/>y</a>).
    {
        auto bTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* bVar1 = findChild(*getStyleSession(bTree.root), "Var1.scn");
        auto* vVar1 = findChild(*getStyleSession(vTree.root), "Var1.scn");

        bVar1->children.push_back(build::detail::leaf("WsOnly.xml", "<a><b/> <c/></a>"));
        vVar1->children.push_back(build::detail::leaf("WsOnly.xml", "<a><b/><c/></a>"));

        bVar1->children.push_back(build::detail::leaf("WsDiff.xml", "<a><b/>\n  <c/></a>"));
        vVar1->children.push_back(build::detail::leaf("WsDiff.xml", "<a><b/> <c/></a>"));

        bVar1->children.push_back(build::detail::leaf("WsMixed.xml", "<a>x <b/> y</a>"));
        vVar1->children.push_back(build::detail::leaf("WsMixed.xml", "<a>x<b/>y</a>"));

        const StgDiffReport r = diffStgBytes(encodeTree(bTree.root), encodeTree(vTree.root));
        bool sawWsOnlyTextRemoved = false;
        bool sawWsOnlySeqChange = false;
        bool sawWsDiffChanged = false;
        bool sawWsMixed0 = false;
        bool sawWsMixed1 = false;
        for (const auto& c : r.xmlDiff.changes) {
            if (c.leafPath.find("WsOnly.xml") != std::string::npos) {
                if (c.elementPath == "a::#text" && c.changeKind == "text_removed" &&
                    c.baselineValue == " " && c.variantValue.empty()) {
                    sawWsOnlyTextRemoved = true;
                }
                if (c.elementPath == "a" && c.changeKind == "mixed_content_reordered" &&
                    c.baselineValue == "<b>,#text,<c>" && c.variantValue == "<b>,<c>") {
                    sawWsOnlySeqChange = true;
                }
            }
            if (c.leafPath.find("WsDiff.xml") != std::string::npos &&
                c.elementPath == "a::#text" && c.changeKind == "text_changed" &&
                c.baselineValue == "\n  " && c.variantValue == " ") {
                sawWsDiffChanged = true;
            }
            if (c.leafPath.find("WsMixed.xml") != std::string::npos) {
                if (c.elementPath == "a::#text[0]" && c.changeKind == "text_changed" &&
                    c.baselineValue == "x " && c.variantValue == "x") {
                    sawWsMixed0 = true;
                }
                if (c.elementPath == "a::#text[1]" && c.changeKind == "text_changed" &&
                    c.baselineValue == " y" && c.variantValue == "y") {
                    sawWsMixed1 = true;
                }
            }
        }
        const std::string json = formatStgDiffJson(r);
        CHECK("R3 P1 #4a: <a><b/> <c/></a> vs <a><b/><c/></a> preserves whitespace-only XML text node",
              sawWsOnlyTextRemoved && sawWsOnlySeqChange && isValidJson(json));
        CHECK("R3 P1 #4b: <a><b/>\\n  <c/></a> vs <a><b/> <c/></a> detects whitespace-only node change",
              sawWsDiffChanged);
        CHECK("R3 P1 #4c: <a>x <b/> y</a> vs <a>x<b/>y</a> detects leading/trailing whitespace changes",
              sawWsMixed0 && sawWsMixed1);
    }

    // R3 P1 #5: Truly bijective/reversible non-UTF-8 byte encoding (bijective-percent-v1):
    // Raw byte 0xFF and ordinary ASCII "%FF" MUST produce DISTINCT JSON and DISTINCT Markdown.
    {
        auto vRawTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto vAsciiTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* rawVar1 = findChild(*getStyleSession(vRawTree.root), "Var1.scn");
        auto* asciiVar1 = findChild(*getStyleSession(vAsciiTree.root), "Var1.scn");

        const std::string rawLeafName = std::string("Tok_") + static_cast<char>(0xFF) + ".bin";
        const std::string asciiLeafName = "Tok_%FF.bin";
        rawVar1->children.push_back(build::detail::leaf(rawLeafName, "same_payload"));
        asciiVar1->children.push_back(build::detail::leaf(asciiLeafName, "same_payload"));

        StgDiffOptions rawOpts;
        rawOpts.pairLabel = std::string("lbl_") + static_cast<char>(0xFF);
        rawOpts.engineeringHypotheses = {std::string("hyp_") + static_cast<char>(0xFF)};

        StgDiffOptions asciiOpts;
        asciiOpts.pairLabel = "lbl_%FF";
        asciiOpts.engineeringHypotheses = {"hyp_%FF"};

        const StgDiffReport rRaw = diffStgBytes(baseBytes, encodeTree(vRawTree.root), rawOpts);
        const StgDiffReport rAscii = diffStgBytes(baseBytes, encodeTree(vAsciiTree.root), asciiOpts);

        const std::string jsonRaw = formatStgDiffJson(rRaw);
        const std::string jsonAscii = formatStgDiffJson(rAscii);
        const std::string mdRaw = formatStgDiffMarkdown(rRaw);
        const std::string mdAscii = formatStgDiffMarkdown(rAscii);

        CHECK("R3 P1 #5a: raw 0xFF and ASCII %FF produce valid, strictly DISTINCT JSON (%FF vs %25FF)",
              isValidJson(jsonRaw) && isValidJson(jsonAscii) &&
              rRaw.hypothesisValidationOk && rAscii.hypothesisValidationOk &&
              jsonRaw != jsonAscii &&
              jsonRaw.find("Tok_%FF.bin") != std::string::npos &&
              jsonRaw.find("Tok_%25FF.bin") == std::string::npos &&
              jsonAscii.find("Tok_%25FF.bin") != std::string::npos &&
              jsonRaw.find("\"hyp_%FF\"") != std::string::npos &&
              jsonAscii.find("\"hyp_%25FF\"") != std::string::npos);

        CHECK("R3 P1 #5b: raw 0xFF and ASCII %FF produce valid, strictly DISTINCT Markdown (%FF vs %25FF)",
              isValidUtf8(mdRaw) && isValidUtf8(mdAscii) &&
              mdRaw != mdAscii &&
              mdRaw.find("Tok_%FF.bin") != std::string::npos &&
              mdRaw.find("Tok_%25FF.bin") == std::string::npos &&
              mdAscii.find("Tok_%25FF.bin") != std::string::npos &&
              mdRaw.find("hyp_%FF") != std::string::npos &&
              mdAscii.find("hyp_%25FF") != std::string::npos);
    }

    // R3 P1 #3 & P2 #7: Clean no-overwrite refusal + overwrite with verified in-place backup & 0 leftovers.
    {
        const fs::path outJson = workDir / "r3_pub.json";
        const fs::path outMd = workDir / "r3_pub.md";
        std::string out;
        int rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--label", "r3_pub_1",
            "--json-out", outJson.string(), "--md-out", outMd.string()
        }, out);
        CHECK("R3 P1 #3/P2 #7: initial atomic no-overwrite publication succeeds cleanly with 0 leftovers",
              rc == 0 && fs::exists(outJson) && fs::exists(outMd) &&
              isValidJson(readFileBytes(outJson)) && countTempOrBackupFiles(workDir) == 0);

        const std::string snapJson = readFileBytes(outJson);
        const std::string snapMd = readFileBytes(outMd);
        rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--label", "r3_pub_blocked",
            "--json-out", outJson.string(), "--md-out", outMd.string()
        }, out);
        CHECK("R3 P1 #3: second no-overwrite publication fails closed without altering targets or leaving temps",
              rc != 0 && readFileBytes(outJson) == snapJson && readFileBytes(outMd) == snapMd &&
              countTempOrBackupFiles(workDir) == 0);

        rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--label", "r3_pub_2",
            "--json-out", outJson.string(), "--md-out", outMd.string(), "--overwrite"
        }, out);
        const std::string replacedJson = readFileBytes(outJson);
        CHECK("R3 P2 #7: --overwrite with verified hard-link backup replaces both files atomically with 0 leftovers",
              rc == 0 && isValidJson(replacedJson) &&
              replacedJson.find("\"pairLabel\": \"r3_pub_2\"") != std::string::npos &&
              countTempOrBackupFiles(workDir) == 0);
    }

    std::error_code ec;
    fs::remove_all(workDir, ec);
}

void testSuite11Round4ReviewRegressions(const std::string& baseBytes) {
    std::printf("\n[Suite 11] Cross-model Round-4 review P1 #1..#3 + P2 #1 regressions\n");
    const fs::path workDir = makeTempWorkDir("r4_reg");
    const fs::path basePath = workDir / "base.stg";
    CHECK("R4 setup: write baseline", writeFileBytes(basePath, baseBytes));

    const std::string usersPrefix = std::string("/") + "Users" + "/";
    const std::string tmpPrefix = std::string("/") + "tmp" + "/";

    // R4 P1 #1: Adversarial RootTree & XML paths with Users->alice, tmp->secret, literal slash-Users-alice
    // leaf, and slash-Users-evil.scn extra scene NEVER emit sensitive host-root substrings in JSON or Markdown
    // while keeping every structured path distinct and lossless via "::" + "%2F".
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());

        roottree::Node usersBranch;
        usersBranch.kind = roottree::Node::Branch;
        usersBranch.name = "Users";
        usersBranch.children.push_back(build::detail::leaf("alice", "u1"));
        usersBranch.children.push_back(build::detail::leaf("bob", "u2"));
        usersBranch.children.push_back(build::detail::leaf("Desc.xml", "<Users><alice tag=\"ok\"/></Users>"));

        roottree::Node tmpBranch;
        tmpBranch.kind = roottree::Node::Branch;
        tmpBranch.name = "tmp";
        tmpBranch.children.push_back(build::detail::leaf("secret", "t1"));
        tmpBranch.children.push_back(build::detail::leaf("Desc.xml", "<tmp><secret tag=\"ok\"/></tmp>"));

        vTree.root.children.push_back(std::move(usersBranch));
        vTree.root.children.push_back(std::move(tmpBranch));

        auto* sess = getStyleSession(vTree.root);
        auto* var1 = findChild(*sess, "Var1.scn");
        var1->children.push_back(build::detail::leaf(usersPrefix + "alice", "lit_u"));
        var1->children.push_back(build::detail::leaf(tmpPrefix + "secret", "lit_t"));

        roottree::Node evilScn;
        evilScn.kind = roottree::Node::Branch;
        evilScn.name = usersPrefix + "evil.scn";
        evilScn.children.push_back(build::detail::leaf("Marker.bin", "m1"));
        sess->children.push_back(std::move(evilScn));

        const StgDiffReport r = diffStgBytes(baseBytes, encodeTree(vTree.root));
        const std::string json = formatStgDiffJson(r);
        const std::string md = formatStgDiffMarkdown(r);

        CHECK("R4 P1 #1: JSON keeps Users::alice, Users::bob, tmp::secret, %2F-escaped leaves distinct with 0 host-root substrings",
              isValidJson(json) &&
              json.find(usersPrefix) == std::string::npos &&
              json.find(tmpPrefix) == std::string::npos &&
              json.find("\"Users::alice\"") != std::string::npos &&
              json.find("\"Users::bob\"") != std::string::npos &&
              json.find("\"tmp::secret\"") != std::string::npos &&
              json.find("Var1.scn::%2FUsers%2Falice") != std::string::npos &&
              json.find("Var1.scn::%2Ftmp%2Fsecret") != std::string::npos &&
              json.find("\"%2FUsers%2Fevil.scn\"") != std::string::npos &&
              json.find("\"Users::alice::@tag\"") != std::string::npos &&
              json.find("\"tmp::secret::@tag\"") != std::string::npos);

        CHECK("R4 P1 #1: Markdown keeps structured paths distinct with 0 host-root substrings",
              isValidUtf8(md) &&
              md.find(usersPrefix) == std::string::npos &&
              md.find(tmpPrefix) == std::string::npos &&
              md.find("`Users::alice`") != std::string::npos &&
              md.find("`tmp::secret`") != std::string::npos &&
              md.find("%2FUsers%2Falice") != std::string::npos &&
              md.find("%2Ftmp%2Fsecret") != std::string::npos);
    }

    // R4 P1 #2: Bare sensitive host roots (users, tmp, home, private-tmp, var-folders, ~/, file://, C:\)
    // with NOTHING following the trailing slash are redacted in BOTH hypotheses and XML values.
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* var1 = findChild(*getStyleSession(vTree.root), "Var1.scn");
        const std::string bareHome = "/home/";
        const std::string barePrivTmp = std::string("/private") + tmpPrefix;
        const std::string bareVarFld = "/var/folders/";
        const std::string bareTilde = "~/";
        const std::string bareFile = "file://";
        const std::string bareDrive = "C:\\";

        var1->children.push_back(build::detail::leaf(
            "BareRoots.xml",
            "<PARAMS u=\"" + usersPrefix + "\" t=\"" + tmpPrefix + "\" h=\"" + bareHome +
                "\" pt=\"" + barePrivTmp + "\" vf=\"" + bareVarFld + "\">" +
                "bare " + usersPrefix + " and " + tmpPrefix + " and " + bareTilde +
                " and " + bareFile + " and " + bareDrive + "</PARAMS>"));

        StgDiffOptions opts;
        opts.pairLabel = "r4_bare_roots";
        opts.engineeringHypotheses = {
            "Bare " + usersPrefix + " and " + tmpPrefix + " and " + barePrivTmp + " and " + bareVarFld
        };
        const StgDiffReport r = diffStgBytes(baseBytes, encodeTree(vTree.root), opts);
        const std::string json = formatStgDiffJson(r);
        const std::string md = formatStgDiffMarkdown(r);

        auto noBareLeaks = [&](const std::string& text) {
            return text.find(usersPrefix) == std::string::npos &&
                   text.find(tmpPrefix) == std::string::npos &&
                   text.find(bareHome) == std::string::npos &&
                   text.find(barePrivTmp) == std::string::npos &&
                   text.find(bareVarFld) == std::string::npos &&
                   text.find(bareTilde) == std::string::npos &&
                   text.find(bareFile) == std::string::npos &&
                   text.find("C:\\") == std::string::npos &&
                   text.find("[REDACTED_SENSITIVE_PATH:sha256=") != std::string::npos;
        };

        CHECK("R4 P1 #2: JSON redacts bare sensitive roots and rejects path-bearing hypothesis",
              isValidJson(json) && !r.hypothesisValidationOk && noBareLeaks(json));
        CHECK("R4 P1 #2: Markdown redacts bare sensitive roots and rejects path-bearing hypothesis",
              isValidUtf8(md) && !r.hypothesisValidationOk && noBareLeaks(md));
    }

    // R4 P1 #3: Ordinary slash-separated values (1/2/3, 4/4, 12/8, 1/16, C/G, Major) are encoded
    // losslessly via bijective-percent-v1 while sensitive OS roots & Windows drives are redacted.
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* var1 = findChild(*getStyleSession(vTree.root), "Var1.scn");
        const std::string srvPath = "/srv/private/style.stg";
        const std::string dataPath = "/data/private/style.stg";
        const std::string embOptUsers = std::string("source=/opt/project") + usersPrefix + "alice/file";
        const std::string gluedWin = "abcC:\\secret";

        var1->children.push_back(build::detail::leaf(
            "ValuesAndPaths.xml",
            "<PARAMS ratio=\"1/2/3\" meter=\"4/4\" sub=\"12/8\" div=\"1/16\" chord=\"C/G\" quality=\"Major\" "
                "srv=\"" + srvPath + "\" data=\"" + dataPath + "\" emb=\"" + embOptUsers +
                "\" win=\"" + gluedWin + "\" bu=\"" + usersPrefix + "\" bt=\"" + tmpPrefix + "\">" +
                "ratio=1/2/3 meter=4/4 chord=C/G leak=" + srvPath + " " + dataPath + " " + gluedWin + "</PARAMS>"));

        const StgDiffReport r = diffStgBytes(baseBytes, encodeTree(vTree.root));
        const std::string json = formatStgDiffJson(r);
        const std::string md = formatStgDiffMarkdown(r);

        auto noHostLeaks = [&](const std::string& text) {
            return text.find("/srv/") == std::string::npos &&
                   text.find("/data/") == std::string::npos &&
                   text.find("/opt/project") == std::string::npos &&
                   text.find("alice") == std::string::npos &&
                   text.find("secret") == std::string::npos &&
                   text.find(usersPrefix) == std::string::npos &&
                   text.find(tmpPrefix) == std::string::npos &&
                   text.find("[REDACTED_SENSITIVE_PATH:sha256=") != std::string::npos;
        };

        CHECK("R4 P1 #3: JSON losslessly encodes 1/2/3, 4/4, 12/8, 1/16, C/G, keeps Major verbatim, and redacts sensitive OS paths",
              isValidJson(json) && noHostLeaks(json) &&
              json.find("\"1%2F2%2F3\"") != std::string::npos &&
              json.find("\"4%2F4\"") != std::string::npos &&
              json.find("\"12%2F8\"") != std::string::npos &&
              json.find("\"1%2F16\"") != std::string::npos &&
              json.find("\"C%2FG\"") != std::string::npos &&
              json.find("\"Major\"") != std::string::npos &&
              json.find("ratio=1%2F2%2F3 meter=4%2F4 chord=C%2FG") != std::string::npos);

        CHECK("R4 P1 #3: Markdown losslessly encodes 1/2/3, 4/4, 12/8, 1/16, C/G, keeps Major verbatim, and redacts sensitive OS paths",
              isValidUtf8(md) && noHostLeaks(md) &&
              md.find("`1%2F2%2F3`") != std::string::npos &&
              md.find("`4%2F4`") != std::string::npos &&
              md.find("`12%2F8`") != std::string::npos &&
              md.find("`1%2F16`") != std::string::npos &&
              md.find("`C%2FG`") != std::string::npos &&
              md.find("`Major`") != std::string::npos);
    }

    // R4 P2 #1: Multi-output atomic --overwrite failure preserves existing first target's exact
    // content and permissions with zero leftover backup/staging files.
    {
        const fs::path firstTarget = workDir / "first_existing.json";
        const fs::path blockedDirTarget = workDir / "second_is_dir.md";
        CHECK("R4 P2 #1: create first target & blocking directory",
              writeFileBytes(firstTarget, "{\"sentinel\": 42}\n"));
        fs::create_directory(blockedDirTarget);
        CHECK("R4 P2 #1: chmod first target to 0640",
              ::chmod(firstTarget.c_str(), static_cast<mode_t>(0640)) == 0);

        std::string out;
        const int rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--json-out", firstTarget.string(), "--md-out", blockedDirTarget.string(),
            "--overwrite"
        }, out);
        struct stat st {};
        const bool statOk = (::stat(firstTarget.c_str(), &st) == 0);
        CHECK("R4 P2 #1: failed multi-output --overwrite leaves first target content & mode 0640 intact with 0 leftovers",
              rc != 0 && statOk &&
              (st.st_mode & static_cast<mode_t>(07777)) == static_cast<mode_t>(0640) &&
              readFileBytes(firstTarget) == "{\"sentinel\": 42}\n" &&
              countTempOrBackupFiles(workDir) == 0);
    }

    std::error_code ec;
    fs::remove_all(workDir, ec);
}

void testSuite12Round5ReviewRegressions(const std::string& baseBytes) {
    std::printf("\n[Suite 12] Cross-model Round-5 review P1 #1 + P2 #1 regressions\n");
    const fs::path workDir = makeTempWorkDir("r5_reg");
    const fs::path basePath = workDir / "base.stg";
    CHECK("R5 setup: write baseline", writeFileBytes(basePath, baseBytes));

    // R5 P1 #1: Fail-closed arbitrary multi-segment slash redaction catches glued paths
    // (sourceX/srv/private/style.stg) and digit-leading paths (/123/private/style.stg, /123/456)
    // in BOTH caller hypotheses and XML values while preserving pure numeric ratios (1/2/3, 4/4)
    // and single-slash / musical tokens (C/G, Major) verbatim.
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* var1 = findChild(*getStyleSession(vTree.root), "Var1.scn");
        const std::string gluedSrv = "sourceX/srv/private/style.stg";
        const std::string digitLeadPath = "/123/private/style.stg";
        const std::string digitOnlyAbs = "/123/987654321";

        var1->children.push_back(build::detail::leaf(
            "R5Paths.xml",
            "<PARAMS glued=\"" + gluedSrv + "\" dpath=\"" + digitLeadPath + "\" dabs=\"" + digitOnlyAbs +
                "\" ratio=\"1/2/3\" meter=\"4/4\" chord=\"C/G\" mode=\"Major\">" +
                "Check " + gluedSrv + " and " + digitLeadPath + " and " + digitOnlyAbs +
                " keeping 1/2/3, 4/4, C/G, Major</PARAMS>"));

        StgDiffOptions opts;
        opts.pairLabel = "r5_fail_closed_layer_b";
        opts.engineeringHypotheses = {
            "Compare " + gluedSrv + " vs " + digitLeadPath + " and " + digitOnlyAbs +
                " with 1/2/3, 4/4, C/G, Major"
        };
        const StgDiffReport r = diffStgBytes(baseBytes, encodeTree(vTree.root), opts);
        const std::string json = formatStgDiffJson(r);
        const std::string md = formatStgDiffMarkdown(r);

        auto noR5RawSlashPaths = [](const std::string& text) {
            return text.find("/srv/") == std::string::npos &&
                   text.find("/123/") == std::string::npos;
        };

        CHECK("R5 P1 #1a: JSON rejects path-bearing hypothesis and percent-encodes XML slashes losslessly",
              isValidJson(json) && !r.hypothesisValidationOk && r.engineeringHypotheses.empty() &&
              noR5RawSlashPaths(json) &&
              json.find("\"sourceX%2Fsrv%2Fprivate%2Fstyle.stg\"") != std::string::npos &&
              json.find("\"%2F123%2Fprivate%2Fstyle.stg\"") != std::string::npos &&
              json.find("\"1%2F2%2F3\"") != std::string::npos &&
              json.find("\"4%2F4\"") != std::string::npos &&
              json.find("\"C%2FG\"") != std::string::npos &&
              json.find("\"Major\"") != std::string::npos);

        CHECK("R5 P1 #1b: Markdown rejects path-bearing hypothesis and percent-encodes XML slashes losslessly",
              isValidUtf8(md) && !r.hypothesisValidationOk &&
              noR5RawSlashPaths(md) &&
              md.find("`sourceX%2Fsrv%2Fprivate%2Fstyle.stg`") != std::string::npos &&
              md.find("`%2F123%2Fprivate%2Fstyle.stg`") != std::string::npos &&
              md.find("`1%2F2%2F3`") != std::string::npos &&
              md.find("`4%2F4`") != std::string::npos &&
              md.find("`C%2FG`") != std::string::npos &&
              md.find("`Major`") != std::string::npos);
    }

    // R5 P2 #1: Verify hard-link-only pre-publish backup preserves exact inode & metadata on failure
    // and replaces atomically with 0 leftover temp/backup files on success.
    {
        const fs::path targetJson = workDir / "r5_target.json";
        const fs::path targetMd = workDir / "r5_target.md";
        CHECK("R5 P2 #1: write initial targets",
              writeFileBytes(targetJson, "{\"v\": 1}\n") && writeFileBytes(targetMd, "# v1\n"));
        struct stat beforeSt {};
        CHECK("R5 P2 #1: stat initial targetJson", ::stat(targetJson.c_str(), &beforeSt) == 0);

        // Failing multi-output overwrite (second target is a symlink) must leave first target's
        // exact (st_dev, st_ino) and content untouched with zero leftovers.
        const fs::path symSecond = workDir / "r5_sym_second.md";
        fs::create_symlink(targetMd, symSecond);
        std::string out;
        int rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--json-out", targetJson.string(), "--md-out", symSecond.string(), "--overwrite"
        }, out);
        struct stat afterFailSt {};
        const bool afterFailOk = (::stat(targetJson.c_str(), &afterFailSt) == 0);
        CHECK("R5 P2 #1a: failed multi-output --overwrite leaves existing target inode & content untouched",
              rc != 0 && afterFailOk &&
              afterFailSt.st_dev == beforeSt.st_dev && afterFailSt.st_ino == beforeSt.st_ino &&
              readFileBytes(targetJson) == "{\"v\": 1}\n" && countTempOrBackupFiles(workDir) == 0);
        fs::remove(symSecond);

        // Clean hard-link-backed --overwrite replaces both files atomically with 0 leftovers.
        rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--label", "r5_overwrite_ok",
            "--json-out", targetJson.string(), "--md-out", targetMd.string(), "--overwrite"
        }, out);
        const std::string replaced = readFileBytes(targetJson);
        CHECK("R5 P2 #1b: hard-link-backed --overwrite publishes both files atomically with 0 leftovers",
              rc == 0 && isValidJson(replaced) &&
              replaced.find("\"pairLabel\": \"r5_overwrite_ok\"") != std::string::npos &&
              countTempOrBackupFiles(workDir) == 0);
    }

    std::error_code ec;
    fs::remove_all(workDir, ec);
}

void testSuite13Round6ReviewRegressions(const std::string& baseBytes) {
    std::printf("\n[Suite 13] Cross-model Round-6 review P1 #1..#3 regressions\n");
    const fs::path workDir = makeTempWorkDir("r6_reg");
    const fs::path basePath = workDir / "base.stg";
    CHECK("R6 setup: write baseline", writeFileBytes(basePath, baseBytes));

    const std::string usersPrefix = std::string("/") + "Users" + "/";
    const std::string tmpPrefix = std::string("/") + "tmp" + "/";

    // R6 P1 #1A: Fail-closed caller hypothesis validation (library + CLI) rejects EVERY path-bearing
    // hypothesis without echoing the rejected path or writing any output file, while allowing valid "::" syntax.
    {
        const std::vector<std::string> badHypotheses = {
            "/secret",
            "/srv",
            usersPrefix,
            tmpPrefix,
            "sourceX/srv/private/style.stg",
            "/123/private/style.stg",
            "abcC:\\secret",
            "~/priv",
            "file:///srv/x",
            "C:secret.stg"
        };
        bool allRejectedInLib = true;
        bool allRejectedInCli = true;
        const fs::path blockedJson = workDir / "r6_hyp_blocked.json";
        for (const auto& bad : badHypotheses) {
            std::string err;
            if (validateEngineeringHypothesis(bad, err) || err.empty() || err.find(bad) != std::string::npos) {
                allRejectedInLib = false;
            }
            StgDiffOptions opts;
            opts.engineeringHypotheses = {bad};
            const StgDiffReport r = diffStgBytes(baseBytes, baseBytes, opts);
            if (r.hypothesisValidationOk || !r.engineeringHypotheses.empty()) {
                allRejectedInLib = false;
            }
            std::string cliOut;
            const int rc = runSubprocess({
                STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
                "--hypothesis", bad, "--json-out", blockedJson.string(), "--allow-unvalidated"
            }, cliOut);
            if (rc == 0 || fs::exists(blockedJson) || cliOut.find(bad) != std::string::npos) {
                allRejectedInCli = false;
            }
        }
        CHECK("R6 P1 #1A: library rejects all path/URI/drive caller hypotheses fail-closed without echoing input",
              allRejectedInLib);
        CHECK("R6 P1 #1A: CLI rejects all path/URI/drive --hypothesis flags fail-closed with 0 files written",
              allRejectedInCli && !fs::exists(blockedJson));

        // Valid structured hypothesis using "::" passes cleanly in library and CLI.
        const std::string validHyp = "CHORD_TABLE::Min@cv changed from 0,4,7,11 to 0,3,7,10";
        std::string okErr;
        const fs::path okJson = workDir / "r6_hyp_ok.json";
        std::string cliOut;
        const int rcOk = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--hypothesis", validHyp, "--json-out", okJson.string()
        }, cliOut);
        const std::string okJsonText = readFileBytes(okJson);
        CHECK("R6 P1 #1A: valid hypothesis using :: passes library and CLI cleanly",
              validateEngineeringHypothesis(validHyp, okErr) &&
              rcOk == 0 && isValidJson(okJsonText) &&
              okJsonText.find(validHyp) != std::string::npos);
    }

    // R6 P1 #1B & #2: Non-heuristic bijective-percent-v1 encoding + hash-tagged sensitive OS path redaction.
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* var1 = findChild(*getStyleSession(vTree.root), "Var1.scn");
        const std::string sensAlice = usersPrefix + "alice/foo";
        const std::string sensBob = usersPrefix + "bob/bar";
        const std::string sensWin = "abcC:\\secret";

        var1->children.push_back(build::detail::leaf(
            "R6Evidence.xml",
            "<PARAMS plain1=\"120\" plain2=\"Maj\" plain3=\"Parallel\" plain4=\"Var1\" "
                "chord=\"C/G/B\" timing=\"1/2/3ms\" meter=\"4/4\" "
                "p1=\"/secret\" p2=\"/srv\" "
                "s1=\"" + sensAlice + "\" s2=\"" + sensBob + "\" s3=\"" + tmpPrefix + "\" s4=\"" + sensWin + "\">" +
                "C/G/B 1/2/3ms 4/4 /secret /srv " + sensAlice + " " + sensWin + "</PARAMS>"));

        const StgDiffReport r = diffStgBytes(baseBytes, encodeTree(vTree.root));
        const std::string json = formatStgDiffJson(r);
        const std::string md = formatStgDiffMarkdown(r);

        // Distinct sensitive paths must yield distinct 16-hex SHA-256 placeholders.
        const std::string redAlice = redactLocalPaths(sensAlice);
        const std::string redBob = redactLocalPaths(sensBob);

        CHECK("R6 P1 #1B/#2a: JSON stamps evidence_value_encoding=bijective-percent-v1, keeps plain values verbatim, percent-encodes C/G/B, 1/2/3ms, 4/4, /secret, /srv, and hash-redacts sensitive OS leaks",
              isValidJson(json) &&
              json.find("\"evidence_value_encoding\": \"bijective-percent-v1\"") != std::string::npos &&
              json.find("\"120\"") != std::string::npos &&
              json.find("\"Maj\"") != std::string::npos &&
              json.find("\"Parallel\"") != std::string::npos &&
              json.find("\"Var1\"") != std::string::npos &&
              json.find("\"C%2FG%2FB\"") != std::string::npos &&
              json.find("\"1%2F2%2F3ms\"") != std::string::npos &&
              json.find("\"4%2F4\"") != std::string::npos &&
              json.find("\"%2Fsecret\"") != std::string::npos &&
              json.find("\"%2Fsrv\"") != std::string::npos &&
              json.find("\"/secret\"") == std::string::npos &&
              json.find("\"/srv\"") == std::string::npos &&
              json.find(" /secret") == std::string::npos &&
              json.find(" /srv") == std::string::npos &&
              json.find(usersPrefix) == std::string::npos &&
              json.find(tmpPrefix) == std::string::npos &&
              json.find("alice") == std::string::npos &&
              json.find("bob") == std::string::npos &&
              json.find("abcC:") == std::string::npos &&
              redAlice != redBob &&
              redAlice.rfind("[REDACTED_SENSITIVE_PATH:sha256=", 0) == 0 &&
              json.find(redAlice) != std::string::npos &&
              json.find(redBob) != std::string::npos);

        CHECK("R6 P1 #1B/#2b: Markdown documents bijective-percent-v1, encodes C/G/B, 1/2/3ms, 4/4, /secret, /srv, and hash-redacts sensitive OS leaks",
              isValidUtf8(md) &&
              md.find("`bijective-percent-v1`") != std::string::npos &&
              md.find("`C%2FG%2FB`") != std::string::npos &&
              md.find("`1%2F2%2F3ms`") != std::string::npos &&
              md.find("`4%2F4`") != std::string::npos &&
              md.find("`%2Fsecret`") != std::string::npos &&
              md.find("`%2Fsrv`") != std::string::npos &&
              md.find("`/secret`") == std::string::npos &&
              md.find("`/srv`") == std::string::npos &&
              md.find(usersPrefix) == std::string::npos &&
              md.find(tmpPrefix) == std::string::npos &&
              md.find("alice") == std::string::npos &&
              md.find("bob") == std::string::npos &&
              md.find(redAlice) != std::string::npos &&
              md.find(redBob) != std::string::npos);

        // Verify bijective-percent-v1 inverse round-trip on raw {0xFF} vs literal "%FF" vs "C/G/B" vs "/secret".
        const std::string rawFf(1, static_cast<char>(0xFF));
        const std::string litPctFf = "%FF";
        CHECK("R6 P1 #1B/#2c: bijective-percent-v1 encodes raw {0xFF} -> %FF and ASCII %FF -> %25FF distinctly",
              encodeEvidenceValueBijective(rawFf) == "%FF" &&
              encodeEvidenceValueBijective(litPctFf) == "%25FF" &&
              encodeEvidenceValueBijective("C/G/B") == "C%2FG%2FB" &&
              encodeEvidenceValueBijective("1/2/3ms") == "1%2F2%2F3ms" &&
              encodeEvidenceValueBijective("4/4") == "4%2F4" &&
              encodeEvidenceValueBijective("/secret") == "%2Fsecret" &&
              encodeEvidenceValueBijective("/srv") == "%2Fsrv" &&
              encodeEvidenceValueBijective("120") == "120");
    }

    // R6 P1 #3: Under --overwrite, initially absent targets publish ONLY via no-clobber linkat
    // (never unconditional renameat) so a concurrently created file is NEVER clobbered or deleted.
    {
        // Mixed run: initially absent JSON + initially existing MD under --overwrite.
        const fs::path absentJson = workDir / "r6_absent.json";
        const fs::path existingMd = workDir / "r6_existing.md";
        CHECK("R6 P1 #3a: seed existing MD only", writeFileBytes(existingMd, "# old\n"));
        std::string out;
        const int rcMix = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--label", "r6_mixed_overwrite",
            "--json-out", absentJson.string(), "--md-out", existingMd.string(), "--overwrite"
        }, out);
        CHECK("R6 P1 #3a: --overwrite with initially absent JSON + existing MD succeeds cleanly with 0 leftovers",
              rcMix == 0 && fs::exists(absentJson) && isValidJson(readFileBytes(absentJson)) &&
              readFileBytes(existingMd).find("r6_mixed_overwrite") != std::string::npos &&
              countTempOrBackupFiles(workDir) == 0);

        // Concurrent creation race against initially absent target under --overwrite:
        // If the concurrent creator creates the target before linkat, CLI must fail closed (EEXIST)
        // without clobbering or deleting the concurrently created file AND roll back existingMd cleanly.
        bool raceInvariantOk = true;
        for (int iter = 0; iter < 6; ++iter) {
            const fs::path raceJson = workDir / ("r6_race_" + std::to_string(iter) + ".json");
            const fs::path raceMd = workDir / ("r6_race_" + std::to_string(iter) + ".md");
            const std::string oldMdSentinel = "# prior_md_" + std::to_string(iter) + "\n";
            const std::string concurrentSentinel = "{\"concurrent_writer\": true}\n";
            if (!writeFileBytes(raceMd, oldMdSentinel)) {
                raceInvariantOk = false;
                break;
            }

            std::atomic<bool> stopCreator{false};
            std::atomic<bool> creatorWon{false};
            std::thread creator([&]() {
                while (!stopCreator.load(std::memory_order_relaxed)) {
                    // Wait until staging file appears in workDir, then race O_CREAT|O_EXCL on raceJson.
                    if (countTempOrBackupFiles(workDir) > 0) {
                        const int fd = ::open(raceJson.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
                        if (fd >= 0) {
                            const ssize_t w = ::write(fd, concurrentSentinel.data(), concurrentSentinel.size());
                            (void)::close(fd);
                            if (w == static_cast<ssize_t>(concurrentSentinel.size())) {
                                creatorWon.store(true, std::memory_order_relaxed);
                            }
                        }
                        break;
                    }
                    std::this_thread::yield();
                }
            });

            std::string raceOut;
            const int rcRace = runSubprocess({
                STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
                "--label", "r6_race_" + std::to_string(iter),
                "--json-out", raceJson.string(), "--md-out", raceMd.string(), "--overwrite"
            }, raceOut);
            stopCreator.store(true, std::memory_order_relaxed);
            creator.join();

            if (countTempOrBackupFiles(workDir) != 0) {
                raceInvariantOk = false;
                break;
            }
            if (rcRace != 0) {
                // No-clobber fail-closed: concurrent writer's file MUST survive intact and raceMd must be rolled back.
                if (!fs::exists(raceJson) ||
                    readFileBytes(raceJson) != concurrentSentinel ||
                    readFileBytes(raceMd) != oldMdSentinel) {
                    raceInvariantOk = false;
                    break;
                }
            } else {
                // CLI won cleanly: valid JSON & updated MD.
                if (!isValidJson(readFileBytes(raceJson)) ||
                    readFileBytes(raceMd).find("r6_race_" + std::to_string(iter)) == std::string::npos) {
                    raceInvariantOk = false;
                    break;
                }
            }
            std::error_code rmEc;
            fs::remove(raceJson, rmEc);
            fs::remove(raceMd, rmEc);
        }
        CHECK("R6 P1 #3b: concurrent target creation under --overwrite never clobbers or deletes concurrent file and leaves 0 leftovers",
              raceInvariantOk);
    }

    std::error_code ec;
    fs::remove_all(workDir, ec);
}

void testSuite14Round7ReviewRegressions(const std::string& baseBytes) {
    std::printf("\n[Suite 14] Cross-model Round-7 review P1 #1 + P2 #1 regressions\n");
    const fs::path workDir = makeTempWorkDir("r7_reg");
    const fs::path basePath = workDir / "base.stg";
    CHECK("R7 setup: write baseline", writeFileBytes(basePath, baseBytes));

    const std::string usersPrefix = std::string("/") + "Users" + "/";

    // R7 P1 #1: changedProperty (--property) is NEVER basename-truncated; it uses the exact same
    // sensitive OS redaction + bijective-percent-v1 pipeline as XML evidence values.
    {
        const fs::path p1Json = workDir / "r7_prop_cgb.json";
        const fs::path p1Md = workDir / "r7_prop_cgb.md";
        std::string out;
        const int rc1 = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--property", "C/G/B", "--json-out", p1Json.string(), "--md-out", p1Md.string()
        }, out);
        const std::string j1 = readFileBytes(p1Json);
        const std::string m1 = readFileBytes(p1Md);
        CHECK("R7 P1 #1a: --property 'C/G/B' encodes losslessly as C%2FG%2FB in JSON & Markdown (never truncated to B)",
              rc1 == 0 && isValidJson(j1) && isValidUtf8(m1) &&
              j1.find("\"changedProperty\": \"C%2FG%2FB\"") != std::string::npos &&
              m1.find("`C%2FG%2FB`") != std::string::npos);

        const fs::path p2Json = workDir / "r7_prop_timing.json";
        const fs::path p2Md = workDir / "r7_prop_timing.md";
        const int rc2 = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--property", "1/2/3ms", "--json-out", p2Json.string(), "--md-out", p2Md.string()
        }, out);
        const std::string j2 = readFileBytes(p2Json);
        const std::string m2 = readFileBytes(p2Md);
        CHECK("R7 P1 #1b: --property '1/2/3ms' encodes losslessly as 1%2F2%2F3ms in JSON & Markdown (never truncated to 3ms)",
              rc2 == 0 && isValidJson(j2) && isValidUtf8(m2) &&
              j2.find("\"changedProperty\": \"1%2F2%2F3ms\"") != std::string::npos &&
              m2.find("`1%2F2%2F3ms`") != std::string::npos);

        const std::string sensProp = usersPrefix + "alice/x";
        const std::string expectedSens = redactLocalPaths(sensProp);
        const fs::path p3Json = workDir / "r7_prop_sens.json";
        const fs::path p3Md = workDir / "r7_prop_sens.md";
        const int rc3 = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--property", sensProp, "--json-out", p3Json.string(), "--md-out", p3Md.string()
        }, out);
        const std::string j3 = readFileBytes(p3Json);
        const std::string m3 = readFileBytes(p3Md);
        CHECK("R7 P1 #1c: sensitive --property redacts to [REDACTED_SENSITIVE_PATH:sha256=...] with 0 leaks",
              rc3 == 0 && isValidJson(j3) && isValidUtf8(m3) &&
              expectedSens.rfind("[REDACTED_SENSITIVE_PATH:sha256=", 0) == 0 &&
              j3.find("\"changedProperty\": \"" + expectedSens + "\"") != std::string::npos &&
              m3.find("`" + expectedSens + "`") != std::string::npos &&
              j3.find("alice") == std::string::npos &&
              j3.find(usersPrefix) == std::string::npos &&
              m3.find("alice") == std::string::npos &&
              m3.find(usersPrefix) == std::string::npos);
    }

    // R7 P2 #1: Ordinary label colons ("A: the chord table changed", "Key A: minor") are accepted
    // cleanly in caller hypotheses, while Windows drive prefixes ("C:secret.stg", "C:\secret",
    // "C:/secret", "abcC:\secret") remain rejected fail-closed.
    {
        const std::string h1 = "A: the chord table changed";
        const std::string h2 = "Key A: minor";
        std::string err;
        const fs::path okJson = workDir / "r7_colon_ok.json";
        std::string cliOut;
        const int rcOk = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--hypothesis", h1, "--hypothesis", h2, "--json-out", okJson.string()
        }, cliOut);
        const std::string okJsonText = readFileBytes(okJson);
        CHECK("R7 P2 #1a: ordinary label colons ('A: the chord table changed', 'Key A: minor') pass library & CLI",
              validateEngineeringHypothesis(h1, err) &&
              validateEngineeringHypothesis(h2, err) &&
              rcOk == 0 && isValidJson(okJsonText) &&
              okJsonText.find(h1) != std::string::npos &&
              okJsonText.find(h2) != std::string::npos);

        const std::vector<std::string> badDrives = {
            "C:secret.stg",
            "check C:secret.stg",
            "C:\\secret",
            "C:/secret",
            "abcC:\\secret"
        };
        bool allBadRejected = true;
        const fs::path blockedJson = workDir / "r7_drive_blocked.json";
        for (const auto& bad : badDrives) {
            std::string bErr;
            if (validateEngineeringHypothesis(bad, bErr) || bErr.empty()) {
                allBadRejected = false;
            }
            std::string bOut;
            const int rcBad = runSubprocess({
                STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
                "--hypothesis", bad, "--json-out", blockedJson.string()
            }, bOut);
            if (rcBad == 0 || fs::exists(blockedJson)) {
                allBadRejected = false;
            }
        }
        CHECK("R7 P2 #1b: Windows drive prefixes (C:secret.stg, C:\\secret, C:/secret, abcC:\\secret) remain rejected fail-closed",
              allBadRejected && !fs::exists(blockedJson));
    }

    std::error_code ec;
    fs::remove_all(workDir, ec);
}

std::string makeSmfMetaEvent(uint8_t metaType, const std::string& payload) {
    std::string out;
    out += static_cast<char>(0xFFu);
    out += static_cast<char>(metaType);
    build::detail::vlq(out, static_cast<uint32_t>(payload.size()));
    out += payload;
    return out;
}

std::string buildRealPa5xStructureSyntheticStgBytes() {
    const std::string baseBytes = buildValidSyntheticStgBytes();
    if (baseBytes.empty()) {
        return {};
    }
    auto tree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
    if (!tree.ok) {
        return {};
    }

    // Real Pa5X STAGE v2 r0
    if (auto* stageDesc = findChild(tree.root, "StageDescription.xml")) {
        const size_t pos = stageDesc->payload.find("<STAGE");
        if (pos != std::string::npos) {
            const size_t gt = stageDesc->payload.find('>', pos);
            if (gt != std::string::npos) {
                stageDesc->payload.replace(pos, gt - pos + 1, "<STAGE version=\"2\" release=\"0\">");
            }
        }
    }

    // Add embedded KbdSet1.scn/Upper1.ksc/ClipDescription.xml for NF-12A.3 Bass Inversion
    if (auto* mainSsn = findChild(tree.root, "Main.ssn")) {
        roottree::Node upperKsc;
        upperKsc.kind = roottree::Node::Branch;
        upperKsc.name = "Upper1.ksc";
        upperKsc.children.push_back(build::detail::leaf(
            "ClipDescription.xml",
            "<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"yes\"?>\n"
            "<CLIP version=\"0\" release=\"1\">\n"
            "  <PARAMS>\n"
            "    <KeyboardProcessing bassinversion=\"0\" />\n"
            "  </PARAMS>\n"
            "</CLIP>\n"));
        if (auto* existingKbd = findChild(*mainSsn, "KbdSet1.scn")) {
            existingKbd->children.push_back(std::move(upperKsc));
        } else {
            roottree::Node kbdScn;
            kbdScn.kind = roottree::Node::Branch;
            kbdScn.name = "KbdSet1.scn";
            kbdScn.children.push_back(std::move(upperKsc));
            mainSsn->children.push_back(std::move(kbdScn));
        }
    }

    // Add StyleClip ClipDescription.xml params + embedded .csc leaf under Synthetic.stc
    auto* mainSsn = findChild(tree.root, "Main.ssn");
    auto* songScn = mainSsn ? findChild(*mainSsn, "SongStyle1.scn") : nullptr;
    auto* stc = songScn ? findChild(*songScn, "Synthetic.stc") : nullptr;
    if (stc != nullptr) {
        const std::string stcClipXml =
            "<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"yes\"?>\n"
            "<CLIP version=\"0\" release=\"6\">\n"
            "  <PARAMS>\n"
            "    <Tempo value=\"120\" />\n"
            "    <Signature numerator=\"4\" denominator=\"2\" />\n"
            "    <ChordFollow value=\"0\" />\n"
            "    <LimitKeyRange acc1=\"0\" />\n"
            "  </PARAMS>\n"
            "</CLIP>\n";
        if (auto* stcDesc = findChild(*stc, "ClipDescription.xml")) {
            stcDesc->payload = stcClipXml;
        } else {
            stc->children.push_back(build::detail::leaf("ClipDescription.xml", stcClipXml));
        }
        roottree::Node cscBranch;
        cscBranch.kind = roottree::Node::Branch;
        cscBranch.name = "ChordSeq.csc";
        cscBranch.children.push_back(build::detail::leaf(
            "ClipDescription.xml",
            "<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"yes\"?>\n"
            "<CLIP version=\"0\" release=\"1\">\n"
            "  <PARAMS>\n"
            "    <OriginalKey value=\"C\" />\n"
            "  </PARAMS>\n"
            "</CLIP>\n"));
        stc->children.push_back(std::move(cscBranch));
    }

    // Real Pa5X Acc1.pdc in Var1.scn: PadClip r3, real PARAMS tags, tick-24 selects/CC7/10/11,
    // tick-0 42 7F 78 02 20 block (88 B logical) & tick-24 42 7F 78 06 01 block (9 B logical).
    auto* styleSess = getStyleSession(tree.root);
    auto* var1 = styleSess ? findChild(*styleSess, "Var1.scn") : nullptr;
    if (var1 == nullptr) {
        return {};
    }

    roottree::Node acc1;
    acc1.kind = roottree::Node::Branch;
    acc1.name = "Acc1.pdc";
    acc1.children.push_back(build::detail::leaf(
        "ClipDescription.xml",
        "<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"yes\"?>\n"
        "<CLIP version=\"0\" release=\"3\">\n"
        "  <PARAMS>\n"
        "    <Loop length=\"1536\" number=\"1\" />\n"
        "    <Pattern type=\"Accompaniment\" />\n"
        "    <NTR value=\"0\" />\n"
        "    <NTT value=\"1\" />\n"
        "    <WrapAroundDegree value=\"8\" />\n"
        "    <KeyLow value=\"21\" />\n"
        "    <KeyHigh value=\"108\" />\n"
        "    <ORIGINAL_CHORD>\n"
        "      <CV1 root=\"0\" chord=\"Maj\" />\n"
        "    </ORIGINAL_CHORD>\n"
        "    <CHORD_TABLE>\n"
        "      <Maj cv=\"1\" />\n"
        "      <Min cv=\"1\" />\n"
        "    </CHORD_TABLE>\n"
        "  </PARAMS>\n"
        "</CLIP>\n"));

    std::vector<uint8_t> block0220(87, 0x00u); // + leading 0xF0 = 88 logical bytes
    block0220[0] = 0x42u;
    block0220[1] = 0x7Fu;
    block0220[2] = 0x78u;
    block0220[3] = 0x02u;
    block0220[4] = 0x20u;
    block0220.back() = 0xF7u;

    std::vector<build::detail::Ev> accHead = build::detail::head(true, 120);
    accHead.push_back({0, 5, makeSmfSysexEvent(block0220)});
    // Real Pa5X tick-24 factory select + volume/pan/expression + 42 7F 78 06 01 (9 B logical)
    accHead.push_back({24, 1, {char(0xB0), char(0), char(121)}});
    accHead.push_back({24, 2, {char(0xB0), char(32), char(0)}});
    accHead.push_back({24, 3, {char(0xC0), char(0)}});
    accHead.push_back({24, 4, {char(0xB0), char(7), char(100)}});
    accHead.push_back({24, 5, {char(0xB0), char(10), char(64)}});
    accHead.push_back({24, 6, {char(0xB0), char(11), char(95)}});
    accHead.push_back({24, 7, makeSmfSysexEvent({0x42, 0x7F, 0x78, 0x06, 0x01, 0x00, 0x40, 0xF7})});

    std::vector<build::detail::Ev> cv1Notes = {
        {0, 1, {char(0x90), char(60), char(100)}},
        {384, 0, {char(0x80), char(60), char(64)}}
    };
    acc1.children.push_back(build::detail::leaf(
        "Main.mid",
        build::detail::smf(1, {build::detail::track(accHead, 1536), build::detail::track(cv1Notes, 1536)})));
    var1->children.push_back(std::move(acc1));

    if (auto* var1Desc = findChild(*var1, "SceneDescription.xml")) {
        const std::string needle = "<RESOURCE name=\"Drum.pdc\" track=\"2\" type=\"PadClip\" />";
        const size_t at = var1Desc->payload.find(needle);
        if (at != std::string::npos) {
            var1Desc->payload.replace(
                at, needle.size(),
                needle + "\n  <RESOURCE name=\"Acc1.pdc\" track=\"4\" type=\"PadClip\" />");
        }
    }

    return encodeTree(tree.root);
}

void testSuite15RealPa5xStructureAndFeatures() {
    std::printf("\n[Suite 15] Real-Pa5X synthetic structure: F1, F2, F3, F4, F7, F8 coverage\n");
    const std::string pa5xBase = buildRealPa5xStructureSyntheticStgBytes();
    CHECK("built real-structure Pa5X synthetic baseline (0 private bytes)", !pa5xBase.empty());
    if (pa5xBase.empty()) {
        return;
    }

    const fs::path workDir = makeTempWorkDir("real_pa5x");
    const fs::path basePath = workDir / "NF12A_00_BASE.stg";
    CHECK("F1 setup: write real-structure baseline", writeFileBytes(basePath, pa5xBase));

    // F1: --help documents --allow-unvalidated requirement for real Pa5X .stg files
    {
        std::string helpOut;
        const int rcHelp = runSubprocess({STG_DIFF_BIN, "--help"}, helpOut);
        CHECK("F1: CLI --help documents --allow-unvalidated for real Pa5X .stg (tick-0 & STAGE v1 r2) without internal tags",
              rcHelp == 0 &&
              helpOut.find("--allow-unvalidated") != std::string::npos &&
              helpOut.find("STAGE v1 r2") != std::string::npos &&
              helpOut.find("tick-0") != std::string::npos &&
              helpOut.find("NATIVE_SOUND_WRITE_HOLD") != std::string::npos &&
              helpOut.find("(F1)") == std::string::npos);

        const fs::path strictJson = workDir / "strict.json";
        std::string strictOut;
        const int rcStrict = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--json-out", strictJson.string()
        }, strictOut);
        CHECK("F1: strict CLI exits 5 on real-structure Pa5X .stg and writes 0 output files",
              rcStrict == 5 && !fs::exists(strictJson));

        const fs::path allowJson = workDir / "allow.json";
        const fs::path allowMd = workDir / "allow.md";
        std::string allowOut;
        const int rcAllow = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", basePath.string(),
            "--json-out", allowJson.string(), "--md-out", allowMd.string(), "--allow-unvalidated"
        }, allowOut);
        const std::string j = readFileBytes(allowJson);
        CHECK("F1: --allow-unvalidated exits 0 on clean-hygiene real-structure .stg with roundTripByteExact=true",
              rcAllow == 0 && isValidJson(j) &&
              j.find("\"validateStgOk\": false") != std::string::npos &&
              j.find("\"roundTripByteExact\": true") != std::string::npos &&
              j.find("\"hygieneClean\": true") != std::string::npos);
    }

    // F3: NF-12A.2 SMF-track CV2/CV3 & sparse CV6 (empty Track 5 placeholder) + CHORD_TABLE ref separation
    {
        // Variant 1: Add SMF Track 2 (CV2) with note C4 & Track 3 (CV3) on Var1 Acc1, plus CV2 on Intro1 Drum
        auto vCvTree = roottree::parse(reinterpret_cast<const uint8_t*>(pa5xBase.data()), pa5xBase.size());
        auto* vAcc1Mid = findChild(*findChild(*findChild(*getStyleSession(vCvTree.root), "Var1.scn"), "Acc1.pdc"), "Main.mid");
        auto* vIntroMid = findChild(*findChild(*findChild(*getStyleSession(vCvTree.root), "Intro1.scn"), "Drum.pdc"), "Main.mid");
        CHECK("F3 setup: located Var1 Acc1 & Intro1 Drum Main.mid", vAcc1Mid != nullptr && vIntroMid != nullptr);

        std::vector<build::detail::Ev> h = build::detail::head(true, 120);
        h.push_back({24, 1, {char(0xB0), char(0), char(121)}});
        h.push_back({24, 2, {char(0xB0), char(32), char(0)}});
        h.push_back({24, 3, {char(0xC0), char(0)}});
        std::vector<build::detail::Ev> n1 = {{0, 1, {char(0x90), char(60), char(100)}}, {384, 0, {char(0x80), char(60), char(64)}}};
        std::vector<build::detail::Ev> n2 = {{0, 1, {char(0x90), char(63), char(100)}}, {384, 0, {char(0x80), char(63), char(64)}}};
        std::vector<build::detail::Ev> n3 = {{0, 1, {char(0x90), char(67), char(100)}}, {384, 0, {char(0x80), char(67), char(64)}}};
        vAcc1Mid->payload = build::detail::smf(1, {
            build::detail::track(h, 1536),
            build::detail::track(n1, 1536),
            build::detail::track(n2, 1536),
            build::detail::track(n3, 1536)
        });
        auto ih = build::detail::head(true, 120);
        build::detail::select(ih, {120, 0, 0});
        vIntroMid->payload = build::detail::smf(1, {
            build::detail::track(ih, 1536),
            build::detail::track(n1, 1536),
            build::detail::track(n2, 1536)
        });

        const StgDiffReport rCv = diffStgBytes(pa5xBase, encodeTree(vCvTree.root));
        bool sawVar1Cv2 = false;
        bool sawVar1Cv3 = false;
        bool sawIntroCv2 = false;
        for (const auto& d : rCv.cvDiff.deltas) {
            if (d.elementName == "Var1" && d.cvIndex == 2 && d.changeKind == "added" &&
                d.source == "smf_track" && !d.variantEmptyPlaceholder && !d.isReferenceOnly) {
                sawVar1Cv2 = true;
            }
            if (d.elementName == "Var1" && d.cvIndex == 3 && d.changeKind == "added" &&
                d.source == "smf_track" && !d.variantEmptyPlaceholder && !d.isReferenceOnly) {
                sawVar1Cv3 = true;
            }
            if (d.elementName == "Intro1" && d.cvIndex == 2 && d.changeKind == "added" &&
                d.source == "smf_track" && !d.variantEmptyPlaceholder) {
                sawIntroCv2 = true;
            }
        }
        bool var1PerElemOk = false;
        for (const auto& pe : rCv.cvDiff.perElement) {
            if (pe.elementName == "Var1" && pe.changed &&
                pe.baselineCvIndices == std::vector<int>({1}) &&
                pe.variantCvIndices == std::vector<int>({1, 2, 3})) {
                var1PerElemOk = true;
            }
        }
        CHECK("F3 (NF-12A.2): SMF tracks 2/3 in Var1 & track 2 in Intro1 detected as smf_track CVs",
              sawVar1Cv2 && sawVar1Cv3 && sawIntroCv2 && var1PerElemOk && isValidJson(formatStgDiffJson(rCv)));

        // Variant 2: Sparse CV6 with empty placeholder tracks 2..5 (Track 5 empty!) and recorded notes on Track 6
        auto vSparseTree = roottree::parse(reinterpret_cast<const uint8_t*>(pa5xBase.data()), pa5xBase.size());
        auto* vSparseMid = findChild(*findChild(*findChild(*getStyleSession(vSparseTree.root), "Var1.scn"), "Acc1.pdc"), "Main.mid");
        vSparseMid->payload = build::detail::smf(1, {
            build::detail::track(h, 1536),
            build::detail::track(n1, 1536),
            build::detail::notesTrack({}, 1536), // Track 2 empty placeholder
            build::detail::notesTrack({}, 1536), // Track 3 empty placeholder
            build::detail::notesTrack({}, 1536), // Track 4 empty placeholder
            build::detail::notesTrack({}, 1536), // Track 5 empty placeholder
            build::detail::track(n2, 1536)       // Track 6 recorded CV6
        });
        const StgDiffReport rSparse = diffStgBytes(pa5xBase, encodeTree(vSparseTree.root));
        bool sawTrack5Empty = false;
        bool sawTrack6Recorded = false;
        for (const auto& d : rSparse.cvDiff.deltas) {
            if (d.elementName == "Var1" && d.cvIndex == 5 && d.source == "smf_track" &&
                d.changeKind == "added" && d.variantEmptyPlaceholder) {
                sawTrack5Empty = true;
            }
            if (d.elementName == "Var1" && d.cvIndex == 6 && d.source == "smf_track" &&
                d.changeKind == "added" && !d.variantEmptyPlaceholder) {
                sawTrack6Recorded = true;
            }
        }
        bool sparsePerElemOk = false;
        for (const auto& pe : rSparse.cvDiff.perElement) {
            if (pe.elementName == "Var1" && pe.changed &&
                pe.baselineCvIndices == std::vector<int>({1}) &&
                pe.variantCvIndices == std::vector<int>({1, 6})) {
                sparsePerElemOk = true;
            }
        }
        const std::string sparseJson = formatStgDiffJson(rSparse);
        CHECK("F3 (sparse CV6): empty Track 5 flagged emptyPlaceholder=true, Track 6 recorded, perElement=[1,6]",
              sawTrack5Empty && sawTrack6Recorded && sparsePerElemOk && isValidJson(sparseJson) &&
              sparseJson.find("\"variantEmptyPlaceholder\": true") != std::string::npos);

        // Variant 3 (NF-12A.1): CHORD_TABLE/Min@cv "1" -> "2" without recording a CV2 SMF track
        auto vCtTree = roottree::parse(reinterpret_cast<const uint8_t*>(pa5xBase.data()), pa5xBase.size());
        auto* vAcc1Desc = findChild(*findChild(*findChild(*getStyleSession(vCtTree.root), "Var1.scn"), "Acc1.pdc"), "ClipDescription.xml");
        const size_t minPos = vAcc1Desc->payload.find("<Min cv=\"1\" />");
        CHECK("F3/F7 setup: found CHORD_TABLE Min@cv", minPos != std::string::npos);
        vAcc1Desc->payload.replace(minPos, 14, "<Min cv=\"2\" />");

        const StgDiffReport rCt = diffStgBytes(pa5xBase, encodeTree(vCtTree.root));
        bool sawTrackedChordTableParam = false;
        for (const auto& d : rCt.parameterDiff.deltas) {
            if (d.elementPath == "CLIP::PARAMS::CHORD_TABLE::Min::@cv" &&
                d.baselineValue == "1" && d.variantValue == "2" && d.isTrackedNativeParam) {
                sawTrackedChordTableParam = true;
            }
        }
        bool sawChordTableRefCv = false;
        for (const auto& d : rCt.cvDiff.deltas) {
            if (d.elementName == "Var1" && d.cvIndex == 2 && d.source == "chord_table_ref" && d.isReferenceOnly) {
                sawChordTableRefCv = true;
            }
        }
        bool var1CvCountUnchanged = false;
        for (const auto& el : rCt.elementDiff.elements) {
            if (el.name == "Var1" && el.baseline.cvCount == 1u && el.variant.cvCount == 1u) {
                var1CvCountUnchanged = true;
            }
        }
        CHECK("F3/F7 (NF-12A.1): CHORD_TABLE/Min@cv tracked=true, source=chord_table_ref, recorded cvCount stays 1",
              sawTrackedChordTableParam && sawChordTableRefCv && var1CvCountUnchanged);
    }

    // F7: NF-12A.3 real Pa5X tag tracking across Acc1, StyleClip, ChordSeq.csc, and KbdSet1.ksc
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(pa5xBase.data()), pa5xBase.size());
        auto* accDesc = findChild(*findChild(*findChild(*getStyleSession(vTree.root), "Var1.scn"), "Acc1.pdc"), "ClipDescription.xml");
        accDesc->payload =
            "<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"yes\"?>\n"
            "<CLIP version=\"0\" release=\"3\">\n"
            "  <PARAMS>\n"
            "    <Loop length=\"1536\" number=\"0\" />\n"
            "    <Pattern type=\"Guitar\" />\n"
            "    <NTR value=\"1\" />\n"
            "    <NTT value=\"2\" />\n"
            "    <WrapAroundDegree value=\"1\" />\n"
            "    <KeyLow value=\"48\" />\n"
            "    <KeyHigh value=\"72\" />\n"
            "    <KeyRange enabled=\"1\" />\n"
            "    <Capo value=\"2\" />\n"
            "    <StringLow value=\"40\" />\n"
            "    <StringHigh value=\"76\" />\n"
            "    <HumanizeGuitar value=\"1\" />\n"
            "    <ORIGINAL_CHORD>\n"
            "      <CV1 root=\"0\" chord=\"Maj7\" />\n"
            "    </ORIGINAL_CHORD>\n"
            "    <CHORD_TABLE>\n"
            "      <Maj cv=\"1\" />\n"
            "      <Min cv=\"1\" />\n"
            "    </CHORD_TABLE>\n"
            "  </PARAMS>\n"
            "</CLIP>\n";

        auto* mainSsn = findChild(vTree.root, "Main.ssn");
        auto* kbdDesc = findChild(*findChild(*findChild(*mainSsn, "KbdSet1.scn"), "Upper1.ksc"), "ClipDescription.xml");
        const size_t biPos = kbdDesc->payload.find("bassinversion=\"0\"");
        CHECK("F7 setup: found KbdSet1 KeyboardProcessing@bassinversion", biPos != std::string::npos);
        kbdDesc->payload.replace(biPos, 17, "bassinversion=\"1\"");

        auto* stc = findChild(*findChild(*mainSsn, "SongStyle1.scn"), "Synthetic.stc");
        auto* stcDesc = stc ? findChild(*stc, "ClipDescription.xml") : nullptr;
        CHECK("F7 setup: found StyleClip ClipDescription.xml", stcDesc != nullptr);
        if (stcDesc != nullptr) {
            stcDesc->payload =
                "<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"yes\"?>\n"
                "<CLIP version=\"0\" release=\"6\">\n"
                "  <PARAMS>\n"
                "    <Tempo value=\"128\" />\n"
                "    <Signature numerator=\"3\" denominator=\"2\" />\n"
                "    <ChordFollow value=\"1\" />\n"
                "    <LimitKeyRange acc1=\"1\" />\n"
                "  </PARAMS>\n"
                "</CLIP>\n";
        }
        auto* cscDesc = findChild(*findChild(*stc, "ChordSeq.csc"), "ClipDescription.xml");
        cscDesc->payload =
            "<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"yes\"?>\n"
            "<CLIP version=\"0\" release=\"1\">\n"
            "  <PARAMS>\n"
            "    <OriginalKey value=\"G\" />\n"
            "  </PARAMS>\n"
            "</CLIP>\n";

        const StgDiffReport r = diffStgBytes(pa5xBase, encodeTree(vTree.root));
        const std::vector<std::string> expectedTrackedPaths = {
            "CLIP::PARAMS::Loop::@number",
            "CLIP::PARAMS::Pattern::@type",
            "CLIP::PARAMS::NTR::@value",
            "CLIP::PARAMS::NTT::@value",
            "CLIP::PARAMS::WrapAroundDegree::@value",
            "CLIP::PARAMS::KeyLow::@value",
            "CLIP::PARAMS::KeyHigh::@value",
            "CLIP::PARAMS::KeyRange::@enabled",
            "CLIP::PARAMS::Capo::@value",
            "CLIP::PARAMS::StringLow::@value",
            "CLIP::PARAMS::StringHigh::@value",
            "CLIP::PARAMS::HumanizeGuitar::@value",
            "CLIP::PARAMS::ORIGINAL_CHORD::CV1::@chord",
            "CLIP::PARAMS::KeyboardProcessing::@bassinversion",
            "CLIP::PARAMS::ChordFollow::@value",
            "CLIP::PARAMS::LimitKeyRange::@acc1",
            "CLIP::PARAMS::Tempo::@value",
            "CLIP::PARAMS::Signature::@numerator",
            "CLIP::PARAMS::OriginalKey::@value"
        };
        bool allTrackedFound = true;
        for (const auto& ep : expectedTrackedPaths) {
            bool matched = false;
            for (const auto& d : r.parameterDiff.deltas) {
                if (d.elementPath == ep && d.isTrackedNativeParam) {
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                std::fprintf(stderr, "    missing tracked param path: %s\n", ep.c_str());
                allTrackedFound = false;
            }
        }
        CHECK("F7 (NF-12A.3): all 19 real Pa5X native params (incl. ancestors ORIGINAL_CHORD/CHORD_TABLE & KbdSet .ksc) tracked=true",
              allTrackedFound && isValidJson(formatStgDiffJson(r)));
    }

    // F4 (NF-12A.4): tick-24 CC7/CC10/CC11 + PC paired deltas with sysex=0, visible in BOTH JSON & Markdown
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(pa5xBase.data()), pa5xBase.size());
        auto* accMid = findChild(*findChild(*findChild(*getStyleSession(vTree.root), "Var1.scn"), "Acc1.pdc"), "Main.mid");

        std::vector<uint8_t> block0220(87, 0x00u);
        block0220[0] = 0x42u; block0220[1] = 0x7Fu; block0220[2] = 0x78u; block0220[3] = 0x02u; block0220[4] = 0x20u;
        block0220.back() = 0xF7u;

        std::vector<build::detail::Ev> accHead = build::detail::head(true, 120);
        accHead.push_back({0, 5, makeSmfSysexEvent(block0220)});
        accHead.push_back({24, 1, {char(0xB0), char(0), char(121)}});
        accHead.push_back({24, 2, {char(0xB0), char(32), char(0)}});
        accHead.push_back({24, 3, {char(0xC0), char(5)}});           // PC 0 -> 5
        accHead.push_back({24, 4, {char(0xB0), char(7), char(80)}}); // CC7 100 -> 80
        accHead.push_back({24, 5, {char(0xB0), char(10), char(96)}});// CC10 64 -> 96
        accHead.push_back({24, 6, {char(0xB0), char(11), char(64)}});// CC11 95 -> 64
        accHead.push_back({24, 7, makeSmfSysexEvent({0x42, 0x7F, 0x78, 0x06, 0x01, 0x00, 0x40, 0xF7})});

        std::vector<build::detail::Ev> cv1Notes = {
            {0, 1, {char(0x90), char(60), char(100)}},
            {384, 0, {char(0x80), char(60), char(64)}}
        };
        accMid->payload = build::detail::smf(1, {build::detail::track(accHead, 1536), build::detail::track(cv1Notes, 1536)});

        const StgDiffReport r = diffStgBytes(pa5xBase, encodeTree(vTree.root));
        bool sawCc7 = false, sawCc10 = false, sawCc11 = false, sawPc = false, sawRawChannelDeltas = false;
        for (const auto& ld : r.midiSysexDiff.leafDiffs) {
            if (ld.leafPath.find("Acc1.pdc::Main.mid") != std::string::npos) {
                sawRawChannelDeltas = (ld.ccAdded == 3u && ld.ccRemoved == 3u && ld.pcAdded == 1u && ld.pcRemoved == 1u);
                for (const auto& pd : ld.pairedControllerDeltas) {
                    if (pd.changeKind == "cc_changed" && pd.trackIdx == 0 && pd.absTick == 24 && pd.channel == 1) {
                        if (pd.controller == 7 && pd.baselineValue == 100 && pd.variantValue == 80) { sawCc7 = true; }
                        if (pd.controller == 10 && pd.baselineValue == 64 && pd.variantValue == 96) { sawCc10 = true; }
                        if (pd.controller == 11 && pd.baselineValue == 95 && pd.variantValue == 64) { sawCc11 = true; }
                    }
                    if (pd.changeKind == "pc_changed" && pd.trackIdx == 0 && pd.absTick == 24 &&
                        pd.channel == 1 && pd.controller == -1 && pd.baselineValue == 0 && pd.variantValue == 5) {
                        sawPc = true;
                    }
                }
            }
        }
        const std::string json = formatStgDiffJson(r);
        const std::string md = formatStgDiffMarkdown(r);
        CHECK("F4 (NF-12A.4): tick-24 CC7/CC10/CC11 cc_changed + pc_changed with sysex=0 in JSON & Markdown",
              r.midiSysexDiff.totalSysexDeltas == 0u &&
              sawCc7 && sawCc10 && sawCc11 && sawPc && sawRawChannelDeltas &&
              isValidJson(json) &&
              json.find("\"pairedControllerDeltas\"") != std::string::npos &&
              md.find("`cc_changed`") != std::string::npos &&
              md.find("`CC7`") != std::string::npos &&
              md.find("`100 -> 80`") != std::string::npos &&
              md.find("`CC10`") != std::string::npos &&
              md.find("`64 -> 96`") != std::string::npos &&
              md.find("`CC11`") != std::string::npos &&
              md.find("`95 -> 64`") != std::string::npos &&
              md.find("`pc_changed`") != std::string::npos);
    }

    // F2: Korg SysEx family headers (42 7F 78 06 01 / 02 20 / 02 10 / 02 30 / 42 3F 78 01 00/01) + offset base "F0"
    // + deterministic cascade on insertion inside 22 tick-0 78 02 20 blocks
    {
        auto bTree = roottree::parse(reinterpret_cast<const uint8_t*>(pa5xBase.data()), pa5xBase.size());
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(pa5xBase.data()), pa5xBase.size());
        auto* bMid = findChild(*findChild(*findChild(*getStyleSession(bTree.root), "Var1.scn"), "Acc1.pdc"), "Main.mid");
        auto* vMid = findChild(*findChild(*findChild(*getStyleSession(vTree.root), "Var1.scn"), "Acc1.pdc"), "Main.mid");

        auto makeKorgBlock = [](uint8_t fmt, uint8_t b4, uint8_t b5, size_t totalLogicalLen, uint8_t payloadTag) {
            std::vector<uint8_t> body(totalLogicalLen - 1u, 0x00u);
            body[0] = 0x42u;
            body[1] = fmt;
            body[2] = 0x78u;
            body[3] = b4;
            body[4] = b5;
            if (body.size() > 6u) {
                body[5] = payloadTag;
            }
            body.back() = 0xF7u;
            return makeSmfSysexEvent(body);
        };

        std::vector<build::detail::Ev> bHead = build::detail::head(true, 120);
        std::vector<build::detail::Ev> vHead = build::detail::head(true, 120);
        // 22 tick-0 42 7F 78 02 20 blocks in baseline; insert 1 extra at front in variant (23 blocks -> cascade)
        vHead.push_back({0, 1, makeKorgBlock(0x7Fu, 0x02u, 0x20u, 88u, 0x7Eu)});
        for (int idx = 0; idx < 22; ++idx) {
            const std::string blk = makeKorgBlock(0x7Fu, 0x02u, 0x20u, 88u, static_cast<uint8_t>(idx + 1));
            bHead.push_back({0, 2 + idx, blk});
            vHead.push_back({0, 2 + idx, blk});
        }
        // Tick-24 42 7F 78 06 01 modified at logical offset 7 (base F0): 0x40 -> 0x41
        bHead.push_back({24, 1, makeSmfSysexEvent({0x42, 0x7F, 0x78, 0x06, 0x01, 0x00, 0x40, 0xF7})});
        vHead.push_back({24, 1, makeSmfSysexEvent({0x42, 0x7F, 0x78, 0x06, 0x01, 0x00, 0x41, 0xF7})});
        // Add remaining corpus families at distinct ticks to verify header recognition
        vHead.push_back({48, 1, makeKorgBlock(0x7Fu, 0x02u, 0x10u, 88u, 0x11u)});
        vHead.push_back({72, 1, makeKorgBlock(0x7Fu, 0x02u, 0x30u, 85u, 0x22u)});
        vHead.push_back({96, 1, makeKorgBlock(0x3Fu, 0x01u, 0x00u, 10u, 0x33u)});
        vHead.push_back({120, 1, makeKorgBlock(0x3Fu, 0x01u, 0x01u, 10u, 0x44u)});
        // Mismatched-family pairing at tick 144 (P3-1): baseline 42 7F 78 02 10 -> variant 42 7F 78 02 30
        bHead.push_back({144, 1, makeKorgBlock(0x7Fu, 0x02u, 0x10u, 88u, 0x55u)});
        vHead.push_back({144, 1, makeKorgBlock(0x7Fu, 0x02u, 0x30u, 85u, 0x55u)});

        std::vector<build::detail::Ev> cv1Notes = {{0, 1, {char(0x90), char(60), char(100)}}, {384, 0, {char(0x80), char(60), char(64)}}};
        bMid->payload = build::detail::smf(1, {build::detail::track(bHead, 1536), build::detail::track(cv1Notes, 1536)});
        vMid->payload = build::detail::smf(1, {build::detail::track(vHead, 1536), build::detail::track(cv1Notes, 1536)});

        const StgDiffReport r = diffStgBytes(encodeTree(bTree.root), encodeTree(vTree.root));
        bool saw0601 = false, saw0210 = false, saw0230 = false, saw0100 = false, saw0101 = false, sawMismatchPair = false;
        size_t cascade0220Mod = 0;
        size_t cascade0220Add = 0;
        for (const auto& ld : r.midiSysexDiff.leafDiffs) {
            if (ld.leafPath.find("Acc1.pdc::Main.mid") == std::string::npos) {
                continue;
            }
            for (const auto& sd : ld.sysexDeltas) {
                if (sd.absTick == 24 && sd.changeKind == "modified" &&
                    sd.subtypeId == "0x78" &&
                    sd.korgHeader == "42 7F 78 06 01" &&
                    sd.baselineKorgHeader == "42 7F 78 06 01" &&
                    sd.variantKorgHeader == "42 7F 78 06 01" &&
                    sd.changedByteOffsetBase == "F0" &&
                    sd.changedByteOffsets == std::vector<size_t>{7u}) {
                    saw0601 = true;
                }
                if (sd.absTick == 0 && sd.korgHeader == "42 7F 78 02 20" && sd.changedByteOffsetBase == "F0") {
                    if (sd.changeKind == "modified") { ++cascade0220Mod; }
                    if (sd.changeKind == "added") { ++cascade0220Add; }
                }
                if (sd.absTick == 48 && sd.korgHeader == "42 7F 78 02 10" && sd.changeKind == "added") { saw0210 = true; }
                if (sd.absTick == 72 && sd.korgHeader == "42 7F 78 02 30" && sd.changeKind == "added") { saw0230 = true; }
                if (sd.absTick == 96 && sd.korgHeader == "42 3F 78 01 00" && sd.changeKind == "added") { saw0100 = true; }
                if (sd.absTick == 120 && sd.korgHeader == "42 3F 78 01 01" && sd.changeKind == "added") { saw0101 = true; }
                if (sd.absTick == 144 && sd.changeKind == "modified" &&
                    sd.baselineKorgHeader == "42 7F 78 02 10" &&
                    sd.variantKorgHeader == "42 7F 78 02 30" &&
                    sd.korgHeader == "42 7F 78 02 30") {
                    sawMismatchPair = true;
                }
            }
        }
        const std::string json = formatStgDiffJson(r);
        const std::string md = formatStgDiffMarkdown(r);
        CHECK("F2: Korg family korgHeader + baseline/variant headers + subtypeId=0x78 + changedByteOffsetBase=F0 + offset 7 & 22-block cascade",
              saw0601 && saw0210 && saw0230 && saw0100 && saw0101 && sawMismatchPair &&
              cascade0220Mod == 22u && cascade0220Add == 1u &&
              isValidJson(json) &&
              json.find("\"korgHeader\": \"42 7F 78 06 01\"") != std::string::npos &&
              json.find("\"baselineKorgHeader\": \"42 7F 78 02 10\"") != std::string::npos &&
              json.find("\"variantKorgHeader\": \"42 7F 78 02 30\"") != std::string::npos &&
              json.find("\"changedByteOffsetBase\": \"F0\"") != std::string::npos &&
              md.find("`42 7F 78 06 01`") != std::string::npos &&
              md.find("`42 7F 78 02 10 -> 42 7F 78 02 30`") != std::string::npos &&
              md.find("base=F0") != std::string::npos);
    }

    // F8: poly_aftertouch (0xA0), channel_pressure (0xD0), and non-tempo/non-timesig SMF meta events (ZERO raw text!)
    {
        auto bTree = roottree::parse(reinterpret_cast<const uint8_t*>(pa5xBase.data()), pa5xBase.size());
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(pa5xBase.data()), pa5xBase.size());
        auto* vMid = findChild(*findChild(*findChild(*getStyleSession(vTree.root), "Var1.scn"), "Acc1.pdc"), "Main.mid");

        const std::string secretMetaText = "SECRET_PRIVATE_META_NAME_NEVER_LEAK";
        std::vector<build::detail::Ev> h = build::detail::head(true, 120);
        h.push_back({0, 4, makeSmfMetaEvent(0x03u, secretMetaText)});
        h.push_back({0, 5, makeSmfMetaEvent(0x59u, std::string("\x02\x00", 2))}); // Key Signature: D major
        std::vector<build::detail::Ev> n1 = {
            {0, 1, {char(0x90), char(60), char(100)}},
            {120, 1, {char(0xA0), char(60), char(77)}}, // Poly Aftertouch
            {240, 1, {char(0xD0), char(88)}},           // Channel Pressure
            {384, 0, {char(0x80), char(60), char(64)}}
        };
        vMid->payload = build::detail::smf(1, {build::detail::track(h, 1536), build::detail::track(n1, 1536)});

        const StgDiffReport r = diffStgBytes(encodeTree(bTree.root), encodeTree(vTree.root));
        bool sawPolyAt = false, sawChPress = false, sawMeta03 = false, sawMeta59 = false;
        for (const auto& ld : r.midiSysexDiff.leafDiffs) {
            if (ld.leafPath.find("Acc1.pdc::Main.mid") == std::string::npos) {
                continue;
            }
            for (const auto& cd : ld.channelEventDeltas) {
                if (cd.kind == "poly_aftertouch" && cd.changeKind == "added" &&
                    cd.absTick == 120 && cd.data1 == 60 && cd.data2 == 77) {
                    sawPolyAt = true;
                }
                if (cd.kind == "channel_pressure" && cd.changeKind == "added" &&
                    cd.absTick == 240 && cd.data1 == 88 && cd.data2 == 0) {
                    sawChPress = true;
                }
            }
            for (const auto& mdEv : ld.metaEventDeltas) {
                if (mdEv.changeKind == "added" && mdEv.metaType == 0x03u && mdEv.metaTypeHex == "0x03" &&
                    mdEv.payloadLength == secretMetaText.size() && mdEv.payloadSha256Prefix.size() == 16u) {
                    sawMeta03 = true;
                }
                if (mdEv.changeKind == "added" && mdEv.metaType == 0x59u && mdEv.metaTypeHex == "0x59" &&
                    mdEv.payloadLength == 2u && mdEv.payloadSha256Prefix.size() == 16u) {
                    sawMeta59 = true;
                }
            }
        }
        const std::string json = formatStgDiffJson(r);
        const std::string md = formatStgDiffMarkdown(r);
        CHECK("F8: poly_aftertouch (0xA0), channel_pressure (0xD0), and structural meta events (0x03/0x59) with ZERO raw meta text leak",
              sawPolyAt && sawChPress && sawMeta03 && sawMeta59 &&
              isValidJson(json) && isValidUtf8(md) &&
              json.find(secretMetaText) == std::string::npos &&
              md.find(secretMetaText) == std::string::npos &&
              json.find("\"polyAftertouchAdded\": 1") != std::string::npos &&
              json.find("\"channelPressureAdded\": 1") != std::string::npos &&
              json.find("\"metaEventDiffCount\": 2") != std::string::npos);
    }

    std::error_code ec;
    fs::remove_all(workDir, ec);
}

void testSuite16AdversarialBoundsAndPerformance(const std::string& baseBytes) {
    std::printf("\n[Suite 16] Adversarial bounds: R1 dense MIDI leaf cap & R2 40k User-bank O(N) performance\n");
    const fs::path workDir = makeTempWorkDir("adv_bounds");
    const fs::path basePath = workDir / "base.stg";
    CHECK("Bounds setup: write baseline", writeFileBytes(basePath, baseBytes));

    // R1: Dense running-status CC leaf exceeding kMaxChannelEventsPerLeaf fails closed cleanly via MIDI_PARSE_FAILED
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* vMid = findChild(*findChild(*findChild(*getStyleSession(vTree.root), "Var1.scn"), "Drum.pdc"), "Main.mid");

        const size_t eventCount = kMaxChannelEventsPerLeaf + 64u;
        std::string trackPayload;
        trackPayload.reserve(eventCount * 3u + 16u);
        // First CC establishes running status 0xB0
        trackPayload.push_back(static_cast<char>(0x00u));
        trackPayload.push_back(static_cast<char>(0xB0u));
        trackPayload.push_back(static_cast<char>(74));
        trackPayload.push_back(static_cast<char>(64));
        // Remaining events use 3-byte running status (delta=0, cc=74, val)
        for (size_t i = 1; i < eventCount; ++i) {
            trackPayload.push_back(static_cast<char>(0x00u));
            trackPayload.push_back(static_cast<char>(74));
            trackPayload.push_back(static_cast<char>(i & 0x7Fu));
        }
        // End of Track
        trackPayload.push_back(static_cast<char>(0x00u));
        trackPayload.push_back(static_cast<char>(0xFFu));
        trackPayload.push_back(static_cast<char>(0x2Fu));
        trackPayload.push_back(static_cast<char>(0x00u));

        std::string smf;
        smf.reserve(14u + 8u + trackPayload.size());
        smf.append("MThd", 4);
        smf.append("\x00\x00\x00\x06\x00\x00\x00\x01\x01\x80", 10);
        smf.append("MTrk", 4);
        const uint32_t trkLen = static_cast<uint32_t>(trackPayload.size());
        smf.push_back(static_cast<char>((trkLen >> 24) & 0xFFu));
        smf.push_back(static_cast<char>((trkLen >> 16) & 0xFFu));
        smf.push_back(static_cast<char>((trkLen >> 8) & 0xFFu));
        smf.push_back(static_cast<char>(trkLen & 0xFFu));
        smf.append(trackPayload);

        vMid->payload = std::move(smf);
        const std::string denseBytes = encodeTree(vTree.root);

        const StgDiffReport r = diffStgBytes(baseBytes, denseBytes);
        bool sawCapFail = false;
        for (const auto& v : r.hygiene.violations) {
            if (v.side == "variant" && v.category == "MIDI_PARSE_FAILED" &&
                v.detail.find("per-leaf limit") != std::string::npos) {
                sawCapFail = true;
            }
        }
        CHECK("R1: dense CC leaf exceeding kMaxChannelEventsPerLeaf fails closed via MIDI_PARSE_FAILED (zero OOM)",
              !r.hygiene.clean && sawCapFail && isValidJson(formatStgDiffJson(r)));

        const fs::path densePath = workDir / "dense_cc.stg";
        const fs::path denseJson = workDir / "dense_cc.json";
        CHECK("R1: write dense CC .stg", writeFileBytes(densePath, denseBytes));
        std::string out;
        const int rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", densePath.string(),
            "--json-out", denseJson.string(), "--allow-unvalidated"
        }, out);
        CHECK("R1: CLI fails closed (exit 4, 0 outputs) on dense CC leaf even with --allow-unvalidated",
              rc == 4 && !fs::exists(denseJson));
    }

    auto makeFormat0TrackSmf = [](const std::string& trackPayload) {
        std::string smf;
        smf.reserve(14u + 8u + trackPayload.size());
        smf.append("MThd", 4);
        smf.append("\x00\x00\x00\x06\x00\x00\x00\x01\x01\x80", 10);
        smf.append("MTrk", 4);
        const uint32_t trkLen = static_cast<uint32_t>(trackPayload.size());
        smf.push_back(static_cast<char>((trkLen >> 24) & 0xFFu));
        smf.push_back(static_cast<char>((trkLen >> 16) & 0xFFu));
        smf.push_back(static_cast<char>((trkLen >> 8) & 0xFFu));
        smf.push_back(static_cast<char>(trkLen & 0xFFu));
        smf.append(trackPayload);
        return smf;
    };

    // P2-1a: Single-leaf PC flood exceeding kMaxSelectEventsPerLeaf (4096) fails closed via MIDI_PARSE_FAILED
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* vMid = findChild(*findChild(*findChild(*getStyleSession(vTree.root), "Var1.scn"), "Drum.pdc"), "Main.mid");

        const size_t pcCount = kMaxSelectEventsPerLeaf + 64u;
        std::string trk;
        trk.reserve(pcCount * 2u + 16u);
        trk.push_back(static_cast<char>(0x00u));
        trk.push_back(static_cast<char>(0xC0u));
        trk.push_back(static_cast<char>(0));
        for (size_t i = 1; i < pcCount; ++i) {
            trk.push_back(static_cast<char>(0x01u)); // delta = 1 tick, running status 0xC0
            trk.push_back(static_cast<char>(i & 0x7Fu));
        }
        trk.append("\x00\xFF\x2F\x00", 4);
        vMid->payload = makeFormat0TrackSmf(trk);
        const std::string pcFloodBytes = encodeTree(vTree.root);

        const StgDiffReport r = diffStgBytes(baseBytes, pcFloodBytes);
        bool sawSelectCapFail = false;
        for (const auto& v : r.hygiene.violations) {
            if (v.side == "variant" && v.category == "MIDI_PARSE_FAILED" &&
                v.detail.find("select count exceeds per-leaf limit") != std::string::npos) {
                sawSelectCapFail = true;
            }
        }
        CHECK("P2-1a: single-leaf PC flood exceeding kMaxSelectEventsPerLeaf (4096) fails closed via MIDI_PARSE_FAILED",
              !r.hygiene.clean && sawSelectCapFail && isValidJson(formatStgDiffJson(r)));

        const fs::path pcPath = workDir / "pc_flood_single.stg";
        const fs::path pcJson = workDir / "pc_flood_single.json";
        CHECK("P2-1a: write single-leaf PC flood .stg", writeFileBytes(pcPath, pcFloodBytes));
        std::string out;
        const int rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", pcPath.string(),
            "--json-out", pcJson.string(), "--allow-unvalidated"
        }, out);
        CHECK("P2-1a: CLI fails closed (exit 4, 0 outputs) on single-leaf PC flood even with --allow-unvalidated",
              rc == 4 && !fs::exists(pcJson));
    }

    // P2-1b: Multi-leaf channel-event flood (5 leaves x 450,000 events, each under per-leaf 500k cap,
    // aggregate 2.25M > kMaxTotalChannelEventsPerSide = 2M) fails closed via MIDI_PARSE_FAILED with bounded memory
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* var1 = findChild(*getStyleSession(vTree.root), "Var1.scn");

        constexpr size_t kEventsPerLeaf = 450000u;
        static_assert(kEventsPerLeaf < kMaxChannelEventsPerLeaf, "each leaf must stay below per-leaf cap");
        static_assert(kEventsPerLeaf * 5u > kMaxTotalChannelEventsPerSide, "5 leaves must exceed per-side aggregate cap");

        std::string trk;
        trk.reserve(kEventsPerLeaf * 3u + 16u);
        trk.push_back(static_cast<char>(0x00u));
        trk.push_back(static_cast<char>(0xB0u));
        trk.push_back(static_cast<char>(74));
        trk.push_back(static_cast<char>(64));
        for (size_t i = 1; i < kEventsPerLeaf; ++i) {
            trk.push_back(static_cast<char>(0x00u));
            trk.push_back(static_cast<char>(74));
            trk.push_back(static_cast<char>(i & 0x7Fu));
        }
        trk.append("\x00\xFF\x2F\x00", 4);
        const std::string floodLeafSmf = makeFormat0TrackSmf(trk);

        for (int idx = 0; idx < 5; ++idx) {
            var1->children.push_back(build::detail::leaf("Flood" + std::to_string(idx) + ".mid", floodLeafSmf));
        }
        const std::string multiLeafBytes = encodeTree(vTree.root);

        const StgDiffReport r = diffStgBytes(baseBytes, multiLeafBytes);
        bool sawAggregateCapFail = false;
        for (const auto& v : r.hygiene.violations) {
            if (v.side == "variant" && v.category == "MIDI_PARSE_FAILED" &&
                v.detail.find("aggregate SMF channel event count exceeds per-side limit") != std::string::npos) {
                sawAggregateCapFail = true;
            }
        }
        CHECK("P2-1b: multi-leaf flood exceeding kMaxTotalChannelEventsPerSide fails closed via MIDI_PARSE_FAILED",
              !r.hygiene.clean && sawAggregateCapFail && isValidJson(formatStgDiffJson(r)));

        const fs::path multiPath = workDir / "multi_leaf_flood.stg";
        const fs::path multiJson = workDir / "multi_leaf_flood.json";
        CHECK("P2-1b: write multi-leaf flood .stg", writeFileBytes(multiPath, multiLeafBytes));
        std::string out;
        const int rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", multiPath.string(),
            "--json-out", multiJson.string(), "--allow-unvalidated"
        }, out);
        CHECK("P2-1b: CLI fails closed (exit 4, 0 outputs) on multi-leaf aggregate flood even with --allow-unvalidated",
              rc == 4 && !fs::exists(multiJson));
    }

    // P2-1c: resourceRefDiff.deltas capped at kMaxResourceRefDeltas (4096) with exact totalDeltaCount & deltasTruncated
    {
        auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
        auto* var1 = findChild(*getStyleSession(vTree.root), "Var1.scn");

        constexpr size_t kPcsPerLeaf = 2500u; // < kMaxSelectEventsPerLeaf (4096); 2 leaves = 5000 > kMaxResourceRefDeltas
        std::string trk;
        trk.reserve(kPcsPerLeaf * 2u + 32u);
        // Factory bank MSB=120 LSB=0 (hygiene CLEAN)
        trk.push_back(static_cast<char>(0x00u));
        trk.push_back(static_cast<char>(0xB0u));
        trk.push_back(static_cast<char>(0));
        trk.push_back(static_cast<char>(120));
        trk.push_back(static_cast<char>(0x00u));
        trk.push_back(static_cast<char>(32));
        trk.push_back(static_cast<char>(0));
        trk.push_back(static_cast<char>(0x00u));
        trk.push_back(static_cast<char>(0xC0u));
        trk.push_back(static_cast<char>(0));
        for (size_t i = 1; i < kPcsPerLeaf; ++i) {
            trk.push_back(static_cast<char>(0x01u));
            trk.push_back(static_cast<char>(i & 0x7Fu));
        }
        trk.append("\x00\xFF\x2F\x00", 4);
        const std::string factoryPcLeaf = makeFormat0TrackSmf(trk);
        var1->children.push_back(build::detail::leaf("FactorySel0.mid", factoryPcLeaf));
        var1->children.push_back(build::detail::leaf("FactorySel1.mid", factoryPcLeaf));

        const StgDiffReport r = diffStgBytes(baseBytes, encodeTree(vTree.root));
        const std::string json = formatStgDiffJson(r);
        const std::string md = formatStgDiffMarkdown(r);
        CHECK("P2-1c: resourceRefDiff.deltas capped at kMaxResourceRefDeltas (4096) with exact totalDeltaCount & truncation flag",
              r.hygiene.clean &&
              r.resourceRefDiff.deltas.size() == kMaxResourceRefDeltas &&
              r.resourceRefDiff.deltasTruncated &&
              r.resourceRefDiff.totalDeltaCount == 2u * kPcsPerLeaf &&
              r.summary.resourceRefDiffCount == 2u * kPcsPerLeaf &&
              isValidJson(json) &&
              json.find("\"totalDeltaCount\": 5000") != std::string::npos &&
              json.find("\"deltasTruncated\": true") != std::string::npos &&
              md.find("resource-reference deltas truncated") != std::string::npos);
    }

    // R2: O(N) User-bank deduplication verified at 10k vs 40k events (sub-quadratic scaling + capped 256 details)
    {
        auto buildUbFlood = [&](size_t count) {
            auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(baseBytes.data()), baseBytes.size());
            auto* vMid = findChild(*findChild(*findChild(*getStyleSession(vTree.root), "Var1.scn"), "Drum.pdc"), "Main.mid");

            std::string trackPayload;
            trackPayload.reserve(count * 3u + 32u);
            // Tick 0: CC0 = 121 (User-bank MSB)
            trackPayload.push_back(static_cast<char>(0x00u));
            trackPayload.push_back(static_cast<char>(0xB0u));
            trackPayload.push_back(static_cast<char>(0));
            trackPayload.push_back(static_cast<char>(121));
            // Unique ticks of CC32 = 64 (User-bank LSB, running status 0xB0)
            for (size_t i = 0; i < count; ++i) {
                trackPayload.push_back(static_cast<char>(0x01u)); // delta = 1 tick -> unique tick per event
                trackPayload.push_back(static_cast<char>(32));
                trackPayload.push_back(static_cast<char>(64));
            }
            trackPayload.append("\x00\xFF\x2F\x00", 4);
            vMid->payload = makeFormat0TrackSmf(trackPayload);
            return encodeTree(vTree.root);
        };

        const std::string ubFlood10k = buildUbFlood(10000u);
        const auto t10a = std::chrono::steady_clock::now();
        const StgDiffReport r10 = diffStgBytes(baseBytes, ubFlood10k);
        const auto t10b = std::chrono::steady_clock::now();
        const auto ms10k = std::chrono::duration_cast<std::chrono::milliseconds>(t10b - t10a).count();

        constexpr size_t kUbEvents = 40000u;
        const std::string ubFloodBytes = buildUbFlood(kUbEvents);
        const auto t0 = std::chrono::steady_clock::now();
        const StgDiffReport r = diffStgBytes(baseBytes, ubFloodBytes);
        const auto t1 = std::chrono::steady_clock::now();
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
        std::printf("  INFO: R2 User-bank O(N): 10k=%lld ms, 40k=%lld ms (totalViolations=%zu, stored=%zu)\n",
                    static_cast<long long>(ms10k), static_cast<long long>(elapsedMs),
                    r.hygiene.totalViolationCount, r.hygiene.violations.size());

        const std::string json = formatStgDiffJson(r);
        // Sub-quadratic check: 4x events must stay well below quadratic 16x scaling (<= max(10x, 500ms))
        // and under a generous 5000 ms ceiling (6x faster than prior 29.75s hang, sanitizer-safe).
        const bool subQuadratic = (elapsedMs < 5000) && (elapsedMs <= std::max<long long>(ms10k * 10, 500));
        CHECK("R2: 40,000 User-bank events scale O(N) (< 5000 ms, sub-quadratic vs 10k) with capped details (256) & exact total count",
              !r10.hygiene.clean && r10.hygiene.totalViolationCount == 10000u &&
              !r.hygiene.clean &&
              subQuadratic &&
              r.hygiene.violations.size() == kMaxHygieneViolationsStored &&
              r.hygiene.violationsTruncated &&
              r.hygiene.totalViolationCount == kUbEvents &&
              isValidJson(json) &&
              json.find("\"totalViolationCount\": 40000") != std::string::npos &&
              json.find("\"violationsTruncated\": true") != std::string::npos &&
              json.find("\"hygieneViolationCount\": 40000") != std::string::npos);

        const fs::path ubPath = workDir / "ub_flood_40k.stg";
        const fs::path ubJson = workDir / "ub_flood_40k.json";
        CHECK("R2: write 40k User-bank .stg", writeFileBytes(ubPath, ubFloodBytes));
        std::string out;
        const auto c0 = std::chrono::steady_clock::now();
        const int rc = runSubprocess({
            STG_DIFF_BIN, "--baseline", basePath.string(), "--variant", ubPath.string(),
            "--json-out", ubJson.string(), "--allow-unvalidated"
        }, out);
        const auto c1 = std::chrono::steady_clock::now();
        const auto cliMs = std::chrono::duration_cast<std::chrono::milliseconds>(c1 - c0).count();
        CHECK("R2: CLI fails closed (exit 4, 0 outputs) on 40k User-bank flood (< 5000 ms) with bounded stderr",
              rc == 4 && !fs::exists(ubJson) && cliMs < 5000 &&
              out.find("additional violation(s) omitted") != std::string::npos &&
              out.size() < 128u * 1024u);
    }

    std::error_code ec;
    fs::remove_all(workDir, ec);
}

void testSuite17BackwardsCompatibilitySchemaV1() {
    std::printf("\n[Suite 17] Backwards-compatibility check for run_nf12a_ingest.py schema /1 keys\n");
    const std::string pa5xBase = buildRealPa5xStructureSyntheticStgBytes();
    auto vTree = roottree::parse(reinterpret_cast<const uint8_t*>(pa5xBase.data()), pa5xBase.size());
    auto* accDesc = findChild(*findChild(*findChild(*getStyleSession(vTree.root), "Var1.scn"), "Acc1.pdc"), "ClipDescription.xml");
    const size_t pos = accDesc->payload.find("<NTT value=\"1\" />");
    if (pos != std::string::npos) {
        accDesc->payload.replace(pos, 17, "<NTT value=\"2\" />");
    }
    const StgDiffReport r = diffStgBytes(pa5xBase, encodeTree(vTree.root));
    const std::string json = formatStgDiffJson(r);

    const std::vector<std::string> requiredKeys = {
        "\"schemaVersion\": \"aiarranger-nf12a-stg-diff/1\"",
        "\"evidence_value_encoding\": \"bijective-percent-v1\"",
        "\"confirmedObservations\"",
        "\"summary\"",
        "\"rootTreeDiffCount\"",
        "\"xmlDiffCount\"",
        "\"opaqueBinaryDiffCount\"",
        "\"parameterDiffCount\"",
        "\"elementDiffCount\"",
        "\"cvDiffCount\"",
        "\"timingDiffCount\"",
        "\"resourceRefDiffCount\"",
        "\"midiEventDiffCount\"",
        "\"sysexDiffCount\"",
        "\"totalDiffCount\"",
        "\"hygieneClean\"",
        "\"hygieneViolationCount\"",
        "\"hygiene\"",
        "\"clean\"",
        "\"violations\"",
        "\"validationAndRoundTrip\"",
        "\"roundTripByteExact\"",
        "\"validateStgOk\"",
        "\"rootTreeDiff\"",
        "\"xmlDiff\"",
        "\"changes\"",
        "\"opaqueBinaryDiffs\"",
        "\"parameterDiff\"",
        "\"leafPath\"",
        "\"elementPath\"",
        "\"paramName\"",
        "\"changeKind\"",
        "\"baselineValue\"",
        "\"variantValue\"",
        "\"elementDiff\"",
        "\"changedElementCount\"",
        "\"extraScenes\"",
        "\"cvDiff\"",
        "\"timingDiff\"",
        "\"leafDiffs\"",
        "\"resourceRefDiff\"",
        "\"midiSysexDiff\"",
        "\"totalSysexDeltas\"",
        "\"totalChannelEventDeltas\""
    };
    bool allPresent = isValidJson(json);
    for (const auto& k : requiredKeys) {
        if (json.find(k) == std::string::npos) {
            std::fprintf(stderr, "    missing schema/1 key: %s\n", k.c_str());
            allPresent = false;
        }
    }
    CHECK("Schema /1 compatibility: all keys consumed by run_nf12a_ingest.py remain present & valid", allPresent);
}

} // namespace

int main() {
    std::printf("=== NF-12A Controlled .stg Differential Analyzer Test Suite ===\n");
    const std::string baseBytes = buildValidSyntheticStgBytes();
    CHECK("built valid synthetic baseline .stg", !baseBytes.empty() && validateStgBytes(baseBytes).ok());
    if (baseBytes.empty()) {
        return 1;
    }

    testSuite1IdenticalPair(baseBytes);
    testSuite2XmlAndParamsDiff(baseBytes);
    testSuite3CvElementAndRootTreeDiff(baseBytes);
    testSuite4MidiSysexAndTimingDiff(baseBytes);
    testSuite5FactoryResourceRefDiff(baseBytes);
    testSuite6HygieneFailClosed(baseBytes);
    testSuite7DeterminismLocalePathLeakAndCliSafety(baseBytes);
    testSuite8ReviewP1Regressions(baseBytes);
    testSuite9Round2ReviewRegressions(baseBytes);
    testSuite10Round3ReviewRegressions(baseBytes);
    testSuite11Round4ReviewRegressions(baseBytes);
    testSuite12Round5ReviewRegressions(baseBytes);
    testSuite13Round6ReviewRegressions(baseBytes);
    testSuite14Round7ReviewRegressions(baseBytes);
    testSuite15RealPa5xStructureAndFeatures();
    testSuite16AdversarialBoundsAndPerformance(baseBytes);
    testSuite17BackwardsCompatibilitySchemaV1();

    std::printf("\n=== Summary: %d passed, %d failed ===\n", g_passes, g_failures);
    return g_failures == 0 ? 0 : 1;
}
