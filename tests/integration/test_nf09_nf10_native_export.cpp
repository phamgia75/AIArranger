// Missions NF-09 + NF-10 Integration & Adversarial Fail-Closed Tests:
//   - NF-09: Unified REFERENCE_TRANSLATOR_V1 -> CanonicalStyle -> NF-06 Resource Resolver ->
//            Structural/Template .stg -> NF-07 Validator round-trip, manifest determinism,
//            User-bank / cross-contamination / invalid GM2 drum kit rejection, direct KorgStyle parity.
//   - NF-10 CLI: Real `aiarranger-convert` subprocess tests for --format stg / --native-stg,
//                <OriginalStem>.stg naming, --stg-template opaque preservation, opt-in sidecars,
//                anti-disguise .stg guard, and fail-closed zero-file-on-error guarantees.
//   - Slice 3 CLI: native .stg --batch-dir parity with the controller, fail-closed unused flags,
//                  and REJECTED / NOT_PUBLISHED status on rejected attempts.
//   - NF-10 GUI Controller: StyleConverterController NativePa5xStg structural + template export,
//                           single-file default, opt-in sidecars, honest epistemic/blocker reporting,
//                           anti-disguise MIDI->.stg guard, and fail-closed zero-file-on-error.
//
// Strictly clean-room: synthetic in-repo fixtures only, zero private names/bytes, zero hardcoded local paths.

#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/sff1_route.h"
#include "importers/sff1/sff1_mapper.h"
#include "importers/sff1/sff1_reader.h"
#include "media/panative/canonical_style.h"
#include "media/panative/ccr_canonical_stg_bridge.h"
#include "media/panative/kst_builders.h"
#include "media/panative/root_tree.h"
#include "media/panative/stg_resource_resolver.h"
#include "media/panative/stg_validator.h"
#include "ui/studio/style_converter_controller.h"

#include <fcntl.h>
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
#include <mutex>
#include <set>
#include <string>
#include <thread>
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

fs::path fixturePath(const char* name) {
    return fs::path(REPO_DIR) / "fixtures" / "synthetic" / name;
}

fs::path makeTempWorkDir(const char* tag) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path d = fs::temp_directory_path() /
                       (std::string("aiarr_nf09_nf10_") + tag + "_" +
                        std::to_string(static_cast<long>(::getpid())) + "_" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d, ec);
    return d;
}

size_t countDirEntries(const fs::path& dir) {
    size_t count = 0;
    std::error_code ec;
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) return 0;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        ++count;
    }
    return count;
}

size_t countTempOrBackupFiles(const fs::path& dir) {
    size_t count = 0;
    std::error_code ec;
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) return 0;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.find(".tmp.") != std::string::npos || name.find(".bak.") != std::string::npos) {
            ++count;
        }
    }
    return count;
}

std::string slurpString(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

bool writeStringFile(const fs::path& p, const std::string& data) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    if (!data.empty()) f.write(data.data(), static_cast<std::streamsize>(data.size()));
    f.close();
    return static_cast<bool>(f);
}

struct CliRunResult {
    int exitCode = -1;
    std::string stdoutText;
    std::string stderrText;
};

CliRunResult runConvertCli(const std::vector<std::string>& args, const fs::path& captureDir) {
    CliRunResult res;
    const fs::path outLog = captureDir / "cli_stdout.txt";
    const fs::path errLog = captureDir / "cli_stderr.txt";

    std::vector<std::string> argvStorage;
    argvStorage.reserve(args.size() + 1u);
    argvStorage.emplace_back(CONVERT_BIN);
    for (const auto& a : args) argvStorage.push_back(a);

    std::vector<char*> argvPtrs;
    argvPtrs.reserve(argvStorage.size() + 1u);
    for (auto& s : argvStorage) argvPtrs.push_back(s.data());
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

roottree::Node* findChild(roottree::Node& n, const std::string& name) {
    for (auto& c : n.children) {
        if (c.name == name) return &c;
    }
    return nullptr;
}

roottree::Node* findStyleSession(roottree::Node& root) {
    auto* mainSsn = findChild(root, "Main.ssn");
    if (!mainSsn) return nullptr;
    auto* songScn = findChild(*mainSsn, "SongStyle1.scn");
    if (!songScn) return nullptr;
    for (auto& c : songScn->children) {
        if (c.kind == roottree::Node::Branch && c.name.size() > 4 &&
            c.name.compare(c.name.size() - 4, 4, ".stc") == 0) {
            return findChild(c, "Main.ssn");
        }
    }
    return nullptr;
}

bool injectLeafInVar1Bass(const std::string& baseStg,
                          const std::string& leafName,
                          const std::string& leafPayload,
                          std::string& outStg) {
    auto tree = roottree::parse(reinterpret_cast<const uint8_t*>(baseStg.data()), baseStg.size());
    if (!tree.ok) return false;
    auto* session = findStyleSession(tree.root);
    if (!session) return false;
    auto* var1 = findChild(*session, "Var1.scn");
    if (!var1) return false;
    auto* bass = findChild(*var1, "Bass.pdc");
    if (!bass) return false;
    bass->children.push_back(build::detail::leaf(leafName, leafPayload));
    std::string err;
    return roottree::write(tree.root, outStg, err);
}

bool readLeafInVar1Bass(const std::string& stgBytes,
                        const std::string& leafName,
                        std::string& payloadOut) {
    auto tree = roottree::parse(reinterpret_cast<const uint8_t*>(stgBytes.data()), stgBytes.size());
    if (!tree.ok) return false;
    auto* session = findStyleSession(tree.root);
    if (!session) return false;
    auto* var1 = findChild(*session, "Var1.scn");
    if (!var1) return false;
    auto* bass = findChild(*var1, "Bass.pdc");
    if (!bass) return false;
    auto* leaf = findChild(*bass, leafName);
    if (!leaf || leaf->kind != roottree::Node::Leaf) return false;
    payloadOut = leaf->payload;
    return true;
}

bool addCompatibleChordTableInVar1Bass(const std::string& baseStg,
                                       std::string& outStg,
                                       std::string& expectedClipXmlOut) {
    auto tree = roottree::parse(reinterpret_cast<const uint8_t*>(baseStg.data()), baseStg.size());
    if (!tree.ok) return false;
    auto* session = findStyleSession(tree.root);
    if (!session) return false;
    auto* var1 = findChild(*session, "Var1.scn");
    if (!var1) return false;
    auto* bass = findChild(*var1, "Bass.pdc");
    if (!bass) return false;
    auto* clipDesc = findChild(*bass, "ClipDescription.xml");
    if (!clipDesc || clipDesc->kind != roottree::Node::Leaf) return false;
    if (clipDesc->payload.find("<CHORD_TABLE>") == std::string::npos) return false;
    const auto pos = clipDesc->payload.find("</PARAMS>");
    if (pos == std::string::npos) return false;
    clipDesc->payload.insert(pos, "    <Pitch transposition=\"0\" />\n  ");
    expectedClipXmlOut = clipDesc->payload;
    std::string err;
    return roottree::write(tree.root, outStg, err);
}

bool readVar1BassClipXml(const std::string& stgBytes, std::string& payloadOut) {
    return readLeafInVar1Bass(stgBytes, "ClipDescription.xml", payloadOut);
}

KorgStyle makeSyntheticKorgStyle(uint8_t bassMsb, uint8_t bassLsb, uint8_t bassPc,
                                 uint8_t drumMsb, uint8_t drumLsb, uint8_t drumPc) {
    KorgStyle s;
    s.ppqn = 384;
    s.mpqn = 500000;
    Element v1;
    v1.marker = "v1cv1";
    v1.num = 4;
    v1.den = 4;
    v1.length = 1536;
    v1.events.push_back({0, static_cast<uint8_t>(0xB0u | kBassCh), 0, bassMsb});
    v1.events.push_back({0, static_cast<uint8_t>(0xB0u | kBassCh), 32, bassLsb});
    v1.events.push_back({0, static_cast<uint8_t>(0xC0u | kBassCh), bassPc, 0});
    v1.events.push_back({0, static_cast<uint8_t>(0x90u | kBassCh), 36, 100});
    v1.events.push_back({384, static_cast<uint8_t>(0x80u | kBassCh), 36, 0});

    v1.events.push_back({0, static_cast<uint8_t>(0xB0u | kDrumCh), 0, drumMsb});
    v1.events.push_back({0, static_cast<uint8_t>(0xB0u | kDrumCh), 32, drumLsb});
    v1.events.push_back({0, static_cast<uint8_t>(0xC0u | kDrumCh), drumPc, 0});
    v1.events.push_back({0, static_cast<uint8_t>(0x90u | kDrumCh), 36, 110});
    v1.events.push_back({192, static_cast<uint8_t>(0x80u | kDrumCh), 36, 0});

    std::stable_sort(v1.events.begin(), v1.events.end(),
                     [](const Event& a, const Event& b) { return a.tick < b.tick; });
    s.elements.push_back(std::move(v1));
    return s;
}

void testNf09UnifiedResolverAndBridge() {
    std::printf("\n[NF-09] Unified NF-06 Resource Resolver + CCR-06 Canonical STG Bridge\n");

    // 1. E2E REFERENCE_TRANSLATOR_V1 -> CanonicalStyle -> NF-06 -> Structural + Template .stg -> NF-07 Validator
    const fs::path styPath = fixturePath("SYNTH_FULL_SFF2.sty");
    importers::sff1::Sff1Reader reader;
    const auto parsed = reader.parseFile(styPath.string());
    CHECK("NF-09: SYNTH_FULL_SFF2.sty parses cleanly", parsed.success);

    importers::sff1::Sff1ToUasfMapper mapper;
    const auto uasfRes = mapper.map(parsed);
    CHECK("NF-09: SYNTH_FULL_SFF2.sty -> UASF succeeds", uasfRes.success);

    MapOptions opt = MapOptions::referenceTranslatorV1();
    opt.route = routeFromCasm(parsed);
    opt.section_tempos = sectionTemposFromSff1(parsed);
    const auto mapped = mapToKorg(uasfRes.style, opt);
    CHECK("NF-09: mapToKorg(referenceTranslatorV1()) succeeds", mapped.ok);

    const NativeStgExportResult res1 = exportKorgStyleToNativeStg(mapped.style, mapped.report);
    CHECK("NF-09: structural exportKorgStyleToNativeStg succeeds", res1.ok());
    CHECK("NF-09: validateStgBytes passes on emitted structural .stg", validateStgBytes(res1.stgBytes).ok());
    CHECK("NF-09: resourceManifest populated and canEmitNativeStg==true",
          res1.resourceManifest.canEmitNativeStg &&
              res1.resourceManifest.totalActiveTracks > 0 &&
              res1.resourceManifest.blockedUserBankCount == 0 &&
              res1.resourceManifest.invalidCount == 0 &&
              (res1.resourceManifest.factoryCatalogCount + res1.resourceManifest.gm2FallbackCount) ==
                  res1.resourceManifest.totalActiveTracks);
    CHECK("NF-09: resourceManifestJson and resourceManifestText are non-empty and match NF-06 formatters",
          !res1.resourceManifestJson.empty() &&
              res1.resourceManifestJson == formatManifestJson(res1.resourceManifest) &&
              res1.resourceManifestText == formatManifestText(res1.resourceManifest) &&
              res1.resourceManifestJson.find("NATIVE_SOUND_WRITE_HOLD=ACTIVE") != std::string::npos);

    // Determinism under non-classic global locale (e.g., thousands grouping)
    const std::locale origLoc = std::locale();
    std::locale::global(std::locale(origLoc, new GroupingPunct));
    const NativeStgExportResult resLocale = exportKorgStyleToNativeStg(mapped.style, mapped.report);
    std::locale::global(origLoc);
    CHECK("NF-09: exact byte determinism for stgBytes, resourceManifestJson, and resourceManifestText across locales",
          resLocale.ok() &&
              resLocale.stgBytes == res1.stgBytes &&
              resLocale.resourceManifestJson == res1.resourceManifestJson &&
              resLocale.resourceManifestText == res1.resourceManifestText);

    // Template patcher mode preserving NF-12A verified-compatible XML metadata (uniform CV1 CHORD_TABLE)
    std::string tplBytes;
    std::string expectedBassClipXml;
    CHECK("NF-09: construct NF-12A compatible minimal synthetic .stg template",
          addCompatibleChordTableInVar1Bass(res1.stgBytes, tplBytes, expectedBassClipXml));
    NativeStgBridgeOptions tplOpts;
    tplOpts.templateBytes = tplBytes;
    const NativeStgExportResult resTpl = exportKorgStyleToNativeStg(mapped.style, mapped.report, tplOpts);
    std::string preservedPayload;
    CHECK("NF-09: template patcher succeeds, validates, surfaces compatibility report, and preserves XML byte-for-byte",
          resTpl.ok() &&
              validateStgBytes(resTpl.stgBytes).ok() &&
              resTpl.templateCompatibility.audited &&
              resTpl.templateCompatibility.compatible &&
              resTpl.resourceManifestJson.find("\"templateCompatibility\":{\"audited\":true,\"compatible\":true") !=
                  std::string::npos &&
              readVar1BassClipXml(resTpl.stgBytes, preservedPayload) &&
              preservedPayload == expectedBassClipXml);

    // 2. Direct KorgStyle -> .stg parity check (active element count, track count, note count, exact bank/PC)
    {
        const KorgStyle direct = makeSyntheticKorgStyle(121, 0, 33, 120, 0, 0);
        const NativeStgExportResult directRes = exportKorgStyleToNativeStg(direct, MapReport{});
        CHECK("NF-09: direct KorgStyle parity (1 active element, 2 tracks, 2 notes, valid .stg)",
              directRes.ok() &&
                  validateStgBytes(directRes.stgBytes).ok() &&
                  directRes.summary.activeElementCount == 1 &&
                  directRes.summary.activeTrackCount == 2 &&
                  directRes.summary.totalNoteCount == 2 &&
                  directRes.resourceManifest.totalActiveTracks == 2 &&
                  directRes.resourceManifest.canEmitNativeStg);
    }

    // 3. GM2 Fallback Normalization: non-catalog melodic bank MSB=0, LSB=5, PC=99 normalized to {121, 0, 99}
    {
        const KorgStyle fallbackStyle = makeSyntheticKorgStyle(0, 5, 99, 0, 0, 8);
        const NativeStgExportResult fbRes = exportKorgStyleToNativeStg(fallbackStyle, MapReport{});
        CHECK("NF-09: valid non-catalog melodic/drum GM2 triples normalize via applyResolvedFactorySounds and succeed",
              fbRes.ok() &&
                  validateStgBytes(fbRes.stgBytes).ok() &&
                  fbRes.resourceManifest.gm2FallbackCount == 2 &&
                  fbRes.resourceManifest.blockedUserBankCount == 0 &&
                  fbRes.resourceManifest.invalidCount == 0);
        if (fbRes.ok()) {
            const auto& tracks = fbRes.canonicalStyle.elements[3].cvs[0].tracks;
            CHECK("NF-09: normalized canonicalStyle reflects {121,0,99} Bass and {120,0,8} Drum",
                  tracks.size() == 2 &&
                      tracks[0].sound.bankMsb == 121 && tracks[0].sound.bankLsb == 0 && tracks[0].sound.program == 99 &&
                      tracks[1].sound.bankMsb == 120 && tracks[1].sound.bankLsb == 0 && tracks[1].sound.program == 8);
        }
    }

    // 3. Adversarial fail-closed: User bank (MSB 121 LSB 64 / MSB 120 LSB 75 / isUserBank=true)
    {
        const KorgStyle userMel = makeSyntheticKorgStyle(121, 64, 33, 120, 0, 0);
        const auto r1 = exportKorgStyleToNativeStg(userMel, MapReport{});
        CHECK("NF-09: User-bank melodic MSB 121 LSB 64 rejected fail-closed with empty stgBytes",
              !r1.ok() && r1.error == BridgeError::UserBankRejected && r1.stgBytes.empty());

        const KorgStyle userDrum = makeSyntheticKorgStyle(121, 0, 33, 120, 75, 0);
        const auto r2 = exportKorgStyleToNativeStg(userDrum, MapReport{});
        CHECK("NF-09: User-bank drum MSB 120 LSB 75 rejected fail-closed with empty stgBytes",
              !r2.ok() && r2.error == BridgeError::UserBankRejected && r2.stgBytes.empty());

        auto canonValid = buildCanonicalStyleFromKorgStyle(makeSyntheticKorgStyle(121, 0, 33, 120, 0, 0), MapReport{});
        CHECK("NF-09: baseline CanonicalStyle builds for isUserBank test", canonValid.ok());
        canonValid.canonicalStyle.elements[3].cvs[0].tracks[0].sound.isUserBank = true;
        const auto r3 = exportCanonicalStyleToNativeStg(canonValid.canonicalStyle);
        CHECK("NF-09: isUserBank=true rejected fail-closed with empty stgBytes and manifest blockedUserBankCount==1",
              !r3.ok() && r3.error == BridgeError::UserBankRejected && r3.stgBytes.empty() &&
                  !r3.resourceManifest.canEmitNativeStg && r3.resourceManifest.blockedUserBankCount == 1);
    }

    // 4. Adversarial fail-closed: Drum/Melodic cross-contamination
    {
        const KorgStyle badDrumMsb = makeSyntheticKorgStyle(121, 0, 33, 121, 0, 0);
        const auto r1 = exportKorgStyleToNativeStg(badDrumMsb, MapReport{});
        CHECK("NF-09: Drum track with melodic MSB 121 rejected fail-closed with empty stgBytes",
              !r1.ok() && r1.error == BridgeError::BankRoleCrossContamination && r1.stgBytes.empty());

        const KorgStyle badMelMsb = makeSyntheticKorgStyle(120, 0, 33, 120, 0, 0);
        const auto r2 = exportKorgStyleToNativeStg(badMelMsb, MapReport{});
        CHECK("NF-09: Melodic track with drum MSB 120 rejected fail-closed with empty stgBytes",
              !r2.ok() && r2.error == BridgeError::BankRoleCrossContamination && r2.stgBytes.empty());
    }

    // 5. Adversarial fail-closed: Invalid GM2 drum kit (e.g., MSB 120 LSB 0 PC 4 / PC 99)
    for (uint8_t badKitPc : {uint8_t{4}, uint8_t{99}, uint8_t{127}}) {
        const KorgStyle badKit = makeSyntheticKorgStyle(121, 0, 33, 120, 0, badKitPc);
        const auto r = exportKorgStyleToNativeStg(badKit, MapReport{});
        CHECK(("NF-09: invalid GM2 drum kit PC=" + std::to_string(badKitPc) + " rejected fail-closed with empty stgBytes").c_str(),
              !r.ok() &&
                  r.error == BridgeError::UnresolvedSoundSelection &&
                  r.stgBytes.empty() &&
                  !r.resourceManifest.canEmitNativeStg &&
                  r.resourceManifest.invalidCount >= 1);
    }
}

void testNf10CliNativeStgExport() {
    std::printf("\n[NF-10 CLI] aiarranger-convert Native Pa5X .stg Subprocess Integration Tests\n");

    const fs::path work = makeTempWorkDir("cli");
    const fs::path inDir = work / "in";
    const fs::path logDir = work / "logs";
    fs::create_directories(inDir);
    fs::create_directories(logDir);

    // Copy clean-room synthetic fixture with dotted multi-extension stem matching spec example:
    // OrchRockBallad.S547.STY -> OrchRockBallad.S547.stg
    const fs::path styNamed = inDir / "OrchRockBallad.S547.STY";
    fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), styNamed);

    // 1. --format stg: single-file <OriginalStem>.stg, zero sidecars by default, validates cleanly
    const fs::path outDefault = work / "out_default";
    const auto r1 = runConvertCli({styNamed.string(), "--format", "stg", "--dest", outDefault.string()}, logDir);
    const fs::path expectedStg = outDefault / "OrchRockBallad.S547.stg";
    const std::string stgBytes = slurpString(expectedStg);
    CHECK("NF-10 CLI: --format stg exits 0 and creates exact <OriginalStem>.stg with zero sidecars",
          r1.exitCode == 0 &&
              fs::is_regular_file(expectedStg) &&
              countDirEntries(outDefault) == 1 &&
              !stgBytes.empty() &&
              validateStgBytes(stgBytes).ok());
    CHECK("NF-10 CLI: stdout stamps honest epistemic status, HOLD, and unresolved blockers",
          r1.stdoutText.find("STRUCTURALLY VALID - NOT VERIFIED ON A PA5X") != std::string::npos &&
              r1.stdoutText.find("hardwareVerified=false") != std::string::npos &&
              r1.stdoutText.find("NATIVE_SOUND_WRITE_HOLD=ACTIVE") != std::string::npos &&
              r1.stdoutText.find("CHORD_TABLE") != std::string::npos &&
              r1.stdoutText.find("CV2..CV6") != std::string::npos &&
              r1.stdoutText.find("NTT/Wrap/BassInv/GuitarMode") != std::string::npos);

    // 2. --native-stg convenience alias produces identical validated .stg
    const fs::path outAlias = work / "out_alias";
    const auto rAlias = runConvertCli({styNamed.string(), "--native-stg", "--dest", outAlias.string()}, logDir);
    const std::string aliasBytes = slurpString(outAlias / "OrchRockBallad.S547.stg");
    CHECK("NF-10 CLI: --native-stg alias matches --format stg byte-for-byte with single file output",
          rAlias.exitCode == 0 && countDirEntries(outAlias) == 1 && aliasBytes == stgBytes);

    // 3. --format stg --stg-template <tpl.stg>: NF-12A compatible template XML preserved + passes validateStgBytes()
    const fs::path tplPath = work / "template_valid.stg";
    std::string tplCompatible;
    std::string expectedCliClipXml;
    CHECK("NF-10 CLI: construct NF-12A compatible .stg template",
          addCompatibleChordTableInVar1Bass(stgBytes, tplCompatible, expectedCliClipXml) &&
              writeStringFile(tplPath, tplCompatible));

    const fs::path outTpl = work / "out_tpl";
    const auto rTpl = runConvertCli(
        {styNamed.string(), "--format", "stg", "--stg-template", tplPath.string(), "--dest", outTpl.string()},
        logDir);
    const std::string patchedBytes = slurpString(outTpl / "OrchRockBallad.S547.stg");
    std::string preservedCliClipXml;
    CHECK("NF-10 CLI: --format stg --stg-template preserves verified XML and passes validateStgBytes",
          rTpl.exitCode == 0 &&
              countDirEntries(outTpl) == 1 &&
              validateStgBytes(patchedBytes).ok() &&
              rTpl.stdoutText.find("TemplateCompatibility: COMPATIBLE") != std::string::npos &&
              readVar1BassClipXml(patchedBytes, preservedCliClipXml) &&
              preservedCliClipXml == expectedCliClipXml);

    // 4. --format stg --diagnostic-midi --emit-resource-manifest: opt-in sidecars emitted cleanly
    const fs::path outSidecars = work / "out_sidecars";
    const auto rSide = runConvertCli(
        {styNamed.string(), "--format", "stg", "--dest", outSidecars.string(),
         "--diagnostic-midi", "--emit-resource-manifest"},
        logDir);
    const fs::path sideStg = outSidecars / "OrchRockBallad.S547.stg";
    const fs::path sideMid = outSidecars / "OrchRockBallad.S547.diagnostic.mid";
    const fs::path sideMan = outSidecars / "OrchRockBallad.S547.resource_manifest.json";
    const std::string sideMidBytes = slurpString(sideMid);
    const std::string sideManJson = slurpString(sideMan);
    CHECK("NF-10 CLI: opt-in --diagnostic-midi --emit-resource-manifest writes valid .stg + .diagnostic.mid + .resource_manifest.json",
          rSide.exitCode == 0 &&
              countDirEntries(outSidecars) == 3 &&
              validateStgBytes(slurpString(sideStg)).ok() &&
              sideMidBytes.size() >= 4 && std::memcmp(sideMidBytes.data(), "MThd", 4) == 0 &&
              sideManJson.find("\"canEmitNativeStg\":true") != std::string::npos &&
              sideManJson.find("NATIVE_SOUND_WRITE_HOLD=ACTIVE") != std::string::npos);

    // 5. Hard Anti-Disguise Guard: --format mid -o fake.stg AND default mode -o fake.STG -> fail closed, NO file on disk
    const fs::path fakeStg1 = work / "fake.stg";
    const auto rDisg1 = runConvertCli({styNamed.string(), "--format", "mid", "-o", fakeStg1.string()}, logDir);
    CHECK("NF-10 CLI anti-disguise: --format mid -o fake.stg exits non-zero and leaves NO fake.stg",
          rDisg1.exitCode != 0 && !fs::exists(fakeStg1));

    const fs::path fakeStg2 = work / "fake_default.STG";
    const auto rDisg2 = runConvertCli(
        {"--input", styNamed.string(), "--target", "pa5x", "--output", fakeStg2.string()}, logDir);
    CHECK("NF-10 CLI anti-disguise: default mode --output fake_default.STG exits non-zero and leaves NO file",
          rDisg2.exitCode != 0 && !fs::exists(fakeStg2));

    const fs::path fakeStg3 = work / "fake_pos.stg";
    const auto rDisg3 = runConvertCli({styNamed.string(), "-o", fakeStg3.string()}, logDir);
    CHECK("NF-10 CLI anti-disguise: positional default mode -o fake_pos.stg exits non-zero and leaves NO file",
          rDisg3.exitCode != 0 && !fs::exists(fakeStg3));

    const fs::path wrongMid = work / "wrong.mid";
    const auto rMismatch = runConvertCli({styNamed.string(), "--format", "stg", "-o", wrongMid.string()}, logDir);
    CHECK("NF-10 CLI: --format stg -o wrong.mid rejects mismatched extension with NO file written",
          rMismatch.exitCode != 0 && !fs::exists(wrongMid));

    // 6. Fail-closed blocked templates: meter mismatch AND forbidden sound artifacts (PCM/SAMPLE.KSF & USERDK)
    {
        // Meter mismatch: 4/4 template with 6/8 style (SYNTH_WALTZ_68.sty)
        const fs::path outMeterFail = work / "out_meter_fail";
        const auto rMeter = runConvertCli(
            {fixturePath("SYNTH_WALTZ_68.sty").string(), "--format", "stg",
             "--stg-template", tplPath.string(), "--dest", outMeterFail.string()},
            logDir);
        CHECK("NF-10 CLI fail-closed: meter mismatch template exits non-zero and writes ZERO .stg file",
              rMeter.exitCode != 0 && !fs::exists(outMeterFail / "SYNTH_WALTZ_68.stg") &&
                  countDirEntries(outMeterFail) == 0);

        // Forbidden artifact template 1: PCM/SAMPLE.KSF
        std::string badTplKsf;
        const fs::path badTplKsfPath = work / "bad_ksf_template.stg";
        CHECK("NF-10 CLI: build template with forbidden PCM/SAMPLE.KSF leaf",
              injectLeafInVar1Bass(stgBytes, "SampleRef.xml", "<PARAMS file=\"PCM/SAMPLE.KSF\"/>", badTplKsf) &&
                  writeStringFile(badTplKsfPath, badTplKsf));
        const fs::path outKsfFail = work / "out_ksf_fail";
        const auto rKsf = runConvertCli(
            {styNamed.string(), "--format", "stg", "--stg-template", badTplKsfPath.string(),
             "--dest", outKsfFail.string()},
            logDir);
        CHECK("NF-10 CLI fail-closed: template with PCM/SAMPLE.KSF exits non-zero and writes ZERO .stg file",
              rKsf.exitCode != 0 && !fs::exists(outKsfFail / "OrchRockBallad.S547.stg") &&
                  countDirEntries(outKsfFail) == 0);

        // Forbidden artifact template 2: USERDK opaque leaf
        std::string badTplUserdk;
        const fs::path badTplUserdkPath = work / "bad_userdk_template.stg";
        CHECK("NF-10 CLI: build template with forbidden USERDK leaf",
              injectLeafInVar1Bass(stgBytes, "USERDK_ref.xml", "<PARAMS bank=\"USERDK01\"/>", badTplUserdk) &&
                  writeStringFile(badTplUserdkPath, badTplUserdk));
        const fs::path outUserdkFail = work / "out_userdk_fail";
        const auto rUserdk = runConvertCli(
            {styNamed.string(), "--format", "stg", "--stg-template", badTplUserdkPath.string(),
             "--dest", outUserdkFail.string()},
            logDir);
        CHECK("NF-10 CLI fail-closed: template with USERDK leaf exits non-zero and writes ZERO .stg file",
              rUserdk.exitCode != 0 && !fs::exists(outUserdkFail / "OrchRockBallad.S547.stg") &&
                  countDirEntries(outUserdkFail) == 0);
    }

    // 7. Round-1 Audit P1 Regression (CLI): Transactional all-or-nothing multi-file publication
    {
        // Case A: Pre-existing <stem>.diagnostic.mid (overwrite OFF) + --diagnostic-midi
        // -> export MUST fail AND leave ZERO <stem>.stg or temp files on disk!
        const fs::path outTxA = work / "out_tx_existing_diag_mid";
        fs::create_directories(outTxA);
        const fs::path preDiagMid = outTxA / "OrchRockBallad.S547.diagnostic.mid";
        const std::string kDiagSentinel = "EXISTING_DIAG_MID_DO_NOT_OVERWRITE";
        CHECK("P1 CLI A: seed pre-existing diagnostic MIDI sentinel", writeStringFile(preDiagMid, kDiagSentinel));
        const auto rTxA = runConvertCli(
            {styNamed.string(), "--format", "stg", "--dest", outTxA.string(), "--diagnostic-midi"},
            logDir);
        CHECK("P1 CLI A: existing diagnostic.mid (overwrite off) fails cleanly with ZERO .stg and ZERO temp files",
              rTxA.exitCode != 0 &&
                  !fs::exists(outTxA / "OrchRockBallad.S547.stg") &&
                  slurpString(preDiagMid) == kDiagSentinel &&
                  countDirEntries(outTxA) == 1 &&
                  countTempOrBackupFiles(outTxA) == 0);

        // Case B: Pre-existing <stem>.stg (sentinel) + overwrite ON + directory at <stem>.diagnostic.mid
        // -> export MUST fail AND original <stem>.stg sentinel bytes MUST remain 100% intact with ZERO temp files!
        const fs::path outTxB = work / "out_tx_dir_collision_diag_mid";
        fs::create_directories(outTxB);
        const fs::path preStgB = outTxB / "OrchRockBallad.S547.stg";
        const std::string kStgSentinelB = "ORIGINAL_STG_SENTINEL_BYTES_CLI_B";
        CHECK("P1 CLI B: seed existing .stg sentinel + directory collision at diagnostic.mid",
              writeStringFile(preStgB, kStgSentinelB) &&
                  fs::create_directory(outTxB / "OrchRockBallad.S547.diagnostic.mid"));
        const auto rTxB = runConvertCli(
            {styNamed.string(), "--format", "stg", "--dest", outTxB.string(),
             "--overwrite", "--diagnostic-midi"},
            logDir);
        CHECK("P1 CLI B: overwrite ON + directory at diagnostic.mid fails AND preserves original .stg sentinel intact",
              rTxB.exitCode != 0 &&
                  slurpString(preStgB) == kStgSentinelB &&
                  fs::is_directory(outTxB / "OrchRockBallad.S547.diagnostic.mid") &&
                  countTempOrBackupFiles(outTxB) == 0);

        // Case C: Pre-existing <stem>.stg (sentinel) + overwrite ON + directory at <stem>.resource_manifest.json
        const fs::path outTxC = work / "out_tx_dir_collision_manifest";
        fs::create_directories(outTxC);
        const fs::path preStgC = outTxC / "OrchRockBallad.S547.stg";
        const std::string kStgSentinelC = "ORIGINAL_STG_SENTINEL_BYTES_CLI_C";
        CHECK("P1 CLI C: seed existing .stg sentinel + directory collision at resource_manifest.json",
              writeStringFile(preStgC, kStgSentinelC) &&
                  fs::create_directory(outTxC / "OrchRockBallad.S547.resource_manifest.json"));
        const auto rTxC = runConvertCli(
            {styNamed.string(), "--format", "stg", "--dest", outTxC.string(),
             "--overwrite", "--emit-resource-manifest"},
            logDir);
        CHECK("P1 CLI C: overwrite ON + directory at resource_manifest.json fails AND preserves original .stg sentinel intact",
              rTxC.exitCode != 0 &&
                  slurpString(preStgC) == kStgSentinelC &&
                  fs::is_directory(outTxC / "OrchRockBallad.S547.resource_manifest.json") &&
                  countTempOrBackupFiles(outTxC) == 0);
    }

    std::error_code ec;
    fs::remove_all(work, ec);
}

void testNf10GuiControllerNativeStgExport() {
    std::printf("\n[NF-10 GUI Controller] StyleConverterController Native Pa5X .stg Tests\n");

    const fs::path work = makeTempWorkDir("gui");
    const fs::path inDir = work / "in";
    fs::create_directories(inDir);
    const fs::path styNamed = inDir / "OrchRockBallad.S547.STY";
    fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), styNamed);

    // 1. Structural mode: single <OriginalStem>.stg default, honest epistemic/blocker/resource manifest fields
    const fs::path outStruct = work / "out_struct";
    StyleConverterController ctl;
    StyleConvertRequest reqStruct;
    reqStruct.source_path = styNamed;
    reqStruct.output_dir = outStruct;
    reqStruct.output_format = ExportOutputFormat::NativePa5xStg;
    std::string err;
    const auto snapStruct = ctl.exportNativeStg(reqStruct, &err);
    const fs::path structStgPath = outStruct / "OrchRockBallad.S547.stg";
    const std::string structBytes = slurpString(structStgPath);

    std::set<std::string> blockers(snapStruct.unresolved_blockers.begin(), snapStruct.unresolved_blockers.end());
    CHECK("NF-10 GUI: structural exportNativeStg succeeds with single <OriginalStem>.stg and passes validateStgBytes",
          snapStruct.finished && snapStruct.ok && err.empty() &&
              snapStruct.output_format == ExportOutputFormat::NativePa5xStg &&
              snapStruct.output_stg_path == structStgPath &&
              fs::is_regular_file(structStgPath) &&
              countDirEntries(outStruct) == 1 &&
              validateStgBytes(structBytes).ok());
    CHECK("NF-10 GUI: honest epistemic label, hardware_verified=false, HOLD active, explicit blockers, deterministic manifest",
          snapStruct.epistemic_label == "STRUCTURALLY VALID - NOT VERIFIED ON A PA5X" &&
              !snapStruct.hardware_verified &&
              snapStruct.l3_status == "NOT_TESTED" &&
              snapStruct.native_sound_write_hold_active &&
              blockers.count("CHORD_TABLE") == 1 &&
              blockers.count("CV2..CV6") == 1 &&
              blockers.count("NTT/Wrap/BassInv/GuitarMode") == 1 &&
              snapStruct.resource_manifest_json.find("NATIVE_SOUND_WRITE_HOLD=ACTIVE") != std::string::npos &&
              !snapStruct.resource_manifest_text.empty());

    // 2. Template mode: NF-12A compatible template XML preserved byte-for-byte
    const fs::path tplPath = work / "gui_tpl.stg";
    std::string tplBytes;
    std::string expectedGuiClipXml;
    CHECK("NF-10 GUI: build NF-12A compatible minimal template",
          addCompatibleChordTableInVar1Bass(structBytes, tplBytes, expectedGuiClipXml) &&
              writeStringFile(tplPath, tplBytes));

    const fs::path outTpl = work / "out_tpl";
    StyleConvertRequest reqTpl;
    reqTpl.source_path = styNamed;
    reqTpl.output_dir = outTpl;
    reqTpl.output_format = ExportOutputFormat::NativePa5xStg;
    reqTpl.stg_template_path = tplPath;
    const auto snapTpl = ctl.exportNativeStg(reqTpl, &err);
    std::string preservedGuiClipXml;
    CHECK("NF-10 GUI: template mode succeeds, writes single .stg, preserves verified XML, validates cleanly",
          snapTpl.finished && snapTpl.ok &&
              snapTpl.template_compatibility_audited &&
              snapTpl.template_compatibility_ok &&
              countDirEntries(outTpl) == 1 &&
              validateStgBytes(slurpString(snapTpl.output_stg_path)).ok() &&
              readVar1BassClipXml(slurpString(snapTpl.output_stg_path), preservedGuiClipXml) &&
              preservedGuiClipXml == expectedGuiClipXml);

    // 3. Opt-in diagnostic MIDI + resource manifest sidecars
    const fs::path outDiag = work / "out_diag";
    StyleConvertRequest reqDiag;
    reqDiag.source_path = styNamed;
    reqDiag.output_dir = outDiag;
    reqDiag.output_format = ExportOutputFormat::NativePa5xStg;
    reqDiag.emit_diagnostic_midi = true;
    reqDiag.emit_resource_manifest = true;
    const auto snapDiag = ctl.exportNativeStg(reqDiag, &err);
    const std::string diagMidBytes = slurpString(snapDiag.diagnostic_midi_path);
    const std::string diagManJson = slurpString(snapDiag.resource_manifest_path);
    CHECK("NF-10 GUI: opt-in emit_diagnostic_midi + emit_resource_manifest creates valid sidecars alongside .stg",
          snapDiag.finished && snapDiag.ok &&
              countDirEntries(outDiag) == 3 &&
              fs::is_regular_file(snapDiag.output_stg_path) &&
              fs::is_regular_file(snapDiag.diagnostic_midi_path) &&
              fs::is_regular_file(snapDiag.resource_manifest_path) &&
              diagMidBytes.size() >= 4 && std::memcmp(diagMidBytes.data(), "MThd", 4) == 0 &&
              diagManJson == snapStruct.resource_manifest_json);

    // 4. Hard Anti-Disguise Guard on MIDI export (refuses .stg and .STG explicit output path)
    for (const char* badName : {"disguised.stg", "DISGUISED.STG"}) {
        const fs::path outDisg = work / "out_disguise";
        fs::create_directories(outDisg);
        StyleConvertRequest reqDisg;
        reqDisg.source_path = styNamed;
        reqDisg.output_dir = outDisg;
        reqDisg.output_format = ExportOutputFormat::Pa5xSmfMidi;
        reqDisg.explicit_output_path = outDisg / badName;
        std::string disgErr;
        const bool started = ctl.start(reqDisg, {}, &disgErr);
        const auto snapDisg = ctl.snapshot();
        CHECK((std::string("NF-10 GUI anti-disguise: MIDI mode refuses ") + badName + " with zero file written").c_str(),
              !started && !snapDisg.ok && !disgErr.empty() && !fs::exists(outDisg / badName) &&
                  countDirEntries(outDisg) == 0);
    }

    // 5. Fail-closed zero-file-on-error: forbidden PCM/SAMPLE.KSF template + meter-mismatch template
    {
        std::string badKsfBytes;
        const fs::path badKsfPath = work / "gui_bad_ksf.stg";
        CHECK("NF-10 GUI: build forbidden PCM/SAMPLE.KSF template",
              injectLeafInVar1Bass(structBytes, "BadKsf.xml", "<PARAMS path=\"PCM/SAMPLE.KSF\"/>", badKsfBytes) &&
                  writeStringFile(badKsfPath, badKsfBytes));

        const fs::path outBadKsf = work / "out_bad_ksf";
        StyleConvertRequest reqBadKsf;
        reqBadKsf.source_path = styNamed;
        reqBadKsf.output_dir = outBadKsf;
        reqBadKsf.output_format = ExportOutputFormat::NativePa5xStg;
        reqBadKsf.stg_template_path = badKsfPath;
        const auto snapBadKsf = ctl.exportNativeStg(reqBadKsf);
        CHECK("NF-10 GUI fail-closed: forbidden PCM/SAMPLE.KSF template rejected with ZERO .stg written",
              snapBadKsf.finished && !snapBadKsf.ok &&
                  snapBadKsf.status == ExportStatus::Rejected &&
                  snapBadKsf.output_stg_path.empty() &&
                  countDirEntries(outBadKsf) == 0);

        const fs::path outBadMeter = work / "out_bad_meter";
        StyleConvertRequest reqBadMeter;
        reqBadMeter.source_path = fixturePath("SYNTH_WALTZ_68.sty");
        reqBadMeter.output_dir = outBadMeter;
        reqBadMeter.output_format = ExportOutputFormat::NativePa5xStg;
        reqBadMeter.stg_template_path = tplPath;
        const auto snapBadMeter = ctl.exportNativeStg(reqBadMeter);
        CHECK("NF-10 GUI fail-closed: meter-mismatch template rejected with ZERO .stg written",
              snapBadMeter.finished && !snapBadMeter.ok &&
                  snapBadMeter.status == ExportStatus::Rejected &&
                  snapBadMeter.output_stg_path.empty() &&
                  countDirEntries(outBadMeter) == 0);
    }

    // 6. Round-1 Audit P1 Regression (GUI Controller): Transactional all-or-nothing multi-file publication
    {
        // Case A: Pre-existing <stem>.diagnostic.mid + emit_diagnostic_midi=true (allow_overwrite=false)
        const fs::path outGuiTxA = work / "gui_tx_existing_diag_mid";
        fs::create_directories(outGuiTxA);
        const fs::path preDiagMid = outGuiTxA / "OrchRockBallad.S547.diagnostic.mid";
        const std::string kGuiDiagSentinel = "GUI_EXISTING_DIAG_MID_SENTINEL";
        CHECK("P1 GUI A: seed pre-existing diagnostic MIDI sentinel", writeStringFile(preDiagMid, kGuiDiagSentinel));
        StyleConvertRequest reqTxA;
        reqTxA.source_path = styNamed;
        reqTxA.output_dir = outGuiTxA;
        reqTxA.output_format = ExportOutputFormat::NativePa5xStg;
        reqTxA.emit_diagnostic_midi = true;
        reqTxA.allow_overwrite = false;
        const auto snapTxA = ctl.exportNativeStg(reqTxA);
        CHECK("P1 GUI A: existing diagnostic.mid (overwrite off) fails cleanly with ZERO .stg and ZERO temp files",
              snapTxA.finished && !snapTxA.ok &&
                  snapTxA.status == ExportStatus::Rejected &&
                  snapTxA.output_stg_path.empty() &&
                  !fs::exists(outGuiTxA / "OrchRockBallad.S547.stg") &&
                  slurpString(preDiagMid) == kGuiDiagSentinel &&
                  countDirEntries(outGuiTxA) == 1 &&
                  countTempOrBackupFiles(outGuiTxA) == 0);

        // Case B: Pre-existing <stem>.stg (sentinel) + allow_overwrite=true + directory at <stem>.diagnostic.mid
        const fs::path outGuiTxB = work / "gui_tx_dir_collision_diag_mid";
        fs::create_directories(outGuiTxB);
        const fs::path preStgB = outGuiTxB / "OrchRockBallad.S547.stg";
        const std::string kGuiStgSentinelB = "GUI_ORIGINAL_STG_SENTINEL_B";
        CHECK("P1 GUI B: seed existing .stg sentinel + directory at diagnostic.mid",
              writeStringFile(preStgB, kGuiStgSentinelB) &&
                  fs::create_directory(outGuiTxB / "OrchRockBallad.S547.diagnostic.mid"));
        StyleConvertRequest reqTxB;
        reqTxB.source_path = styNamed;
        reqTxB.output_dir = outGuiTxB;
        reqTxB.output_format = ExportOutputFormat::NativePa5xStg;
        reqTxB.emit_diagnostic_midi = true;
        reqTxB.allow_overwrite = true;
        const auto snapTxB = ctl.exportNativeStg(reqTxB);
        CHECK("P1 GUI B: overwrite ON + directory at diagnostic.mid fails AND preserves original .stg sentinel intact",
              snapTxB.finished && !snapTxB.ok &&
                  snapTxB.status == ExportStatus::Rejected &&
                  snapTxB.output_stg_path.empty() &&
                  slurpString(preStgB) == kGuiStgSentinelB &&
                  fs::is_directory(outGuiTxB / "OrchRockBallad.S547.diagnostic.mid") &&
                  countTempOrBackupFiles(outGuiTxB) == 0);

        // Case C: Pre-existing <stem>.stg (sentinel) + allow_overwrite=true + directory at <stem>.resource_manifest.json
        const fs::path outGuiTxC = work / "gui_tx_dir_collision_manifest";
        fs::create_directories(outGuiTxC);
        const fs::path preStgC = outGuiTxC / "OrchRockBallad.S547.stg";
        const std::string kGuiStgSentinelC = "GUI_ORIGINAL_STG_SENTINEL_C";
        CHECK("P1 GUI C: seed existing .stg sentinel + directory at resource_manifest.json",
              writeStringFile(preStgC, kGuiStgSentinelC) &&
                  fs::create_directory(outGuiTxC / "OrchRockBallad.S547.resource_manifest.json"));
        StyleConvertRequest reqTxC;
        reqTxC.source_path = styNamed;
        reqTxC.output_dir = outGuiTxC;
        reqTxC.output_format = ExportOutputFormat::NativePa5xStg;
        reqTxC.emit_resource_manifest = true;
        reqTxC.allow_overwrite = true;
        const auto snapTxC = ctl.exportNativeStg(reqTxC);
        CHECK("P1 GUI C: overwrite ON + directory at resource_manifest.json fails AND preserves original .stg sentinel intact",
              snapTxC.finished && !snapTxC.ok &&
                  snapTxC.status == ExportStatus::Rejected &&
                  snapTxC.output_stg_path.empty() &&
                  slurpString(preStgC) == kGuiStgSentinelC &&
                  fs::is_directory(outGuiTxC / "OrchRockBallad.S547.resource_manifest.json") &&
                  countTempOrBackupFiles(outGuiTxC) == 0);
    }

    std::error_code ec;
    fs::remove_all(work, ec);
}

void testAuditP2ExclusiveStagingAndSymlinkSafety() {
    std::printf("\n[Round-1 Audit P2] Exclusive Symlink-Safe Unique Staging & Concurrent Safety\n");

    const fs::path work = makeTempWorkDir("p2_staging");

    // 1. Concurrent multi-threaded exclusive staging calls targeting the same destination path
    {
        const fs::path concDir = work / "concurrent";
        fs::create_directories(concDir);
        const fs::path sharedDest = concDir / "SharedOutput.stg";

        constexpr int kThreads = 8;
        constexpr int kIters = 16;
        std::mutex pathMu;
        std::set<std::string> uniquePaths;
        std::atomic<int> okCount{0};
        std::atomic<int> payloadOkCount{0};

        std::vector<std::thread> workers;
        workers.reserve(kThreads);
        for (int t = 0; t < kThreads; ++t) {
            workers.emplace_back([&, t]() {
                for (int k = 0; k < kIters; ++k) {
                    const std::string payload = "worker=" + std::to_string(t) + ";iter=" + std::to_string(k);
                    fs::path staged;
                    std::string err;
                    const bool ok = conv_detail::writeExclusiveStagingFile(
                        sharedDest,
                        reinterpret_cast<const uint8_t*>(payload.data()),
                        payload.size(),
                        staged,
                        err);
                    if (ok) {
                        okCount.fetch_add(1, std::memory_order_relaxed);
                        const bool match = (slurpString(staged) == payload);
                        if (match) payloadOkCount.fetch_add(1, std::memory_order_relaxed);
                        {
                            std::lock_guard<std::mutex> lk(pathMu);
                            uniquePaths.insert(staged.string());
                        }
                        std::error_code rc;
                        fs::remove(staged, rc);
                    }
                }
            });
        }
        for (auto& w : workers) w.join();

        CHECK("P2 concurrent: 8x16 simultaneous exclusive staging calls all succeed with distinct paths, intact payloads, and zero leftovers",
              okCount.load() == (kThreads * kIters) &&
                  payloadOkCount.load() == (kThreads * kIters) &&
                  uniquePaths.size() == static_cast<size_t>(kThreads * kIters) &&
                  countDirEntries(concDir) == 0);
    }

    // 2. Symlink-at-temp-path safety: O_CREAT|O_EXCL|O_NOFOLLOW must NEVER follow or corrupt a symlink target
    {
        const fs::path symDir = work / "symlink_safety";
        fs::create_directories(symDir);
        const fs::path victim = symDir / "victim.dat";
        const std::string kVictimSentinel = "VICTIM_MUST_REMAIN_100_PERCENT_INTACT";
        CHECK("P2 symlink: create victim sentinel file", writeStringFile(victim, kVictimSentinel));

        const fs::path target = symDir / "Published.mid";
        // Pre-plant a symlink pointing to victim (and a dangling symlink) right beside target.
        const fs::path symToVictim = symDir / ".Published.mid.tmp.preplanted";
        const fs::path symDangling = symDir / ".Published.mid.tmp.dangling";
        std::error_code sec;
        fs::create_symlink(victim, symToVictim, sec);
        CHECK("P2 symlink: create symlink to victim", !sec);
        fs::create_symlink(symDir / "nonexistent_target", symDangling, sec);
        CHECK("P2 symlink: create dangling symlink", !sec);

        // Verify direct open with O_CREAT|O_EXCL|O_NOFOLLOW refuses both existing symlinks
        const int fdVictim = ::open(symToVictim.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, static_cast<mode_t>(0600));
        const int fdDangling = ::open(symDangling.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, static_cast<mode_t>(0600));
        CHECK("P2 symlink: O_CREAT|O_EXCL|O_NOFOLLOW refuses both live and dangling symlinks",
              fdVictim < 0 && fdDangling < 0);
        if (fdVictim >= 0) (void)::close(fdVictim);
        if (fdDangling >= 0) (void)::close(fdDangling);

        // Publish repeatedly via publishFileAtomic -> must succeed cleanly, never touch victim, leave 0 new temp files
        const std::vector<uint8_t> data = {'O', 'K', '_', 'P', '2', '_', 'S', 'A', 'F', 'E'};
        std::string pubErr;
        const bool pub1 = conv_detail::publishFileAtomic(target, data, false, pubErr);
        const bool pub2 = conv_detail::publishFileAtomic(target, data, true, pubErr);
        CHECK("P2 symlink: publishFileAtomic succeeds without corrupting victim or leaving new temp files",
              pub1 && pub2 &&
                  slurpString(victim) == kVictimSentinel &&
                  slurpString(target) == "OK_P2_SAFE" &&
                  fs::is_symlink(symToVictim) &&
                  fs::is_symlink(symDangling));

        // Cleanup pre-planted symlinks and verify zero leftover staging/backup files
        fs::remove(symToVictim, sec);
        fs::remove(symDangling, sec);
        CHECK("P2 symlink: zero leftover .tmp./.bak. files in directory", countTempOrBackupFiles(symDir) == 0);

        // Symlink-to-directory destination collision in transactional multi-file publish with allowOverwrite=true
        const fs::path subDir = symDir / "real_dir";
        fs::create_directory(subDir);
        const fs::path symToDir = symDir / "sidecar_link_to_dir.json";
        fs::create_symlink(subDir, symToDir, sec);
        const fs::path txFile0 = symDir / "keep_me.dat";
        const std::string kTx0Sentinel = "TX0_KEEP_INTACT";
        CHECK("P1/P2 tx symlink-to-dir: seed sentinel file and symlink-to-directory",
              !sec && writeStringFile(txFile0, kTx0Sentinel));
        std::vector<conv_detail::PublishFileSpec> txBad = {
            {txFile0, {'N', 'E', 'W'}, conv_detail::PublishFileKind::Generic},
            {symToDir, {'{', '}'}, conv_detail::PublishFileKind::Generic},
        };
        std::string txErr;
        const bool txRes = conv_detail::publishFilesTransactional(txBad, true, txErr);
        CHECK("P1/P2 tx symlink-to-dir: publishFilesTransactional fails and leaves sentinel intact with zero temp files",
              !txRes && !txErr.empty() && slurpString(txFile0) == kTx0Sentinel && countTempOrBackupFiles(symDir) == 0);
    }

    std::error_code ec;
    fs::remove_all(work, ec);
}

void testRound2AuditRegressions() {
    std::printf("\n[Round-2 Audit Regressions] Fault-Injected Rollback (P1) & Native Batch Diagnostic Manifests (P2)\n");

    const fs::path work = makeTempWorkDir("r2_audit");

    // ── P1a: Post-publish failure of 2nd file with clean rollback (allowOverwrite=true AND allowOverwrite=false) ──
    {
        const fs::path rbCleanDir = work / "p1_clean_rollback";
        fs::create_directories(rbCleanDir);

        const KorgStyle minStyle = makeSyntheticKorgStyle(121, 0, 33, 120, 0, 0);
        const auto validStg = exportKorgStyleToNativeStg(minStyle, MapReport{});
        CHECK("R2-P1a: build valid .stg bytes for rollback test", validStg.ok());

        const fs::path firstStg = rbCleanDir / "First.stg";
        const fs::path secondMid = rbCleanDir / "First.diagnostic.mid";
        const std::string kPreSentinel = "PRE_EXISTING_FIRST_STG_SENTINEL_R2";
        CHECK("R2-P1a: seed pre-existing First.stg sentinel", writeStringFile(firstStg, kPreSentinel));

        std::vector<conv_detail::PublishFileSpec> txSpecs;
        txSpecs.push_back({
            firstStg,
            std::vector<uint8_t>(reinterpret_cast<const uint8_t*>(validStg.stgBytes.data()),
                                 reinterpret_cast<const uint8_t*>(validStg.stgBytes.data()) + validStg.stgBytes.size()),
            conv_detail::PublishFileKind::NativeStg
        });
        txSpecs.push_back({secondMid, {'M', 'T', 'h', 'd', 0, 0, 0, 6}, conv_detail::PublishFileKind::SmfMidi});

        conv_detail::TransactionalPublishHooks hooks;
        bool sawFirstPublishedBeforeSecondFailed = false;
        hooks.injectCommitError = [&](size_t idx, const fs::path&) -> std::string {
            if (idx == 1u) {
                sawFirstPublishedBeforeSecondFailed = (slurpString(firstStg) == validStg.stgBytes);
                return "injected Phase-2 commit failure on second file";
            }
            return {};
        };

        std::string err;
        const bool ok = conv_detail::publishFilesTransactional(txSpecs, true, err, {}, hooks);
        CHECK("R2-P1a (overwrite=true): post-publish failure on 2nd file restores 1st sentinel and removes backups/temps",
              !ok &&
                  sawFirstPublishedBeforeSecondFailed &&
                  err.find("ROLLBACK_INCOMPLETE") == std::string::npos &&
                  slurpString(firstStg) == kPreSentinel &&
                  !fs::exists(secondMid) &&
                  countDirEntries(rbCleanDir) == 1 &&
                  countTempOrBackupFiles(rbCleanDir) == 0);

        const fs::path rbNewDir = work / "p1_clean_rollback_new";
        fs::create_directories(rbNewDir);
        const fs::path newStg = rbNewDir / "Fresh.stg";
        const fs::path newMid = rbNewDir / "Fresh.diagnostic.mid";
        std::vector<conv_detail::PublishFileSpec> newSpecs;
        newSpecs.push_back({
            newStg,
            std::vector<uint8_t>(reinterpret_cast<const uint8_t*>(validStg.stgBytes.data()),
                                 reinterpret_cast<const uint8_t*>(validStg.stgBytes.data()) + validStg.stgBytes.size()),
            conv_detail::PublishFileKind::NativeStg
        });
        newSpecs.push_back({newMid, {'M', 'T', 'h', 'd', 0, 0, 0, 6}, conv_detail::PublishFileKind::SmfMidi});
        bool sawFreshPublished = false;
        conv_detail::TransactionalPublishHooks newHooks;
        newHooks.injectCommitError = [&](size_t idx, const fs::path&) -> std::string {
            if (idx == 1u) {
                sawFreshPublished = fs::is_regular_file(newStg);
                return "injected Phase-2 commit failure on second file (no-overwrite)";
            }
            return {};
        };
        std::string errNew;
        const bool okNew = conv_detail::publishFilesTransactional(newSpecs, false, errNew, {}, newHooks);
        CHECK("R2-P1a (overwrite=false): post-publish failure on 2nd file removes newly published 1st file and all temps",
              !okNew &&
                  sawFreshPublished &&
                  errNew.find("ROLLBACK_INCOMPLETE") == std::string::npos &&
                  !fs::exists(newStg) &&
                  !fs::exists(newMid) &&
                  countDirEntries(rbNewDir) == 0);
    }

    // ── P1b: Post-publish failure + injected rollback failure -> error reports rollback failure & retains backup ──
    {
        const fs::path rbFailDir = work / "p1_rollback_failure";
        fs::create_directories(rbFailDir);

        const KorgStyle minStyle = makeSyntheticKorgStyle(121, 0, 33, 120, 0, 0);
        const auto validStg = exportKorgStyleToNativeStg(minStyle, MapReport{});
        const fs::path firstStg = rbFailDir / "KeepOrig.stg";
        const fs::path secondMid = rbFailDir / "KeepOrig.diagnostic.mid";
        const std::string kBackupSentinel = "ORIGINAL_BACKUP_BYTES_MUST_BE_RETAINED_ON_RB_FAIL";
        CHECK("R2-P1b: seed original KeepOrig.stg sentinel", writeStringFile(firstStg, kBackupSentinel));

        std::vector<conv_detail::PublishFileSpec> txSpecs;
        txSpecs.push_back({
            firstStg,
            std::vector<uint8_t>(reinterpret_cast<const uint8_t*>(validStg.stgBytes.data()),
                                 reinterpret_cast<const uint8_t*>(validStg.stgBytes.data()) + validStg.stgBytes.size()),
            conv_detail::PublishFileKind::NativeStg
        });
        txSpecs.push_back({secondMid, {'M', 'T', 'h', 'd', 0, 0, 0, 6}, conv_detail::PublishFileKind::SmfMidi});

        fs::path observedBackupPath;
        conv_detail::TransactionalPublishHooks hooks;
        hooks.injectCommitError = [&](size_t idx, const fs::path&) -> std::string {
            if (idx == 1u) return "injected commit error on second output";
            return {};
        };
        hooks.injectRollbackError = [&](const fs::path& dest, const fs::path& backup) -> std::string {
            if (dest == firstStg && !backup.empty()) {
                observedBackupPath = backup;
                return "injected permission-denied rollback failure";
            }
            return {};
        };

        std::string err;
        const bool ok = conv_detail::publishFilesTransactional(txSpecs, true, err, {}, hooks);
        size_t leftoverTmpCount = 0;
        for (const auto& entry : fs::directory_iterator(rbFailDir)) {
            if (entry.path().filename().string().find(".tmp.") != std::string::npos) {
                ++leftoverTmpCount;
            }
        }
        CHECK("R2-P1b: injected rollback failure reports ROLLBACK_INCOMPLETE + exact retained backup path, preserves backup bytes on disk, cleans temps",
              !ok &&
                  !observedBackupPath.empty() &&
                  fs::is_regular_file(observedBackupPath) &&
                  slurpString(observedBackupPath) == kBackupSentinel &&
                  err.find("ROLLBACK_INCOMPLETE") != std::string::npos &&
                  err.find(observedBackupPath.string()) != std::string::npos &&
                  leftoverTmpCount == 0);
    }

    // ── P2: Native batch export with diagnostic_export=true -> every advertised manifest path exists on disk ──
    {
        const fs::path batchIn = work / "p2_batch_in";
        const fs::path batchOut = work / "p2_batch_out";
        const fs::path batchDiag = work / "p2_batch_diag";
        fs::create_directories(batchIn);
        fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), batchIn / "StyleAlpha.sty");
        fs::copy_file(fixturePath("SYNTH_WALTZ_68.sty"), batchIn / "StyleBeta.S547.STY");

        StyleConverterController ctl;
        StyleConvertRequest req;
        req.source_path = batchIn;
        req.output_dir = batchOut;
        req.batch_mode = true;
        req.flat_batch = true;
        req.output_format = ExportOutputFormat::NativePa5xStg;
        req.diagnostic_export = true;
        req.diagnostic_dir = batchDiag;

        std::string startErr;
        const bool started = ctl.start(req, {}, &startErr);
        ctl.waitForCompletion();
        const auto snap = ctl.snapshot();

        CHECK("R2-P2: native batch export with diagnostic_export=true succeeds with 2 validated .stg files",
              started && startErr.empty() && snap.finished && snap.ok && snap.diagnostic_ok &&
                  snap.batch_succeeded == 2u && snap.batch_failed == 0u &&
                  countDirEntries(batchOut) == 2 &&
                  validateStgBytes(slurpString(batchOut / "StyleAlpha.stg")).ok() &&
                  validateStgBytes(slurpString(batchOut / "StyleBeta.S547.stg")).ok());

        auto extractJsonStringFieldValues = [](const std::string& json, const std::string& fieldName) {
            std::vector<std::string> vals;
            const std::string needle = "\"" + fieldName + "\": \"";
            size_t pos = 0;
            while ((pos = json.find(needle, pos)) != std::string::npos) {
                const size_t valStart = pos + needle.size();
                const size_t valEnd = json.find('"', valStart);
                if (valEnd == std::string::npos) break;
                vals.push_back(json.substr(valStart, valEnd - valStart));
                pos = valEnd + 1u;
            }
            return vals;
        };

        const std::string batchManifestJson = slurpString(batchDiag / "batch_manifest.json");
        const std::string batchSummaryJson = slurpString(batchDiag / "batch_summary.json");
        const auto manRelPaths = extractJsonStringFieldValues(batchManifestJson, "manifestRelativePath");
        const auto sumRelPaths = extractJsonStringFieldValues(batchSummaryJson, "manifestRelativePath");
        const auto outSubdirs = extractJsonStringFieldValues(batchSummaryJson, "outputSubdir");

        bool allAdvertisedManifestsExist = (manRelPaths.size() == 2u && sumRelPaths == manRelPaths);
        for (const auto& rel : manRelPaths) {
            const fs::path p = batchDiag / rel;
            if (rel.empty() || !fs::is_regular_file(p) || slurpString(p).empty()) {
                allAdvertisedManifestsExist = false;
            }
        }
        bool allAdvertisedOutputsExist = (outSubdirs.size() == 2u);
        for (const auto& outName : outSubdirs) {
            const fs::path p = batchOut / outName;
            if (outName.empty() || !fs::is_regular_file(p) || !validateStgBytes(slurpString(p)).ok()) {
                allAdvertisedOutputsExist = false;
            }
        }

        CHECK("R2-P2: every manifestRelativePath and outputSubdir advertised in batch_manifest.json & batch_summary.json exists on disk",
              !batchManifestJson.empty() && !batchSummaryJson.empty() &&
                  fs::is_regular_file(batchDiag / "BATCH_SUMMARY.md") &&
                  allAdvertisedManifestsExist &&
                  allAdvertisedOutputsExist);
    }

    // ── R3-P2: Phase-1 and Phase-2 staged-temp cleanup failures must surface ROLLBACK_INCOMPLETE + exact temp path ──
    if (::geteuid() != 0) {
        struct PermRestoreGuard {
            fs::path dir;
            ~PermRestoreGuard() {
                if (!dir.empty()) {
                    std::error_code rec;
                    fs::permissions(dir, fs::perms::owner_all, fs::perm_options::replace, rec);
                }
            }
        };

        const KorgStyle minStyle = makeSyntheticKorgStyle(121, 0, 33, 120, 0, 0);
        const auto validStg = exportKorgStyleToNativeStg(minStyle, MapReport{});
        const std::vector<uint8_t> validStgVec(
            reinterpret_cast<const uint8_t*>(validStg.stgBytes.data()),
            reinterpret_cast<const uint8_t*>(validStg.stgBytes.data()) + validStg.stgBytes.size());

        // Case A: Phase-1 failure after staged dir becomes read-only -> surviving .tmp. file reported with ROLLBACK_INCOMPLETE
        {
            const fs::path dirA = work / "r3_p1_ro_a";
            const fs::path dirB = work / "r3_p1_ro_b";
            fs::create_directories(dirA);
            fs::create_directories(dirB);
            PermRestoreGuard guardA{dirA};

            const fs::path stgDest = dirA / "Phase1Fail.stg";
            const fs::path midDest = dirB / "Phase1Fail.diagnostic.mid";
            std::vector<conv_detail::PublishFileSpec> specs = {
                {stgDest, validStgVec, conv_detail::PublishFileKind::NativeStg},
                {midDest, {'M', 'T', 'h', 'd', 0, 0, 0, 6}, conv_detail::PublishFileKind::SmfMidi}
            };

            conv_detail::TransactionalPublishHooks hooks;
            hooks.injectStageError = [&](size_t idx, const fs::path&) -> std::string {
                if (idx == 1u) {
                    std::error_code pec;
                    fs::permissions(dirA, fs::perms::owner_read | fs::perms::owner_exec,
                                    fs::perm_options::replace, pec);
                    return "injected Phase-1 staging error on second file";
                }
                return {};
            };

            std::string err;
            const bool ok = conv_detail::publishFilesTransactional(specs, false, err, {}, hooks);

            fs::path survivingTemp;
            for (const auto& entry : fs::directory_iterator(dirA)) {
                if (entry.path().filename().string().find(".tmp.") != std::string::npos) {
                    survivingTemp = entry.path();
                }
            }
            CHECK("R3-P2a (Phase-1): read-only staged dir cleanup failure reports ROLLBACK_INCOMPLETE + exact surviving temp path",
                  !ok &&
                      !fs::exists(stgDest) &&
                      !survivingTemp.empty() &&
                      fs::is_regular_file(survivingTemp) &&
                      err.find("ROLLBACK_INCOMPLETE") != std::string::npos &&
                      err.find("retained temp(s):") != std::string::npos &&
                      err.find(survivingTemp.string()) != std::string::npos);
        }

        // Case B: Phase-2 failure after 2nd file's staged dir becomes read-only -> surviving .tmp. file reported with ROLLBACK_INCOMPLETE
        {
            const fs::path dirA = work / "r3_p2_ro_a";
            const fs::path dirB = work / "r3_p2_ro_b";
            fs::create_directories(dirA);
            fs::create_directories(dirB);
            PermRestoreGuard guardB{dirB};

            const fs::path stgDest = dirA / "Phase2Fail.stg";
            const fs::path midDest = dirB / "Phase2Fail.diagnostic.mid";
            std::vector<conv_detail::PublishFileSpec> specs = {
                {stgDest, validStgVec, conv_detail::PublishFileKind::NativeStg},
                {midDest, {'M', 'T', 'h', 'd', 0, 0, 0, 6}, conv_detail::PublishFileKind::SmfMidi}
            };

            conv_detail::TransactionalPublishHooks hooks;
            hooks.injectCommitError = [&](size_t idx, const fs::path&) -> std::string {
                if (idx == 1u) {
                    std::error_code pec;
                    fs::permissions(dirB, fs::perms::owner_read | fs::perms::owner_exec,
                                    fs::perm_options::replace, pec);
                    return "injected Phase-2 commit error on second file";
                }
                return {};
            };

            std::string err;
            const bool ok = conv_detail::publishFilesTransactional(specs, false, err, {}, hooks);

            fs::path survivingTemp;
            for (const auto& entry : fs::directory_iterator(dirB)) {
                if (entry.path().filename().string().find(".tmp.") != std::string::npos) {
                    survivingTemp = entry.path();
                }
            }
            CHECK("R3-P2b (Phase-2): read-only staged dir cleanup failure rolls back 1st file AND reports ROLLBACK_INCOMPLETE + exact surviving temp path",
                  !ok &&
                      !fs::exists(stgDest) &&
                      !fs::exists(midDest) &&
                      !survivingTemp.empty() &&
                      fs::is_regular_file(survivingTemp) &&
                      err.find("ROLLBACK_INCOMPLETE") != std::string::npos &&
                      err.find("retained temp(s):") != std::string::npos &&
                      err.find(survivingTemp.string()) != std::string::npos);
        }

        // Case C (Round-4 P2): Direct writeExclusiveStagingFile failure on writable dir cleans up temp without ROLLBACK_INCOMPLETE
        {
            const fs::path dirClean = work / "r4_direct_write_fail_clean";
            fs::create_directories(dirClean);
            const fs::path dest = dirClean / "DirectClean.stg";
            fs::path stagedOut;
            std::string err;
            fs::path createdPath;
            const bool ok = conv_detail::writeExclusiveStagingFile(
                dest,
                validStgVec.data(),
                validStgVec.size(),
                stagedOut,
                err,
                [&](const fs::path& sp) -> std::string {
                    createdPath = sp;
                    return "injected write error on writable dir";
                });
            CHECK("R4-P2a (direct writable): writeExclusiveStagingFile removes temp cleanly without ROLLBACK_INCOMPLETE",
                  !ok &&
                      !createdPath.empty() &&
                      stagedOut.empty() &&
                      !fs::exists(createdPath) &&
                      countDirEntries(dirClean) == 0 &&
                      err.find("ROLLBACK_INCOMPLETE") == std::string::npos);
        }

        // Case D (Round-4 P2): Direct writeExclusiveStagingFile failure after dir becomes read-only retains outStagePath + ROLLBACK_INCOMPLETE
        {
            const fs::path dirRo = work / "r4_direct_write_fail_ro";
            fs::create_directories(dirRo);
            PermRestoreGuard guardRo{dirRo};
            const fs::path dest = dirRo / "DirectRo.stg";
            fs::path stagedOut;
            std::string err;
            fs::path createdPath;
            const bool ok = conv_detail::writeExclusiveStagingFile(
                dest,
                validStgVec.data(),
                validStgVec.size(),
                stagedOut,
                err,
                [&](const fs::path& sp) -> std::string {
                    createdPath = sp;
                    std::error_code pec;
                    fs::permissions(dirRo, fs::perms::owner_read | fs::perms::owner_exec,
                                    fs::perm_options::replace, pec);
                    return "injected write error during writeExclusiveStagingFile";
                });
            CHECK("R4-P2b (direct read-only): writeExclusiveStagingFile retains outStagePath and reports ROLLBACK_INCOMPLETE + exact temp path",
                  !ok &&
                      !createdPath.empty() &&
                      stagedOut == createdPath &&
                      fs::is_regular_file(stagedOut) &&
                      err.find("ROLLBACK_INCOMPLETE") != std::string::npos &&
                      err.find("retained temp(s):") != std::string::npos &&
                      err.find(stagedOut.string()) != std::string::npos);
        }

        // Case E (Round-4 P2): publishFilesTransactional Phase-1 write failure on current file in read-only dir cleans earlier temp AND surfaces ROLLBACK_INCOMPLETE + exact surviving temp
        {
            const fs::path dirA = work / "r4_tx_write_fail_a";
            const fs::path dirB = work / "r4_tx_write_fail_b";
            fs::create_directories(dirA);
            fs::create_directories(dirB);
            PermRestoreGuard guardB{dirB};

            const fs::path stgDest = dirA / "CurWriteFail.stg";
            const fs::path midDest = dirB / "CurWriteFail.diagnostic.mid";
            std::vector<conv_detail::PublishFileSpec> specs = {
                {stgDest, validStgVec, conv_detail::PublishFileKind::NativeStg},
                {midDest, {'M', 'T', 'h', 'd', 0, 0, 0, 6}, conv_detail::PublishFileKind::SmfMidi}
            };

            fs::path capturedStagedPath;
            conv_detail::TransactionalPublishHooks hooks;
            hooks.injectStageWriteError = [&](size_t idx, const fs::path&, const fs::path& sp) -> std::string {
                if (idx == 1u) {
                    capturedStagedPath = sp;
                    std::error_code pec;
                    fs::permissions(dirB, fs::perms::owner_read | fs::perms::owner_exec,
                                    fs::perm_options::replace, pec);
                    return "injected write error on second staged file";
                }
                return {};
            };

            std::string err;
            const bool ok = conv_detail::publishFilesTransactional(specs, false, err, {}, hooks);

            CHECK("R4-P2c (Phase-1 current-file write fail in read-only dir): cleans earlier temp AND reports ROLLBACK_INCOMPLETE + exact surviving temp path",
                  !ok &&
                      !fs::exists(stgDest) &&
                      !fs::exists(midDest) &&
                      countDirEntries(dirA) == 0 &&
                      !capturedStagedPath.empty() &&
                      fs::is_regular_file(capturedStagedPath) &&
                      err.find("ROLLBACK_INCOMPLETE") != std::string::npos &&
                      err.find("retained temp(s):") != std::string::npos &&
                      err.find(capturedStagedPath.string()) != std::string::npos);
        }
    }

    std::error_code ec;
    fs::remove_all(work, ec);
}

// Slice 3: CLI native .stg batch parity with the shared controller, fail-closed unused flags,
// and honest REJECTED / NOT_PUBLISHED status (never the structural-success label) on rejected attempts.
void testSlice3CliNativeBatchAndHonestStatus() {
    std::printf("\n[Slice 3] CLI Native .stg Batch Parity, Fail-Closed Flags & Honest Status\n");

    const fs::path work = makeTempWorkDir("slice3");
    const fs::path logDir = work / "logs";
    fs::create_directories(logDir);
    auto has = [](const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; };
    auto stgCount = [](const fs::path& dir) {
        size_t n = 0;
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) return n;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == ".stg") ++n;
        return n;
    };

    const fs::path cleanIn = work / "clean_in";
    fs::create_directories(cleanIn / "sub");
    fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), cleanIn / "StyleAlpha.sty");
    fs::copy_file(fixturePath("SYNTH_WALTZ_68.sty"), cleanIn / "StyleBeta.S547.STY");
    fs::copy_file(fixturePath("SYNTH_POP_SFF2.sty"), cleanIn / "sub" / "Nested.sty");

    // 1. Clean deterministic flat batch matches the controller byte-for-byte.
    const fs::path outA = work / "batch_a";
    const fs::path outB = work / "batch_b";
    const auto rA = runConvertCli({"--batch-dir", cleanIn.string(), "--format", "stg", "--dest", outA.string(), "--flat"}, logDir);
    const auto rB = runConvertCli({"--batch-dir", cleanIn.string(), "--native-stg", "--dest", outB.string(), "--flat"}, logDir);
    const std::string alphaA = slurpString(outA / "StyleAlpha.stg");
    const std::string betaA = slurpString(outA / "StyleBeta.S547.stg");
    CHECK("S3 batch: clean --flat batch exits 0 with exactly 2 validated flat <OriginalStem>.stg and honest counts",
          rA.exitCode == 0 && countDirEntries(outA) == 2 &&
              validateStgBytes(alphaA).ok() && validateStgBytes(betaA).ok() &&
              has(rA.stdoutText, "BATCH: total=2 succeeded=2 failed=0 blocked=0") &&
              has(rA.stdoutText, "MusicalGate=NOT_RUN") && has(rA.stdoutText, "NATIVE_SOUND_WRITE_HOLD=ACTIVE"));
    CHECK("S3 batch: --native-stg rerun is byte-identical (deterministic)",
          rB.exitCode == 0 && slurpString(outB / "StyleAlpha.stg") == alphaA &&
              slurpString(outB / "StyleBeta.S547.stg") == betaA);
    {
        const fs::path outCtl = work / "batch_ctl";
        StyleConverterController ctl;
        StyleConvertRequest req;
        req.source_path = cleanIn;
        req.output_dir = outCtl;
        req.batch_mode = true;
        req.flat_batch = true;
        req.output_format = ExportOutputFormat::NativePa5xStg;
        std::string err;
        const bool started = ctl.start(req, {}, &err);
        ctl.waitForCompletion();
        const auto snap = ctl.snapshot();
        CHECK("S3 batch: CLI batch output is byte-identical to the controller native batch",
              started && snap.ok && snap.batch_items.size() == 2u &&
                  slurpString(outCtl / "StyleAlpha.stg") == alphaA &&
                  slurpString(outCtl / "StyleBeta.S547.stg") == betaA);
    }

    // 2. Recursive discovery (default) includes nested styles; --flat excluded them above.
    const fs::path outRec = work / "batch_rec";
    const auto rRec = runConvertCli({"--batch-dir", cleanIn.string(), "--format", "stg", "--dest", outRec.string()}, logDir);
    CHECK("S3 batch: default recursive discovery publishes nested Nested.stg flat; --flat does not",
          rRec.exitCode == 0 && countDirEntries(outRec) == 3 && validateStgBytes(slurpString(outRec / "Nested.stg")).ok() &&
              !fs::exists(outA / "Nested.stg"));

    // 3. Colliding stems: refused before any write; existing outputs untouched even with --overwrite.
    {
        const fs::path dupIn = work / "dup_in";
        fs::create_directories(dupIn / "a");
        fs::create_directories(dupIn / "b");
        fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), dupIn / "a" / "Dup.sty");
        fs::copy_file(fixturePath("SYNTH_POP_SFF2.sty"), dupIn / "b" / "DUP.sty");
        const fs::path dupOut = work / "dup_out";
        fs::create_directories(dupOut);
        const std::string kSentinel = "S3_DUP_SENTINEL";
        CHECK("S3 batch collision: seed existing Dup.stg sentinel", writeStringFile(dupOut / "Dup.stg", kSentinel));
        const auto r = runConvertCli({"--batch-dir", dupIn.string(), "--format", "stg", "--dest", dupOut.string(), "--overwrite"}, logDir);
        CHECK("S3 batch collision: colliding stems exit non-zero, zero partial overwrite, sentinel intact",
              r.exitCode != 0 && countDirEntries(dupOut) == 1 && slurpString(dupOut / "Dup.stg") == kSentinel &&
                  has(r.stdoutText, "REJECTED / NOT_PUBLISHED"));
    }

    // 4. Destination equal to / inside the source folder: refused, source folder unchanged.
    {
        const size_t before = countDirEntries(cleanIn);
        const auto rSame = runConvertCli({"--batch-dir", cleanIn.string(), "--format", "stg", "--dest", cleanIn.string()}, logDir);
        const auto rInside = runConvertCli({"--batch-dir", cleanIn.string(), "--format", "stg", "--dest", (cleanIn / "out").string()}, logDir);
        CHECK("S3 batch: destination equal to or inside the source folder fails closed with zero files written",
              rSame.exitCode == 1 && rInside.exitCode == 1 && countDirEntries(cleanIn) == before &&
                  !fs::exists(cleanIn / "out") && stgCount(cleanIn) == 0);
    }

    // 5. Bad templates: forbidden USERDK leaf blocks every item; a non-.stg template is refused up front.
    {
        std::string badTpl;
        const fs::path badTplPath = work / "bad_userdk.stg";
        CHECK("S3 batch template: build USERDK template",
              injectLeafInVar1Bass(alphaA, "USERDK_ref.xml", "<PARAMS bank=\"USERDK01\"/>", badTpl) &&
                  writeStringFile(badTplPath, badTpl));
        const fs::path outTpl = work / "batch_bad_tpl";
        const auto r = runConvertCli({"--batch-dir", cleanIn.string(), "--format", "stg", "--flat", "--stg-template",
                                      badTplPath.string(), "--dest", outTpl.string()}, logDir);
        CHECK("S3 batch template: forbidden template publishes ZERO .stg, reports blocked items, never structural success",
              r.exitCode != 0 && stgCount(outTpl) == 0 && countTempOrBackupFiles(outTpl) == 0 &&
                  has(r.stdoutText, "succeeded=0 failed=0 blocked=2") &&
                  has(r.stdoutText, "STATUS: REJECTED / NOT_PUBLISHED") &&
                  !has(r.stdoutText, "PUBLISHED (STRUCTURALLY VALID"));
        const fs::path txtTpl = work / "not_a_template.txt";
        writeStringFile(txtTpl, "x");
        const fs::path outTxt = work / "batch_txt_tpl";
        const auto rTxt = runConvertCli({"--batch-dir", cleanIn.string(), "--format", "stg", "--stg-template",
                                         txtTpl.string(), "--dest", outTxt.string()}, logDir);
        CHECK("S3 batch template: non-.stg template refused before any write",
              rTxt.exitCode == 1 && !fs::exists(outTxt));
    }

    // 6. Opt-in sidecars + per-item transactional rollback on a sidecar collision.
    {
        const fs::path outSide = work / "batch_side";
        const auto r = runConvertCli({"--batch-dir", cleanIn.string(), "--format", "stg", "--flat", "--dest", outSide.string(),
                                      "--diagnostic-midi", "--emit-resource-manifest"}, logDir);
        const std::string mid = slurpString(outSide / "StyleAlpha.diagnostic.mid");
        CHECK("S3 batch sidecars: opt-in sidecars written next to each .stg (6 files)",
              r.exitCode == 0 && countDirEntries(outSide) == 6 && slurpString(outSide / "StyleAlpha.stg") == alphaA &&
                  mid.size() >= 4 && std::memcmp(mid.data(), "MThd", 4) == 0 &&
                  has(slurpString(outSide / "StyleBeta.S547.resource_manifest.json"), "\"canEmitNativeStg\":true"));
        const fs::path outDefault = work / "batch_nosidecar";
        runConvertCli({"--batch-dir", cleanIn.string(), "--format", "stg", "--flat", "--dest", outDefault.string()}, logDir);
        CHECK("S3 batch sidecars: default OFF writes .stg only", countDirEntries(outDefault) == 2);

        const fs::path outRb = work / "batch_rollback";
        fs::create_directories(outRb / "StyleAlpha.diagnostic.mid");   // directory collision on the sidecar
        const std::string kSentinel = "S3_ROLLBACK_SENTINEL";
        CHECK("S3 batch rollback: seed existing StyleAlpha.stg sentinel", writeStringFile(outRb / "StyleAlpha.stg", kSentinel));
        const auto rRb = runConvertCli({"--batch-dir", cleanIn.string(), "--format", "stg", "--flat", "--dest", outRb.string(),
                                        "--overwrite", "--diagnostic-midi"}, logDir);
        CHECK("S3 batch rollback: colliding item rolls back (sentinel intact, zero temps), other item published, exit non-zero",
              rRb.exitCode != 0 && slurpString(outRb / "StyleAlpha.stg") == kSentinel &&
                  fs::is_directory(outRb / "StyleAlpha.diagnostic.mid") && countTempOrBackupFiles(outRb) == 0 &&
                  slurpString(outRb / "StyleBeta.S547.stg") == betaA &&
                  fs::is_regular_file(outRb / "StyleBeta.S547.diagnostic.mid") &&
                  has(rRb.stdoutText, "succeeded=1 failed=1 blocked=0"));
    }

    // 7. Mixed valid + invalid: honest per-item report, non-zero exit, valid outputs intact, invalid writes nothing.
    {
        const fs::path mixIn = work / "mix_in";
        fs::create_directories(mixIn);
        fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), mixIn / "StyleAlpha.sty");
        writeStringFile(mixIn / "Broken.sty", "not a style");
        const fs::path outMix = work / "batch_mix";
        const auto r = runConvertCli({"--batch-dir", mixIn.string(), "--format", "stg", "--dest", outMix.string()}, logDir);
        CHECK("S3 batch mixed: exit non-zero, valid .stg intact, Broken writes zero files, per-item honest lines",
              r.exitCode != 0 && countDirEntries(outMix) == 1 && slurpString(outMix / "StyleAlpha.stg") == alphaA &&
                  !fs::exists(outMix / "Broken.stg") &&
                  has(r.stdoutText, "ITEM Broken.sty -> Broken.stg: FAILED / NOT_PUBLISHED") &&
                  has(r.stdoutText, "ITEM StyleAlpha.sty -> StyleAlpha.stg: PUBLISHED") &&
                  has(r.stdoutText, "succeeded=1 failed=1 blocked=0"));

        const fs::path emptyIn = work / "empty_in";
        fs::create_directories(emptyIn);
        const fs::path outEmpty = work / "batch_empty";
        const auto rEmpty = runConvertCli({"--batch-dir", emptyIn.string(), "--format", "stg", "--dest", outEmpty.string()}, logDir);
        CHECK("S3 batch: empty batch exits non-zero with zero .stg", rEmpty.exitCode != 0 && stgCount(outEmpty) == 0);
    }

    // 8. Unsupported options in native batch mode fail closed before any write.
    for (const std::vector<std::string>& extra : std::vector<std::vector<std::string>>{
             {"--sound-map", (work / "x.map").string()}, {"--diagnostic-export", "--diagnostic-dir", (work / "dd").string()},
             {"--p5-mode", "adapt"}, {"--mode", "enhance"}, {"--input", (cleanIn / "StyleAlpha.sty").string()},
             {"--drum-remap", "off"}}) {
        const fs::path outRej = work / "batch_rej";
        std::vector<std::string> args = {"--batch-dir", cleanIn.string(), "--format", "stg", "--dest", outRej.string()};
        args.insert(args.end(), extra.begin(), extra.end());
        const auto r = runConvertCli(args, logDir);
        CHECK(("S3 batch flags: " + extra.front() + " rejected fail-closed with zero files").c_str(),
              r.exitCode == 1 && !fs::exists(outRej) && !fs::exists(work / "dd") && has(r.stderrText, "invalid flags"));
    }

    // 9. Pre-NF-06 UserBankRejected (sound-map User bank) never prints the structural-success label or fake counts.
    {
        const fs::path userMap = work / "user_bank.map";
        writeStringFile(userMap, "acc1 121 64 1\n");
        const fs::path outUb = work / "out_user_bank";
        const auto r = runConvertCli({(cleanIn / "StyleAlpha.sty").string(), "--format", "stg", "--dest", outUb.string(),
                                      "--sound-map", userMap.string()}, logDir);
        const std::string all = r.stdoutText + r.stderrText;
        CHECK("S3 honest status: pre-NF-06 UserBankRejected exits 2, zero files, REJECTED / NOT_PUBLISHED, nf06Executed=false",
              r.exitCode == 2 && !fs::exists(outUb) && has(r.stderrText, "[UserBankRejected]") &&
                  has(r.stderrText, "REJECTED / NOT_PUBLISHED") &&
                  has(r.stderrText, "nf06Executed=false (not reached") &&
                  !has(all, "STRUCTURALLY VALID") && !has(all, "activeTracks=0"));

        const fs::path badDrumMap = work / "bad_drum.map";
        writeStringFile(badDrumMap, "drum 120 1 127\n");
        const fs::path outBd = work / "out_bad_drum";
        const auto rBd = runConvertCli({(cleanIn / "StyleAlpha.sty").string(), "--format", "stg", "--dest", outBd.string(),
                                        "--sound-map", badDrumMap.string()}, logDir);
        CHECK("S3 honest status: NF-06-reached rejection reports measured counts (nf06Executed=true), never structural success",
              rBd.exitCode == 2 && !fs::exists(outBd) && has(rBd.stderrText, "nf06Executed=true") &&
                  has(rBd.stderrText, "REJECTED / NOT_PUBLISHED") && !has(rBd.stderrText, "STRUCTURALLY VALID"));
    }

    // 10. Controller single-file rejection: banner/label/summary say REJECTED / NOT_PUBLISHED.
    {
        std::string badTpl;
        const fs::path badTplPath = work / "bad_userdk_ctl.stg";
        injectLeafInVar1Bass(alphaA, "USERDK_ref.xml", "<PARAMS bank=\"USERDK01\"/>", badTpl);
        writeStringFile(badTplPath, badTpl);
        const fs::path outCtl = work / "ctl_rejected";
        StyleConverterController ctl;
        StyleConvertRequest req;
        req.source_path = cleanIn / "StyleAlpha.sty";
        req.output_dir = outCtl;
        req.output_format = ExportOutputFormat::NativePa5xStg;
        req.stg_template_path = badTplPath;
        std::string err;
        const bool started = ctl.start(req, {}, &err);
        ctl.waitForCompletion();
        const auto snap = ctl.snapshot();
        CHECK("S3 honest status: controller rejected native export never carries the structural-success label",
              started && snap.finished && !snap.ok && snap.status == ExportStatus::Rejected &&
                  snap.epistemic_label == "REJECTED / NOT_PUBLISHED" &&
                  has(snap.status_banner, "REJECTED / NOT_PUBLISHED") && !has(snap.status_banner, "STRUCTURALLY VALID") &&
                  !has(snap.summary_report_text, "STRUCTURALLY VALID") &&
                  has(snap.summary_report_text, "Musical Acceptance Gate") &&
                  snap.nf06_executed && stgCount(outCtl) == 0);
    }

    std::error_code ec;
    fs::remove_all(work, ec);
}

// Round-1 review regressions (Codex): source-alias guard, filesystem name aliases, safe UTF-8 leaves,
// honest labels on rejected/cancelled states, per-item NF-06 evidence, ROLLBACK_INCOMPLETE status,
// and fail-closed incomplete discovery.
void testSlice3Round1ReviewRegressions() {
    std::printf("\n[Slice 3 R1] Review Regressions (aliases, labels, evidence, rollback, discovery)\n");

    const fs::path work = makeTempWorkDir("s3r1");
    const fs::path logDir = work / "logs";
    fs::create_directories(logDir);
    auto has = [](const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; };
    auto stgCount = [](const fs::path& dir) {
        size_t n = 0;
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) return n;
        for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == ".stg") ++n;
        return n;
    };
    // Case-insensitive volume? (APFS default) — alias checks only apply there.
    const fs::path ciProbe = work / "CaseProbe";
    fs::create_directories(ciProbe);
    std::error_code ciEc;
    const bool caseInsensitive = fs::exists(work / "caseprobe", ciEc) && !ciEc;

    // P1-1: destination under an alternate-cased alias of the source folder is refused.
    {
        const fs::path src = work / "SrcAlias";
        fs::create_directories(src);
        fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), src / "StyleAlpha.sty");
        const fs::path aliasDest = work / "srcalias" / "out";
        const auto r = runConvertCli({"--batch-dir", src.string(), "--format", "stg", "--dest", aliasDest.string()}, logDir);
        CHECK("R1 P1-1: batch dest inside a case alias of the source folder is refused with zero files",
              !caseInsensitive || (r.exitCode == 1 && stgCount(src) == 0 && countDirEntries(src) == 1 &&
                                   has(r.stderrText, "source")));
    }

    // P1-2: non-ASCII case aliases (Étoile / étoile) can never both report published.
    {
        const fs::path src = work / "uni_in";
        fs::create_directories(src / "a");
        fs::create_directories(src / "b");
        fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), src / "a" / "\xC3\x89toile.sty");
        fs::copy_file(fixturePath("SYNTH_POP_SFF2.sty"), src / "b" / "\xC3\xA9toile.sty");
        const fs::path out = work / "uni_out";
        const auto r = runConvertCli({"--batch-dir", src.string(), "--format", "stg", "--dest", out.string(), "--overwrite"}, logDir);
        if (caseInsensitive) {
            CHECK("R1 P1-2: non-ASCII case-alias outputs refused before any write (zero .stg, overwrite on)",
                  r.exitCode != 0 && stgCount(out) == 0 && countDirEntries(out) == 0 &&
                      has(r.stderrText, "same file name on the destination volume"));
        } else {
            CHECK("R1 P1-2: case-sensitive volume publishes both distinct names",
                  r.exitCode == 0 && stgCount(out) == 2);
        }
    }

    // P2-4: safe UTF-8 and double-dot names export in batch exactly as they do singly.
    {
        const fs::path src = work / "names_in";
        fs::create_directories(src);
        fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), src / "\xE5\xA4\x9C.sty");
        fs::copy_file(fixturePath("SYNTH_POP_SFF2.sty"), src / "Song..Live.sty");
        const fs::path out = work / "names_out";
        const auto r = runConvertCli({"--batch-dir", src.string(), "--format", "stg", "--dest", out.string()}, logDir);
        CHECK("R1 P2-4: batch publishes 夜.stg and Song..Live.stg",
              r.exitCode == 0 && validateStgBytes(slurpString(out / "\xE5\xA4\x9C.stg")).ok() &&
                  validateStgBytes(slurpString(out / "Song..Live.stg")).ok() && countDirEntries(out) == 2);

        StyleConverterController ctl;
        StyleConvertRequest req;
        req.source_path = src;
        req.output_dir = work / "names_out_diag";
        req.batch_mode = true;
        req.output_format = ExportOutputFormat::NativePa5xStg;
        req.diagnostic_export = true;
        req.diagnostic_dir = work / "names_diag";
        std::string err;
        const bool started = ctl.start(req, {}, &err);
        ctl.waitForCompletion();
        const auto snap = ctl.snapshot();
        bool manifestsExist = snap.batch_items.size() == 2u;
        for (const auto& it : snap.batch_items)
            manifestsExist = manifestsExist && !it.manifest_relative_path.empty() &&
                             fs::is_regular_file(req.diagnostic_dir / it.manifest_relative_path);
        CHECK("R1 P2-4: diagnostic subfolders use sanitized/fallback names only for diagnostics",
              started && snap.ok && snap.batch_succeeded == 2u && manifestsExist);
    }

    // P2-5: preflight refusal and cancellation never carry the structural-success label.
    {
        const fs::path src = work / "SrcAlias";
        StyleConverterController ctl;
        StyleConvertRequest req;
        req.source_path = src;
        req.output_dir = src / "inside";
        req.batch_mode = true;
        req.output_format = ExportOutputFormat::NativePa5xStg;
        std::string err;
        const bool started = ctl.start(req, {}, &err);
        const auto snap = ctl.snapshot();
        CHECK("R1 P2-5: native preflight refusal is labelled REJECTED / NOT_PUBLISHED",
              !started && snap.epistemic_label == kNativeLabelRejected &&
                  !has(snap.status_banner, "STRUCTURALLY VALID"));

        StyleConverterController ctl2;
        StyleConvertRequest req2;
        req2.source_path = src / "StyleAlpha.sty";
        req2.output_dir = work / "cancel_out";
        req2.output_format = ExportOutputFormat::NativePa5xStg;
        StyleConverterController* c2 = &ctl2;
        const bool started2 = ctl2.start(req2, [c2]() { c2->cancel(); }, &err);   // cancel at the first progress update
        ctl2.waitForCompletion();
        const auto snap2 = ctl2.snapshot();
        CHECK("R1 P2-5: cancelled native job is labelled CANCELLED and writes nothing",
              started2 && snap2.cancelled && !snap2.ok && snap2.epistemic_label == kNativeLabelCancelled &&
                  !has(snap2.status_banner, "STRUCTURALLY VALID") && stgCount(work / "cancel_out") == 0);
    }

    // P2-6: per-item NF-06 evidence in batch results and CLI output.
    {
        const fs::path src = work / "ev_in";
        fs::create_directories(src);
        fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), src / "Good.sty");
        writeStringFile(src / "Broken.sty", "not a style");
        std::string tpl;
        const std::string base = slurpString(work / "names_out" / "Song..Live.stg");
        const fs::path badTpl = work / "ev_userdk.stg";
        CHECK("R1 P2-6: build USERDK template",
              injectLeafInVar1Bass(base, "USERDK_ref.xml", "<PARAMS bank=\"USERDK01\"/>", tpl) && writeStringFile(badTpl, tpl));
        const fs::path out = work / "ev_out";
        const auto r = runConvertCli({"--batch-dir", src.string(), "--format", "stg", "--dest", out.string(),
                                      "--stg-template", badTpl.string()}, logDir);
        CHECK("R1 P2-6: CLI prints per-item nf06Executed (true for the gate block, false for the import failure)",
              r.exitCode != 0 && stgCount(out) == 0 &&
                  has(r.stdoutText, "ITEM Good.sty -> Good.stg: BLOCKED / NOT_PUBLISHED nf06Executed=true code=") &&
                  has(r.stdoutText, "ITEM Broken.sty -> Broken.stg: FAILED / NOT_PUBLISHED nf06Executed=false (not reached)") &&
                  has(r.stdoutText, "nf06Executed=true\n") && has(r.stdoutText, "STATUS: REJECTED / NOT_PUBLISHED"));

        StyleConverterController ctl;
        StyleConvertRequest req;
        req.source_path = src;
        req.output_dir = work / "ev_out_ctl";
        req.batch_mode = true;
        req.output_format = ExportOutputFormat::NativePa5xStg;
        req.stg_template_path = badTpl;
        std::string err;
        ctl.start(req, {}, &err);
        ctl.waitForCompletion();
        const auto snap = ctl.snapshot();
        CHECK("R1 P2-6/P2-5: controller carries per-item evidence, aggregate nf06_executed, and no structural label",
              snap.batch_items.size() == 2u && snap.batch_item_evidence.size() == 2u &&
                  !snap.batch_item_evidence[0].nf06_executed &&                    // Broken.sty (sorted first)
                  snap.batch_item_evidence[1].nf06_executed &&
                  !snap.batch_item_evidence[1].native_error_code.empty() && snap.nf06_executed &&
                  snap.epistemic_label == kNativeLabelRejected &&
                  has(snap.batch_summary_text, "NATIVE_PA5X_STG_REJECTED_NOT_PUBLISHED") &&
                  !has(snap.batch_summary_text, "STRUCTURALLY_VALID"));
    }

    // P2-7: an incomplete rollback is reported as FAILED / ROLLBACK_INCOMPLETE, never NOT_PUBLISHED.
    {
        conv_detail::TransactionalPublishHooks hooks;
        hooks.injectCommitError = [](size_t index, const fs::path&) {
            return index == 1u ? std::string("INJECTED_COMMIT_FAILURE") : std::string();
        };
        hooks.injectRollbackError = [](const fs::path&, const fs::path&) { return std::string("INJECTED_ROLLBACK_FAILURE"); };

        StyleConverterController ctl;
        ctl.setPublishHooksForTesting(hooks);
        StyleConvertRequest req;
        req.source_path = work / "SrcAlias" / "StyleAlpha.sty";
        req.output_dir = work / "rb_single";
        req.output_format = ExportOutputFormat::NativePa5xStg;
        req.emit_diagnostic_midi = true;
        std::string err;
        ctl.start(req, {}, &err);
        ctl.waitForCompletion();
        const auto snap = ctl.snapshot();
        CHECK("R1 P2-7: single-file incomplete rollback is FAILED / ROLLBACK_INCOMPLETE with retained details",
              !snap.ok && snap.rollback_incomplete && snap.epistemic_label == kNativeLabelRollbackIncomplete &&
                  has(snap.status_banner, "FAILED / ROLLBACK_INCOMPLETE") && has(snap.error, "ROLLBACK_INCOMPLETE") &&
                  has(snap.summary_report_text, "FAILED / ROLLBACK_INCOMPLETE") &&
                  !has(snap.summary_report_text, "NOT_PUBLISHED"));

        StyleConverterController ctlB;
        ctlB.setPublishHooksForTesting(hooks);
        StyleConvertRequest reqB;
        reqB.source_path = work / "SrcAlias";
        reqB.output_dir = work / "rb_batch";
        reqB.batch_mode = true;
        reqB.output_format = ExportOutputFormat::NativePa5xStg;
        reqB.emit_diagnostic_midi = true;
        ctlB.start(reqB, {}, &err);
        ctlB.waitForCompletion();
        const auto snapB = ctlB.snapshot();
        CHECK("R1 P2-7: batch incomplete rollback is carried per item and in the aggregate label",
              !snapB.ok && snapB.batch_item_evidence.size() == 1u && snapB.batch_item_evidence[0].rollback_incomplete &&
                  snapB.rollback_incomplete && snapB.epistemic_label == kNativeLabelRollbackIncomplete &&
                  has(snapB.batch_summary_text, "NATIVE_PA5X_STG_FAILED_ROLLBACK_INCOMPLETE"));
    }

    // P2-8: an unreadable subfolder makes discovery incomplete -> batch refused, zero files written.
    if (::geteuid() != 0) {
        const fs::path src = work / "perm_in";
        const fs::path locked = src / "locked";
        fs::create_directories(locked);
        fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), src / "Visible.sty");
        fs::copy_file(fixturePath("SYNTH_POP_SFF2.sty"), locked / "Hidden.sty");
        struct PermRestore {   // RAII: always restore so cleanup can remove the folder
            fs::path p;
            ~PermRestore() { std::error_code e; fs::permissions(p, fs::perms::owner_all, fs::perm_options::replace, e); }
        } restore{locked};
        fs::permissions(locked, fs::perms::none, fs::perm_options::replace);
        const fs::path out = work / "perm_out";
        const auto r = runConvertCli({"--batch-dir", src.string(), "--format", "stg", "--dest", out.string()}, logDir);
        CHECK("R1 P2-8: unreadable subfolder refuses the batch (non-zero, zero .stg, discovery incomplete reported)",
              r.exitCode != 0 && stgCount(out) == 0 && has(r.stderrText, "discovery incomplete"));
        const fs::path outFlat = work / "perm_out_flat";
        const auto rFlat = runConvertCli({"--batch-dir", src.string(), "--format", "stg", "--dest", outFlat.string(), "--flat"}, logDir);
        CHECK("R1 P2-8: --flat does not descend, so the readable top level still exports",
              rFlat.exitCode == 0 && stgCount(outFlat) == 1);
    }

    std::error_code ec;
    fs::remove_all(work, ec);
}

void testSlice3Round2ReviewRegressions() {
    std::printf("\n[Slice 3 R2] Review Regressions (probe, slugs, scrub, cancel, hooks, rollback outcome, discovery)\n");

    const fs::path work = makeTempWorkDir("s3r2");
    const fs::path logDir = work / "logs";
    fs::create_directories(logDir);
    auto has = [](const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; };
    auto stgCount = [](const fs::path& dir) {
        size_t n = 0;
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) return n;
        for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == ".stg") ++n;
        return n;
    };
    // True if any regular file under dir contains needle.
    auto anyFileHas = [](const fs::path& dir, const char* needle) {
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) return false;
        for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_regular_file() && slurpString(it->path()).find(needle) != std::string::npos) return true;
        }
        return false;
    };
    const fs::path ciProbe = work / "CaseProbe";
    fs::create_directories(ciProbe);
    std::error_code ciEc;
    const bool caseInsensitive = fs::exists(work / "caseprobe", ciEc) && !ciEc;

    // P2-1: the name probe only ever removes its own private scratch entries.
    {
        const fs::path dest = work / "probe_dest";
        fs::create_directories(dest);
        writeStringFile(dest / ".aiarr_name_probe_keep", "sibling");
        std::string err;
        const bool okDistinct = conv_detail::probeDestinationNameAliases(dest, {"a.stg", "b.stg"}, err);
        CHECK("R2 P2-1: distinct names pass and only the sibling remains",
              okDistinct && err.empty() && countDirEntries(dest) == 1 &&
                  slurpString(dest / ".aiarr_name_probe_keep") == "sibling");
        err.clear();
        const bool okFail = conv_detail::probeDestinationNameAliases(dest, {"a.stg", "missing_dir/b.stg"}, err);
        CHECK("R2 P2-1: a failed probe create still removes its scratch dir (sibling untouched)",
              !okFail && has(err, "cannot probe output name") && countDirEntries(dest) == 1 &&
                  slurpString(dest / ".aiarr_name_probe_keep") == "sibling");
        if (caseInsensitive) {
            err.clear();
            const bool okAlias = conv_detail::probeDestinationNameAliases(dest, {"Song.stg", "song.stg"}, err);
            CHECK("R2 P2-1: case alias detected, names the colliding pair, scratch removed",
                  !okAlias && has(err, "'Song.stg' and 'song.stg'") && countDirEntries(dest) == 1);
        }
        if (::geteuid() != 0) {
            const fs::path ro = work / "probe_ro";
            fs::create_directories(ro);
            struct PermRestore {
                fs::path p;
                ~PermRestore() { std::error_code e; fs::permissions(p, fs::perms::owner_all, fs::perm_options::replace, e); }
            } restore{ro};
            fs::permissions(ro, fs::perms::owner_read | fs::perms::owner_exec, fs::perm_options::replace);
            err.clear();
            CHECK("R2 P2-1: unwritable destination refuses the probe without creating anything",
                  !conv_detail::probeDestinationNameAliases(ro, {"a.stg"}, err) && has(err, "name-probe folder") &&
                      countDirEntries(ro) == 0);
        }
    }

    // Reference 4/4 template built from a published structural export.
    const fs::path tplDir = work / "tpl";
    const auto rTpl = runConvertCli({fixturePath("SYNTH_FULL_SFF2.sty").string(), "--format", "stg", "--dest", tplDir.string()}, logDir);
    const fs::path tpl44 = tplDir / "SYNTH_FULL_SFF2.stg";
    CHECK("R2 setup: 4/4 template exported", rTpl.exitCode == 0 && fs::is_regular_file(tpl44));

    // P2-3: diagnostic folder names are unique case-insensitively.
    {
        const fs::path src = work / "slug_in";
        fs::create_directories(src);
        fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), src / "A!.sty");
        fs::copy_file(fixturePath("SYNTH_POP_SFF2.sty"), src / "a+.sty");
        StyleConverterController ctl;
        StyleConvertRequest req;
        req.source_path = src;
        req.output_dir = work / "slug_out";
        req.batch_mode = true;
        req.output_format = ExportOutputFormat::NativePa5xStg;
        req.diagnostic_export = true;
        req.diagnostic_dir = work / "slug_diag";
        std::string err;
        const bool started = ctl.start(req, {}, &err);
        ctl.waitForCompletion();
        const auto snap = ctl.snapshot();
        std::set<std::string> folded;
        bool manifestsOk = snap.batch_items.size() == 2u;
        for (const auto& it : snap.batch_items) {
            const std::string m = it.manifest_relative_path;
            manifestsOk = manifestsOk && it.ok && !m.empty() && fs::is_regular_file(req.diagnostic_dir / m);
            folded.insert(conv_detail::toLowerAscii(m.substr(0, m.find('/'))));
        }
        CHECK("R2 P2-3: A!.sty and a+.sty get distinct case-folded diagnostic folders, each with its own manifest",
              started && snap.ok && snap.batch_succeeded == 2u && folded.size() == 2u && manifestsOk);
    }

    // P2-4: a rejected template never surfaces the structural-success label anywhere.
    {
        const fs::path out = work / "meter_out";
        const fs::path diag = work / "meter_diag";
        const auto r = runConvertCli({fixturePath("SYNTH_WALTZ_68.sty").string(), "--format", "stg", "--stg-template",
                                      tpl44.string(), "--dest", out.string(), "--diagnostic-dir", diag.string(),
                                      "--diagnostic-midi", "--emit-resource-manifest"}, logDir);
        CHECK("R2 P2-4: CLI 6/8-vs-4/4 rejection has no STRUCTURALLY VALID in stdout/stderr/files",
              r.exitCode != 0 && stgCount(out) == 0 && !has(r.stdoutText, "STRUCTURALLY VALID") &&
                  !has(r.stderrText, "STRUCTURALLY VALID") && !anyFileHas(out, "STRUCTURALLY VALID") &&
                  !anyFileHas(diag, "STRUCTURALLY VALID"));

        StyleConverterController ctl;
        StyleConvertRequest req;
        req.source_path = fixturePath("SYNTH_WALTZ_68.sty");
        req.output_dir = work / "meter_ctl";
        req.output_format = ExportOutputFormat::NativePa5xStg;
        req.stg_template_path = tpl44;
        req.diagnostic_export = true;
        req.diagnostic_dir = work / "meter_ctl_diag";
        req.emit_resource_manifest = true;
        const auto s = ctl.exportNativeStg(req);
        const std::string all = s.status_banner + s.epistemic_label + s.summary_report_text + s.track_inspection_text +
                                s.mode_comparison_text + s.style_edit_sheet_text + s.resource_manifest_text +
                                s.template_compatibility_json + s.error;
        CHECK("R2 P2-4: controller 6/8-vs-4/4 rejection carries no STRUCTURALLY VALID in any report or file",
              !s.ok && s.epistemic_label == kNativeLabelRejected && !has(all, "STRUCTURALLY VALID") &&
                  !anyFileHas(req.output_dir, "STRUCTURALLY VALID") && !anyFileHas(req.diagnostic_dir, "STRUCTURALLY VALID"));

        const fs::path src = work / "meter_batch_in";
        fs::create_directories(src);
        fs::copy_file(fixturePath("SYNTH_WALTZ_68.sty"), src / "Waltz.sty");
        StyleConverterController ctlB;
        StyleConvertRequest reqB = req;
        reqB.source_path = src;
        reqB.output_dir = work / "meter_batch_out";
        reqB.batch_mode = true;
        reqB.diagnostic_dir = work / "meter_batch_diag";
        std::string err;
        ctlB.start(reqB, {}, &err);
        ctlB.waitForCompletion();
        const auto sb = ctlB.snapshot();
        CHECK("R2 P2-4: batch rejection of the 6/8 style carries no STRUCTURALLY VALID in reports or diagnostics",
              !sb.ok && sb.batch_succeeded == 0u && !has(sb.track_inspection_text + sb.summary_report_text +
                                                          sb.batch_summary_text + sb.status_banner, "STRUCTURALLY VALID") &&
                  !anyFileHas(reqB.diagnostic_dir, "STRUCTURALLY VALID"));
    }

    // P2-4: cancelling a batch after 1+ published items is CANCELLED in aggregate; item records stay intact.
    {
        const fs::path src = work / "pcancel_in";
        fs::create_directories(src);
        fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), src / "A.sty");
        fs::copy_file(fixturePath("SYNTH_POP_SFF2.sty"), src / "B.sty");
        fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), src / "C.sty");
        StyleConverterController ctl;
        StyleConverterController* c = &ctl;
        StyleConvertRequest req;
        req.source_path = src;
        req.output_dir = work / "pcancel_out";
        req.batch_mode = true;
        req.output_format = ExportOutputFormat::NativePa5xStg;
        req.diagnostic_export = true;
        req.diagnostic_dir = work / "pcancel_diag";
        std::string err;
        const bool started = ctl.start(req, [c]() { if (c->snapshot().current_index >= 2u) c->cancel(); }, &err);
        ctl.waitForCompletion();
        const auto snap = ctl.snapshot();
        CHECK("R2 P2-4: partial cancellation -> aggregate CANCELLED, first item still recorded as published",
              started && snap.cancelled && snap.batch_succeeded >= 1u && !snap.batch_items.empty() &&
                  snap.batch_items[0].ok && fs::is_regular_file(req.output_dir / "A.stg") &&
                  snap.epistemic_label == kNativeLabelCancelled && has(snap.status_banner, "CANCELLED") &&
                  !has(snap.status_banner, "STRUCTURALLY VALID") &&
                  has(snap.batch_summary_text, "NATIVE_PA5X_STG_CANCELLED") &&
                  !has(snap.batch_summary_text, "STRUCTURALLY_VALID_UNVERIFIED"));
    }

    // P2-5: publish hooks are frozen per run; changes while running are refused.
    {
        StyleConverterController ctl;
        StyleConverterController* c = &ctl;
        std::atomic<int> refused{0}, accepted{0};
        CHECK("R2 P2-5: hooks accepted while idle", ctl.setPublishHooksForTesting({}));
        StyleConvertRequest req;
        req.source_path = fixturePath("SYNTH_FULL_SFF2.sty");
        req.output_dir = work / "hooks_out";
        req.output_format = ExportOutputFormat::NativePa5xStg;
        std::string err;
        const bool started = ctl.start(req, [c, &refused, &accepted]() {
            conv_detail::TransactionalPublishHooks h;
            h.injectCommitError = [](size_t, const fs::path&) { return std::string("SHOULD_NOT_APPLY"); };
            (c->setPublishHooksForTesting(h) ? accepted : refused).fetch_add(1);
        }, &err);
        ctl.waitForCompletion();
        const auto snap = ctl.snapshot();
        CHECK("R2 P2-5: mid-run hook changes are refused and never reach the running publish",
              started && snap.ok && refused.load() >= 1 && stgCount(req.output_dir) == 1 &&
                  !has(snap.error, "SHOULD_NOT_APPLY"));
    }

    // P2-6: rollback status is structured: a file *named* ROLLBACK_INCOMPLETE never sets it.
    {
        const fs::path src = work / "rbname_in";
        fs::create_directories(src);
        fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), src / "ROLLBACK_INCOMPLETE.sty");
        const fs::path out = work / "rbname_out";
        fs::create_directories(out);
        writeStringFile(out / "ROLLBACK_INCOMPLETE.diagnostic.mid", "existing");
        StyleConverterController ctl;
        StyleConvertRequest req;
        req.source_path = src / "ROLLBACK_INCOMPLETE.sty";
        req.output_dir = out;
        req.output_format = ExportOutputFormat::NativePa5xStg;
        req.emit_diagnostic_midi = true;
        const auto s = ctl.exportNativeStg(req);
        CHECK("R2 P2-6: ROLLBACK_INCOMPLETE.sty publish refusal is REJECTED / NOT_PUBLISHED, not rollback-incomplete",
              !s.ok && has(s.error, "ROLLBACK_INCOMPLETE") && !s.rollback_incomplete && s.rollback_retained_paths.empty() &&
                  s.epistemic_label == kNativeLabelRejected && stgCount(out) == 0 &&
                  slurpString(out / "ROLLBACK_INCOMPLETE.diagnostic.mid") == "existing");

        const auto r = runConvertCli({(src / "ROLLBACK_INCOMPLETE.sty").string(), "--format", "stg", "--dest", out.string(),
                                      "--diagnostic-midi"}, logDir);
        CHECK("R2 P2-6: CLI reports the same refusal as REJECTED / NOT_PUBLISHED",
              r.exitCode != 0 && stgCount(out) == 0 && !has(r.stderrText, "Status: FAILED / ROLLBACK_INCOMPLETE") &&
                  has(r.stderrText, "REJECTED / NOT_PUBLISHED"));

        StyleConverterController ctlB;
        StyleConvertRequest reqB = req;
        reqB.source_path = src;
        reqB.batch_mode = true;
        std::string err;
        ctlB.start(reqB, {}, &err);
        ctlB.waitForCompletion();
        const auto sb = ctlB.snapshot();
        CHECK("R2 P2-6: batch item named ROLLBACK_INCOMPLETE is not flagged rollback-incomplete",
              !sb.ok && sb.batch_item_evidence.size() == 1u && !sb.batch_item_evidence[0].rollback_incomplete &&
                  !sb.rollback_incomplete && sb.epistemic_label == kNativeLabelRejected);

        // A genuine injected rollback failure must set the structured flag and list retained paths.
        conv_detail::TransactionalPublishHooks hooks;
        hooks.injectCommitError = [](size_t index, const fs::path&) {
            return index == 1u ? std::string("INJECTED_COMMIT_FAILURE") : std::string();
        };
        hooks.injectRollbackError = [](const fs::path&, const fs::path&) { return std::string("INJECTED_ROLLBACK_FAILURE"); };
        StyleConverterController ctlR;
        ctlR.setPublishHooksForTesting(hooks);
        StyleConvertRequest reqR;
        reqR.source_path = fixturePath("SYNTH_FULL_SFF2.sty");
        reqR.output_dir = work / "rbreal_out";
        reqR.output_format = ExportOutputFormat::NativePa5xStg;
        reqR.emit_diagnostic_midi = true;
        const bool startedR = ctlR.start(reqR, {}, &err);
        ctlR.waitForCompletion();
        const auto sr = ctlR.snapshot();
        CHECK("R2 P2-6: injected rollback failure sets rollback_incomplete with retained recovery paths",
              startedR && !sr.ok && sr.rollback_incomplete && !sr.rollback_retained_paths.empty() &&
                  sr.epistemic_label == kNativeLabelRollbackIncomplete);
    }

    // P2-7: a listable but non-searchable (0400) subfolder refuses discovery instead of being skipped.
    if (::geteuid() != 0) {
        const fs::path src = work / "r400_in";
        const fs::path locked = src / "listable";
        fs::create_directories(locked);
        fs::copy_file(fixturePath("SYNTH_FULL_SFF2.sty"), src / "Visible.sty");
        fs::copy_file(fixturePath("SYNTH_POP_SFF2.sty"), locked / "Nested.sty");
        struct PermRestore {
            fs::path p;
            ~PermRestore() { std::error_code e; fs::permissions(p, fs::perms::owner_all, fs::perm_options::replace, e); }
        } restore{locked};
        fs::permissions(locked, fs::perms::owner_read, fs::perm_options::replace);
        const fs::path out = work / "r400_out";
        const auto r = runConvertCli({"--batch-dir", src.string(), "--format", "stg", "--dest", out.string()}, logDir);
        CHECK("R2 P2-7: 0400 nested folder refuses the batch (non-zero, zero files, discovery incomplete)",
              r.exitCode != 0 && stgCount(out) == 0 && countDirEntries(out) == 0 &&
                  has(r.stderrText, "discovery incomplete"));
    }

    std::error_code ec;
    fs::remove_all(work, ec);
}

void testSlice3Round3ReviewRegressions() {
    std::printf("\n[Slice 3 R3] Review Regressions (probe entry identity, cancellation state)\n");
    const fs::path work = makeTempWorkDir("s3r3");
    auto has = [](const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; };
    auto makeEntry = [](int dfd, const char* name, conv_detail::ProbeEntry& pe) {
        const int fd = ::openat(dfd, name, O_WRONLY | O_CREAT | O_EXCL, 0600);
        struct stat st {};
        pe.name = name;
        pe.haveId = fd >= 0 && ::fstat(fd, &st) == 0;
        pe.dev = st.st_dev;
        pe.ino = st.st_ino;
        if (fd >= 0) ::close(fd);
        return pe.haveId;
    };

    // P2-1: an entry whose inode was replaced after creation is preserved and reported; verified ones are removed.
    {
        const fs::path probe = work / "probe_swap";
        fs::create_directories(probe);
        const int dfd = ::open(probe.c_str(), O_RDONLY | O_DIRECTORY);
        struct stat probeId {};
        ::fstat(dfd, &probeId);
        std::vector<conv_detail::ProbeEntry> created(2);
        const bool made = makeEntry(dfd, "a.stg", created[0]) && makeEntry(dfd, "b.stg", created[1]);
        writeStringFile(probe / "intruder.tmp", "not ours");   // exists alongside b.stg, so its inode differs
        fs::rename(probe / "intruder.tmp", probe / "b.stg");
        std::string cleanupErr;
        conv_detail::cleanupNameProbeEntries(dfd, probe.string(), probeId, created, cleanupErr);
        ::close(dfd);
        CHECK("R3 P2-1: replaced probe entry is preserved and surfaced; verified entry removed; scratch dir kept",
              made && !fs::exists(probe / "a.stg") && slurpString(probe / "b.stg") == "not ours" &&
                  has(cleanupErr, "unexpected entry") && has(cleanupErr, (probe / "b.stg").string().c_str()) &&
                  fs::is_directory(probe));
    }
    // P2-1: a moved/replaced scratch dir removes nothing and reports every tracked entry as uncertain residue.
    {
        const fs::path probe = work / "probe_dir_swap";
        fs::create_directories(probe);
        const int dfd = ::open(probe.c_str(), O_RDONLY | O_DIRECTORY);
        struct stat probeId {};
        ::fstat(dfd, &probeId);
        std::vector<conv_detail::ProbeEntry> created(1);
        const bool made = makeEntry(dfd, "a.stg", created[0]);
        fs::rename(probe, work / "probe_dir_moved");
        fs::create_directories(probe);
        writeStringFile(probe / "a.stg", "victim");
        std::string cleanupErr;
        conv_detail::cleanupNameProbeEntries(dfd, probe.string(), probeId, created, cleanupErr);
        ::close(dfd);
        CHECK("R3 P2-1: replaced scratch dir -> nothing removed, residue reported as uncertain",
              made && slurpString(probe / "a.stg") == "victim" && fs::exists(work / "probe_dir_moved" / "a.stg") &&
                  has(cleanupErr, "moved or replaced") && has(cleanupErr, (probe / "a.stg").string().c_str()));
    }
    // R4 P2-2: the wrapper never recommends removing a pathname whose identity no longer matches.
    {
        const fs::path dest = work / "probe_wrap_dir";
        fs::create_directories(dest);
        fs::path replaced;
        std::string err;
        const bool ok = conv_detail::probeDestinationNameAliases(dest, {"a.stg"}, err, [&](const std::string& probePath) {
            replaced = probePath;
            fs::rename(probePath, work / "probe_wrap_dir_moved");   // our scratch dir moves away...
            fs::create_directories(probePath);                     // ...and an unrelated folder takes its name
            writeStringFile(fs::path(probePath) / "a.stg", "unrelated");
        });
        CHECK("R4 P2-2: swapped scratch dir -> wrapper reports unverified former path, no manual-removal advice",
              !ok && has(err, "identity mismatch") && has(err, "unverified") && has(err, replaced.string().c_str()) &&
                  !has(err, "retained for manual removal") && slurpString(replaced / "a.stg") == "unrelated");

        const fs::path dest2 = work / "probe_wrap_entry";
        fs::create_directories(dest2);
        fs::path probe2;
        std::string err2;
        const bool ok2 = conv_detail::probeDestinationNameAliases(dest2, {"a.stg"}, err2, [&](const std::string& probePath) {
            probe2 = probePath;
            writeStringFile(fs::path(probePath) / "swap.tmp", "unrelated");
            fs::rename(fs::path(probePath) / "swap.tmp", fs::path(probePath) / "a.stg");
        });
        CHECK("R4 P2-2: swapped probe entry -> wrapper reports identity mismatch, no manual-removal advice, entry kept",
              !ok2 && has(err2, "identity mismatch") && !has(err2, "retained for manual removal") &&
                  slurpString(probe2 / "a.stg") == "unrelated");
    }
    // R5 P2-2: any cleanup failure (unowned contents, unverifiable entry) is reported neutrally, never as removal advice.
    {
        const fs::path dest = work / "probe_wrap_notempty";
        fs::create_directories(dest);
        fs::path probe;
        std::string err;
        const bool ok = conv_detail::probeDestinationNameAliases(dest, {"a.stg"}, err, [&](const std::string& probePath) {
            probe = probePath;
            writeStringFile(fs::path(probePath) / "sentinel.txt", "unowned");   // makes rmdir fail with ENOTEMPTY
        });
        CHECK("R5 P2-2 (ENOTEMPTY): unowned sentinel preserved; neutral 'unverified' wording, no manual-removal advice",
              !ok && slurpString(probe / "sentinel.txt") == "unowned" && !fs::exists(probe / "a.stg") &&
                  has(err, "probe cleanup incomplete") && has(err, "unverified") && has(err, "do not blindly remove") &&
                  !has(err, "retained for manual removal"));
    }
    if (::geteuid() != 0) {
        const fs::path dest = work / "probe_wrap_eacces";
        fs::create_directories(dest);
        fs::path probe;
        struct PermRestore {
            fs::path* p;
            ~PermRestore() {
                std::error_code e;
                if (!p->empty()) fs::permissions(*p, fs::perms::owner_all, fs::perm_options::replace, e);
            }
        } restore{&probe};
        std::string err;
        const bool ok = conv_detail::probeDestinationNameAliases(dest, {"a.stg"}, err, [&](const std::string& probePath) {
            probe = probePath;
            fs::permissions(probe, fs::perms::none, fs::perm_options::replace);   // entries can no longer be verified
        });
        CHECK("R5 P2-2 (EACCES): unverifiable scratch dir -> cleanup incomplete, no manual-removal advice",
              !ok && has(err, "probe cleanup incomplete") && has(err, "unverified") &&
                  !has(err, "retained for manual removal"));
    }
    // R6 P1-1: even with allowOverwrite, publishing never replaces an output published earlier in the same batch,
    // matched by file identity (a hard link stands in for a Windows 8.3 short-name alias).
    {
        StyleConverterController ctl;
        StyleConvertRequest req;
        req.source_path = fixturePath("SYNTH_FULL_SFF2.sty");
        req.output_dir = work / "r6_pub";
        req.output_format = ExportOutputFormat::NativePa5xStg;
        const auto s1 = ctl.exportNativeStg(req);
        const fs::path first = req.output_dir / "SYNTH_FULL_SFF2.stg";
        const std::string firstBytes = slurpString(first);
        const fs::path alias = req.output_dir / "OTHERN~1.stg";
        std::error_code lec;
        fs::create_hard_link(first, alias, lec);
        StyleConverterController ctl2;
        StyleConvertRequest req2 = req;
        req2.source_path = fixturePath("SYNTH_POP_SFF2.sty");
        req2.output_dir = work / "r6_pub2";
        const auto s2 = ctl2.exportNativeStg(req2);
        const std::string otherBytes = slurpString(req2.output_dir / "SYNTH_POP_SFF2.stg");
        auto spec = [&](const fs::path& dest) {
            conv_detail::PublishFileSpec sp;
            sp.dest = dest;
            sp.kind = conv_detail::PublishFileKind::NativeStg;
            sp.bytes.assign(otherBytes.begin(), otherBytes.end());
            return sp;
        };
        std::string errName, errAlias;
        const bool byName = conv_detail::publishFilesTransactional({spec(first)}, true, errName, {first});
        const bool byIdentity = !lec && !conv_detail::publishFilesTransactional({spec(alias)}, true, errAlias, {first});
        CHECK("R6 P1-1: allowOverwrite publish refuses an already-published batch output (by name and by file identity)",
              s1.ok && s2.ok && !otherBytes.empty() && otherBytes != firstBytes && !byName && byIdentity &&
                  has(errName, "already-published output") && has(errAlias, "already-published output") &&
                  slurpString(first) == firstBytes && slurpString(alias) == firstBytes);
    }
    // P2-1: the normal path still removes everything it created.
    {
        const fs::path dest = work / "probe_ok";
        fs::create_directories(dest);
        std::string err;
        CHECK("R3 P2-1: clean probe leaves the destination empty",
              conv_detail::probeDestinationNameAliases(dest, {"a.stg", "b.stg"}, err) && countDirEntries(dest) == 0);
    }

    // P2-2: a cancelled single-file run is finished + cancelled with no published output and no structural label.
    {
        StyleConverterController ctl;
        StyleConverterController* c = &ctl;
        StyleConvertRequest req;
        req.source_path = fixturePath("SYNTH_FULL_SFF2.sty");
        req.output_dir = work / "cancel_single";
        req.output_format = ExportOutputFormat::NativePa5xStg;
        std::string err;
        const bool started = ctl.start(req, [c]() { c->cancel(); }, &err);
        ctl.waitForCompletion();
        const auto s = ctl.snapshot();
        CHECK("R3 P2-2: cancelled single file -> finished, cancelled, no output path, CANCELLED label",
              started && s.finished && s.cancelled && !s.ok && s.output_stg_path.empty() &&
                  s.epistemic_label == kNativeLabelCancelled && !s.rollback_incomplete &&
                  !has(s.status_banner, "STRUCTURALLY VALID") && countDirEntries(req.output_dir) == 0);
    }

    std::error_code ec;
    fs::remove_all(work, ec);
}

} // namespace

int main() {
    testNf09UnifiedResolverAndBridge();
    testNf10CliNativeStgExport();
    testNf10GuiControllerNativeStgExport();
    testAuditP2ExclusiveStagingAndSymlinkSafety();
    testRound2AuditRegressions();
    testSlice3CliNativeBatchAndHonestStatus();
    testSlice3Round1ReviewRegressions();
    testSlice3Round2ReviewRegressions();
    testSlice3Round3ReviewRegressions();

    std::printf("\n=== NF-09 / NF-10 Native Export Integration Test Summary ===\n");
    std::printf("Passed: %d, Failed: %d\n", g_passes, g_failures);
    return g_failures == 0 ? 0 : 1;
}
