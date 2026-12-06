#pragma once

#include "media/panative/canonical_style.h"
#include "media/panative/root_tree.h"
#include "media/panative/stg_validator.h"

#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace ai_arranger::media::panative {

// Exact 8 NF-12A Section 4 field classification categories.
enum class StgFieldCategory {
    VerifiedInvariant,
    StyleSpecific,
    ElementSpecific,
    CvSpecific,
    TrackSpecific,
    ResourceSpecific,
    OsSpecific,
    Unknown
};

enum class StgCompatibilityVerdict {
    Compatible,
    BlockedContradiction,
    BlockedUnverifiedOpaque
};

// The 10 unsafe template assumption families audited in NF-12A Section 4.
enum class StgAssumptionFamily {
    None = 0,
    StageTempoSignature = 1,
    SyncInitialization = 2,
    ElementLoopStartPattern = 3,
    ChordTable = 4,
    ExtraCvTopology = 5,
    HarmonicKeyRange = 6,
    TrackRoutingAndSettings = 7,
    RetainedKorgSysex = 8,
    EmbeddedResourcesAndHold = 9,
    UnknownExtensionsAndScenes = 10
};

struct StgTemplateFieldFinding {
    std::string path;
    std::string valueSummary;
    StgFieldCategory category = StgFieldCategory::Unknown;
    bool activelyPatched = false;
    StgCompatibilityVerdict verdict = StgCompatibilityVerdict::Compatible;
    StgAssumptionFamily family = StgAssumptionFamily::None;
    std::string reason;
};

struct StgTemplateCompatibilityReport {
    bool audited = false;
    bool compatible = false;
    bool templateInspectionCompleted = false;
    bool sourceValidationFailed = false;
    std::string epistemicLabel = "STRUCTURALLY VALID - NOT VERIFIED ON A PA5X";
    bool hardwareVerified = false;
    std::string l3Status = "NOT_TESTED";
    bool nativeSoundWriteHoldActive = true;

    // Counts across all 8 NF-12A Section 4 categories.
    size_t verifiedInvariantCount = 0;
    size_t styleSpecificCount = 0;
    size_t elementSpecificCount = 0;
    size_t cvSpecificCount = 0;
    size_t trackSpecificCount = 0;
    size_t resourceSpecificCount = 0;
    size_t osSpecificCount = 0;
    size_t unknownCount = 0;

    // Verdict counts.
    size_t compatibleCount = 0;
    size_t blockedContradictionCount = 0;
    size_t blockedUnverifiedOpaqueCount = 0;

    // SysEx telemetry across audited MIDI leaves.
    size_t sysexTotalCount = 0;
    size_t sysexKorg7fCount = 0;
    size_t sysexKorg3fCount = 0;
    size_t sysexOtherCount = 0;
    std::map<std::string, size_t> sysexSubtypeCounts;

    // Distinct blocked assumption families and human-readable blocking reasons.
    std::vector<StgAssumptionFamily> blockedFamilies;
    std::vector<std::string> blockedFamilyNames;
    std::vector<std::string> blockingReasons;

    // Deterministic ordered inventory of every inspected container/XML/MIDI finding.
    std::vector<StgTemplateFieldFinding> findings;

    size_t totalFindings() const noexcept { return findings.size(); }
    size_t totalBlocked() const noexcept { return blockedContradictionCount + blockedUnverifiedOpaqueCount; }
};

struct StgTemplateAuditOptions {
    // Production callers ALWAYS keep strictCompatibility = true.
    // NATIVE_SOUND_WRITE_HOLD is strictly non-disableable regardless of options.
    bool strictCompatibility = true;
};

const char* stgFieldCategoryName(StgFieldCategory category) noexcept;
const char* stgCompatibilityVerdictName(StgCompatibilityVerdict verdict) noexcept;
const char* stgAssumptionFamilyName(StgAssumptionFamily family) noexcept;

// Shared, strictly O(N) defense-in-depth scanner for forbidden native sound artifacts
// (.PCG, .KMP, .KSF, .PCM, PCM/, PCM\, USERDK, OC31, KORF magic, including XML entity
// and comment-split obfuscations). Used unconditionally by validator, patcher, and bridge.
bool findForbiddenSoundArtifactInTree(const roottree::Node& root, std::string& offenderOut);

// Centralized diagnostic sanitizer: unconditionally neutralizes host-path-like tokens
// (Unix home/temp/var/srv and arbitrary non-numeric multi-segment POSIX paths, ~/, file://,
// Windows drive paths, and UNC paths) while preserving valid UTF-8 and numeric ratios like 4/4.
// When preserveBytesForJsonEscape is true, control/invalid-UTF-8 bytes are passed through so
// a downstream JSON string escaper can emit exact \u00XX escapes.
std::string sanitizeDiagnosticText(
    const std::string& raw,
    size_t maxLen = 512u,
    bool preserveBytesForJsonEscape = false);

// Formats a logical RootTree path using the unambiguous non-filesystem delimiter `stg::`
// and passes it through sanitizeDiagnosticText() so raw node names can never look like host paths.
std::string formatRootTreeDiagnosticPath(const std::string& treePath);

// Exhaustive NF-12A Section 4 template compatibility audit: classifies every discovered
// RootTree branch/leaf, XML element/attribute, and MIDI/SysEx block into the 8 NF-12A
// categories and enforces fail-closed compatibility across all 10 assumption families.
StgTemplateCompatibilityReport auditStgTemplateCompatibility(
    const std::string& templateBytes,
    const CanonicalStyle& style,
    const StgTemplateAuditOptions& options = {});

// Deterministic, classic-locale JSON, multi-line text, and one-line summary formatters.
std::string formatTemplateCompatibilityJson(const StgTemplateCompatibilityReport& report);
std::string formatTemplateCompatibilityText(const StgTemplateCompatibilityReport& report);
std::string formatTemplateCompatibilityOneLineSummary(const StgTemplateCompatibilityReport& report);

namespace detail {

struct ValidatedTemplateAudit {
    StgValidationResult baseValidation;
    StgTemplateCompatibilityReport compatibility;
    roottree::Node parsedRoot;
    bool hasParsedRoot = false;
};

// Single-pass template validation + NF-12A compatibility audit: parses RootTree ONCE,
// enforces unconditional validateNativeStg() (including NATIVE_SOUND_WRITE_HOLD and
// forbidden sound artifact scanning) ONCE, and audits the parsed tree ONCE.
ValidatedTemplateAudit validateAndAuditStgTemplate(
    const std::string& templateBytes,
    const CanonicalStyle& style,
    const StgTemplateAuditOptions& options = {});

} // namespace detail

} // namespace ai_arranger::media::panative
