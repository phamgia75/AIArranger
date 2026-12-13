// aiarranger-style-bench: Offline Musical Quality Benchmark CLI (Track B Q1).
//
// Usage:
//   aiarranger-style-bench --input <style.sty> [--target-kst <Target.KST>] [--ppqn 384]
//                          [--break-policy <yamaha1bar|withhold>] [--json <out.json>] [--md <out.md>]
//   aiarranger-style-bench --input-dir <dir> [--ppqn 384]
//                          [--break-policy <yamaha1bar|withhold>] [--json <out.json>] [--md <out.md>]
//
// Epistemic boundary:
//   100% offline, deterministic, software-verified only (hardwareVerified: false, L3 = NotRun).
//   Never claims Pa5X hardware compatibility.

#include "exporters/korg/style_quality_bench.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <locale>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace ai_arranger::exporters::korg::bench;

namespace {

int usage() {
    std::cerr << "usage: aiarranger-style-bench (--input <file.sty> | --input-dir <dir>)\n"
                 "                              [--target-kst <Target.KST>] [--ppqn <N>]\n"
                 "                              [--break-policy <yamaha1bar|withhold>]\n"
                 "                              [--faithful-mapper | --reference-translator]\n"
                 "                              [--baseline-json <prev.json> [--fail-on-regression]]\n"
                 "                              [--json <out.json>] [--md <out.md>]\n";
    return 1;
}

bool writeText(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.close();
    if (!out) {
        std::cerr << "cannot write " << path << "\n";
        return false;
    }
    return true;
}

std::string appendJsonField(std::string jsonObj, const std::string& fieldName, const std::string& fieldValJson) {
    // Splice a top-level field right before the final closing '}' of a serialized JSON object.
    const size_t pos = jsonObj.rfind('}');
    if (pos == std::string::npos) return jsonObj;
    size_t prev = pos;
    while (prev > 0 && (jsonObj[prev - 1] == '\n' || jsonObj[prev - 1] == '\r' ||
                        jsonObj[prev - 1] == ' '  || jsonObj[prev - 1] == '\t')) {
        --prev;
    }
    std::string out;
    out.reserve(jsonObj.size() + fieldName.size() + fieldValJson.size() + 16);
    out.append(jsonObj, 0, prev);
    out += ",\n  \"" + fieldName + "\": " + fieldValJson + "\n}\n";
    return out;
}

std::string batchToJson(const std::vector<BenchResult>& results,
                        const BaselineComparison* cmp = nullptr,
                        const std::string& baselinePath = "") {
    using detail::fmtNum;
    using detail::jsonEscape;
    const CorpusSummary cs = computeCorpusSummary(results);
    auto optAgg = [](uint32_t cnt, double v) -> std::string {
        return cnt > 0 ? fmtNum(v, 2) : "null";
    };
    static constexpr const char* kKeys[6] = {"M1", "M2", "M3", "M4", "M5", "M6"};
    uint32_t totalNaExclusions = 0;
    for (uint32_t c : cs.naExcludedCounts) totalNaExclusions += c;

    std::ostringstream o;
    o.imbue(std::locale::classic());
    o << "{\n";
    o << "  \"schema\": \"" << kSchemaId << "\",\n";
    o << "  \"statusTaxonomy\": [\"PASS\", \"FAIL\", \"UNSUPPORTED\", \"N/A\", \"NOT_TESTED\"],\n";
    o << "  \"hardwareVerified\": false,\n";
    o << "  \"l3Status\": \"" << benchStatusToString(cs.l3Status) << "\",\n";
    o << "  \"label\": \"" << (cs.allStructuralValid ? kValidLabel : kInvalidLabel) << "\",\n";
    o << "  \"weights\": { \"M1\": 0.25, \"M2\": 0.20, \"M3\": 0.15, \"M4\": 0.15, \"M5\": 0.12, \"M6\": 0.13 },\n";
    o << "  \"fixtureCount\": " << cs.fixtureCount << ",\n";
    o << "  \"allStructuralValid\": " << (cs.allStructuralValid ? "true" : "false") << ",\n";
    o << "  \"meanScores\": {\n";
    o << "    \"composite\": " << fmtNum(cs.meanComposite, 2) << ",\n";
    for (size_t i = 0; i < 6; ++i) {
        o << "    \"" << kKeys[i] << "\": " << optAgg(cs.evaluatedDimensionCounts[i], cs.meanDimensions[i])
          << (i < 5 ? ",\n" : "\n");
    }
    o << "  },\n";
    o << "  \"corpusSummary\": {\n";
    o << "    \"fixtureCount\": " << cs.fixtureCount << ",\n";
    o << "    \"statusTaxonomy\": [\"PASS\", \"FAIL\", \"UNSUPPORTED\", \"N/A\", \"NOT_TESTED\"],\n";
    o << "    \"l3Status\": \"" << benchStatusToString(cs.l3Status) << "\",\n";
    o << "    \"targetKstSummary\": { \"pass\": " << cs.targetKstPassCount
      << ", \"fail\": " << cs.targetKstFailCount
      << ", \"notTested\": " << cs.targetKstNotTestedCount << " },\n";
    o << "    \"gradeCounts\": { \"pass\": " << cs.passCount
      << ", \"warn\": " << cs.warnCount
      << ", \"fail\": " << cs.failCount << " },\n";
    o << "    \"coverage\": {\n";
    o << "      \"fixtureCount\": " << cs.fixtureCount << ",\n";
    for (size_t i = 0; i < 6; ++i) {
        o << "      \"" << kKeys[i] << "\": { \"evaluated\": " << cs.evaluatedDimensionCounts[i]
          << ", \"na\": " << cs.naExcludedCounts[i]
          << ", \"activeTorture\": " << cs.activeDimensionCounts[i]
          << ", \"pass\": " << cs.dimPassCounts[i]
          << ", \"fail\": " << cs.dimFailCounts[i] << " }"
          << (i < 5 ? ",\n" : "\n");
    }
    o << "    },\n";
    o << "    \"naExclusions\": { \"total\": " << totalNaExclusions
      << ", \"M1\": " << cs.naExcludedCounts[0]
      << ", \"M2\": " << cs.naExcludedCounts[1]
      << ", \"M3\": " << cs.naExcludedCounts[2]
      << ", \"M4\": " << cs.naExcludedCounts[3]
      << ", \"M5\": " << cs.naExcludedCounts[4]
      << ", \"M6\": " << cs.naExcludedCounts[5] << " },\n";
    o << "    \"meanComposite\": " << fmtNum(cs.meanComposite, 2) << ",\n";
    o << "    \"minComposite\": " << fmtNum(cs.minComposite, 2) << ",\n";
    o << "    \"evaluatedDimensionMeans\": { \"M1\": " << optAgg(cs.evaluatedDimensionCounts[0], cs.meanDimensions[0])
      << ", \"M2\": " << optAgg(cs.evaluatedDimensionCounts[1], cs.meanDimensions[1])
      << ", \"M3\": " << optAgg(cs.evaluatedDimensionCounts[2], cs.meanDimensions[2])
      << ", \"M4\": " << optAgg(cs.evaluatedDimensionCounts[3], cs.meanDimensions[3])
      << ", \"M5\": " << optAgg(cs.evaluatedDimensionCounts[4], cs.meanDimensions[4])
      << ", \"M6\": " << optAgg(cs.evaluatedDimensionCounts[5], cs.meanDimensions[5]) << " },\n";
    o << "    \"minDimensionScores\": { \"M1\": " << optAgg(cs.evaluatedDimensionCounts[0], cs.minDimensionScores[0])
      << ", \"M2\": " << optAgg(cs.evaluatedDimensionCounts[1], cs.minDimensionScores[1])
      << ", \"M3\": " << optAgg(cs.evaluatedDimensionCounts[2], cs.minDimensionScores[2])
      << ", \"M4\": " << optAgg(cs.evaluatedDimensionCounts[3], cs.minDimensionScores[3])
      << ", \"M5\": " << optAgg(cs.evaluatedDimensionCounts[4], cs.minDimensionScores[4])
      << ", \"M6\": " << optAgg(cs.evaluatedDimensionCounts[5], cs.minDimensionScores[5]) << " },\n";
    o << "    \"activeDimensionMeans\": { \"M1\": " << optAgg(cs.activeDimensionCounts[0], cs.activeDimensionMeans[0])
      << ", \"M2\": " << optAgg(cs.activeDimensionCounts[1], cs.activeDimensionMeans[1])
      << ", \"M3\": " << optAgg(cs.activeDimensionCounts[2], cs.activeDimensionMeans[2])
      << ", \"M4\": " << optAgg(cs.activeDimensionCounts[3], cs.activeDimensionMeans[3])
      << ", \"M5\": " << optAgg(cs.activeDimensionCounts[4], cs.activeDimensionMeans[4])
      << ", \"M6\": " << optAgg(cs.activeDimensionCounts[5], cs.activeDimensionMeans[5]) << " },\n";
    o << "    \"activeDimensionCounts\": { \"M1\": " << cs.activeDimensionCounts[0]
      << ", \"M2\": " << cs.activeDimensionCounts[1]
      << ", \"M3\": " << cs.activeDimensionCounts[2]
      << ", \"M4\": " << cs.activeDimensionCounts[3]
      << ", \"M5\": " << cs.activeDimensionCounts[4]
      << ", \"M6\": " << cs.activeDimensionCounts[5] << " },\n";
    o << "    \"activeComposite\": " << fmtNum(cs.activeComposite, 2) << ",\n";
    o << "    \"hardInvariantViolations\": " << cs.hardInvariantViolations << ",\n";
    o << "    \"unsupportedFeatures\": {\n";
    o << "      \"totalCount\": " << cs.unsupportedTotalOccurrences << ",\n";
    o << "      \"fixturesWithUnsupported\": " << cs.fixturesWithUnsupported << ",\n";
    o << "      \"uniqueTags\": [";
    {
        size_t idx = 0;
        for (const auto& [feat, cnt] : cs.unsupportedByFeature) {
            (void)cnt;
            if (idx++ > 0) o << ", ";
            o << "\"" << jsonEscape(feat) << "\"";
        }
    }
    o << "],\n";
    o << "      \"byFeature\": {";
    if (!cs.unsupportedByFeature.empty()) {
        o << "\n";
        size_t idx = 0;
        for (const auto& [feat, cnt] : cs.unsupportedByFeature) {
            o << "        \"" << jsonEscape(feat) << "\": " << cnt
              << (++idx < cs.unsupportedByFeature.size() ? ",\n" : "\n      ");
        }
    }
    o << "}\n";
    o << "    },\n";
    o << "    \"notTestedItems\": [";
    for (size_t i = 0; i < cs.notTestedItems.size(); ++i) {
        if (i > 0) o << ", ";
        o << "\"" << jsonEscape(cs.notTestedItems[i]) << "\"";
    }
    o << "],\n";
    if (cs.hasGateSummary) {
        o << "    \"gateCorpusSummary\": {\n";
        o << "      \"verdictCounts\": { \"ACCEPT\": " << cs.gateAcceptCount
          << ", \"ACCEPT_WITH_WARNINGS\": " << cs.gateAcceptWithWarningsCount
          << ", \"REVIEW\": " << cs.gateReviewCount
          << ", \"REJECT\": " << cs.gateRejectCount << " },\n";
        o << "      \"dim2Counts\": { \"PASS\": " << cs.gateDim2PassCount
          << ", \"WARN\": " << cs.gateDim2WarnCount
          << ", \"FAIL\": " << cs.gateDim2FailCount << " },\n";
        o << "      \"ksvFailTotal\": " << cs.gateKsvFailTotal << ",\n";
        o << "      \"ksvWarnTotal\": " << cs.gateKsvWarnTotal << ",\n";
        o << "      \"conservationFailCount\": " << cs.gateConservationFailCount << ",\n";
        o << "      \"meanSourceIdentity\": " << fmtNum(cs.gateMeanSourceIdentity, 4) << ",\n";
        o << "      \"dim7CollapsedCommonReferenceTotal\": " << cs.gateDim7CollapsedCommonRefTotal << ",\n";
        o << "      \"dim7RhythmicOrDensityCollapsedTotal\": " << cs.gateDim7RhythmicOrDensityTotal << "\n";
        o << "    },\n";
    }
    o << "    \"corpusGrade\": \"" << cs.corpusGrade << "\"\n";
    o << "  },\n";
    o << "  \"fixtures\": [\n";
    for (size_t i = 0; i < results.size(); ++i) {
        std::string item = toJson(results[i]);
        std::istringstream iss(item);
        std::string line;
        bool firstLine = true;
        while (std::getline(iss, line)) {
            if (!firstLine) o << "\n";
            firstLine = false;
            o << "    " << line;
        }
        o << (i + 1 < results.size() ? ",\n" : "\n");
    }
    if (cmp != nullptr) {
        o << "  ],\n";
        o << "  \"baselineComparison\": " << formatComparisonJson(*cmp, baselinePath) << "\n";
    } else {
        o << "  ]\n";
    }
    o << "}\n";
    return o.str();
}

} // namespace

int main(int argc, char** argv) {
    std::string inputPath, inputDir, jsonOut, mdOut, baselineJsonPath;
    bool failOnRegression = false;
    BenchOptions opt;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--faithful-mapper") { opt.useFaithfulMapper = true; continue; }
        if (a == "--reference-translator") { opt.useReferenceTranslator = true; continue; }
        if (a == "--fail-on-regression") { failOnRegression = true; continue; }
        if (i + 1 >= argc) return usage();
        const std::string v = argv[++i];
        if (a == "--input") inputPath = v;
        else if (a == "--input-dir") inputDir = v;
        else if (a == "--target-kst") opt.targetKstPath = v;
        else if (a == "--json") jsonOut = v;
        else if (a == "--md") mdOut = v;
        else if (a == "--baseline-json") baselineJsonPath = v;
        else if (a == "--break-policy") {
            if (v == "yamaha1bar") opt.breakYamaha1BarCap = true;
            else if (v == "withhold") opt.breakYamaha1BarCap = false;
            else return usage();
        } else if (a == "--ppqn") {
            try {
                size_t used = 0;
                const long n = std::stol(v, &used);
                if (used != v.size() || n < 0 || n > 0x7FFF) return usage();
                opt.targetPpqn = static_cast<uint16_t>(n);
            } catch (...) {
                return usage();
            }
        } else {
            return usage();
        }
    }

    if (inputPath.empty() == inputDir.empty()) return usage();
    if (opt.useFaithfulMapper && opt.useReferenceTranslator) {
        std::cerr << "--faithful-mapper and --reference-translator are mutually exclusive\n";
        return usage();
    }
    if (failOnRegression && baselineJsonPath.empty()) {
        std::cerr << "--fail-on-regression requires --baseline-json <prev.json>\n";
        return usage();
    }

    BaselineSnapshot baselineSnap;
    const bool hasBaseline = !baselineJsonPath.empty();
    if (hasBaseline) {
        std::string baseErr;
        if (!loadBaselineJsonFile(baselineJsonPath, baselineSnap, baseErr)) {
            std::cerr << "baseline JSON error: " << baseErr << "\n";
            return 1;
        }
    }

    if (!inputPath.empty()) {
        const BenchResult r = evaluateStyleFile(inputPath, opt);
        if (!r.ok) {
            std::cerr << "benchmark failed: " << r.error << "\n";
            return 2;
        }
        std::string js = toJson(r);
        std::string md = toMarkdown({r});
        int regRc = 0;
        if (hasBaseline) {
            const BaselineComparison cmp = compareAgainstBaseline(baselineSnap, {r});
            md += formatComparisonMarkdown(cmp, baselineJsonPath);
            js = appendJsonField(std::move(js), "baselineComparison",
                                 formatComparisonJson(cmp, baselineJsonPath));
            if (!cmp.ok) {
                std::cerr << "baseline mismatch: " << cmp.error << "\n";
                regRc = 3;
            } else if (failOnRegression && cmp.totalRegressions > 0) {
                std::cerr << "regression gate failed: " << cmp.totalRegressions << " regression(s) detected\n";
                regRc = 3;
            }
        }
        if (!jsonOut.empty() && !writeText(jsonOut, js)) return 1;
        if (!mdOut.empty() && !writeText(mdOut, md)) return 1;
        std::cout << md;
        if (!r.structuralValid) return 2;
        return regRc;
    }

    // Batch directory mode: deterministic alphabetical filename order
    std::error_code ec;
    if (!fs::is_directory(inputDir, ec)) {
        std::cerr << "not a directory: " << detail::basenameOnly(inputDir) << "\n";
        return 1;
    }
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(inputDir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        if (entry.path().extension() == ".sty") files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) {
        return a.filename().string() < b.filename().string();
    });
    if (files.empty()) {
        std::cerr << "no .sty files found in " << detail::basenameOnly(inputDir) << "\n";
        return 1;
    }

    std::vector<BenchResult> results;
    results.reserve(files.size());
    bool allOk = true;
    for (const auto& p : files) {
        BenchResult r = evaluateStyleFile(p.string(), opt);
        if (!r.ok || !r.structuralValid) allOk = false;
        results.push_back(std::move(r));
    }

    std::optional<BaselineComparison> cmpOpt;
    int regRc = 0;
    if (hasBaseline) {
        cmpOpt = compareAgainstBaseline(baselineSnap, results);
        if (!cmpOpt->ok) {
            std::cerr << "baseline mismatch: " << cmpOpt->error << "\n";
            regRc = 3;
        } else if (failOnRegression && cmpOpt->totalRegressions > 0) {
            std::cerr << "regression gate failed: " << cmpOpt->totalRegressions << " regression(s) detected\n";
            regRc = 3;
        }
    }

    const std::string js = batchToJson(results, cmpOpt ? &(*cmpOpt) : nullptr, baselineJsonPath);
    std::string md = toMarkdown(results);
    if (cmpOpt) {
        md += formatComparisonMarkdown(*cmpOpt, baselineJsonPath);
    }
    if (!jsonOut.empty() && !writeText(jsonOut, js)) return 1;
    if (!mdOut.empty() && !writeText(mdOut, md)) return 1;
    std::cout << md;
    if (!allOk) return 2;
    return regRc;
}
