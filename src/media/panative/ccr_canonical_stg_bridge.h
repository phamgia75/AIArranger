#pragma once

#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/korg_style_smf.h"
#include "media/panative/canonical_style.h"
#include "media/panative/stg_native_writer.h"
#include "media/panative/stg_resource_resolver.h"
#include "media/panative/stg_template_audit.h"
#include "media/panative/stg_validator.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ai_arranger::media::panative {

using KorgStyle = exporters::korg::Style;
using MapReport = exporters::korg::Report;
using ResourceResolutionManifest = ResourceDependencyManifest;

inline constexpr const char* kBridgeEpistemicLabel = "STRUCTURALLY VALID - NOT VERIFIED ON A PA5X";
inline constexpr const char* kBridgeL3Status = "NOT_TESTED";
inline constexpr bool kBridgeNativeSoundWriteHoldActive = true;

enum class BridgeError {
    None,
    InvalidKorgStyle,
    InvalidMarker,
    UnsupportedChannel,
    NonIntegralBarLength,
    NonIntegralPpqnScaling,
    MultiCvUnresolved,
    UserBankRejected,
    UnresolvedSoundSelection,
    BankRoleCrossContamination,
    MidClipBankSwitchRejected,
    UnsupportedEvent,
    CanonicalValidationFailed,
    TemplateCoverageMismatch,
    TemplateMeterMismatch,
    TemplateCompatibilityBlocked,
    StgBuildFailed,
    StgValidationFailed,
    ForbiddenSoundArtifactDetected
};

enum class NativeStgEmitMode {
    StructuralBuilder,
    TemplatePatcher
};

struct UnresolvedParam {
    std::string name;
    std::string scope;
    std::string reason;
};

struct CanonicalBridgeOptions {
    std::string identity = "CCR-06 Translated Style";
    std::string provenance = "REFERENCE_TRANSLATOR_V1";
    SourceKind source = SourceKind::YamahaSff;
    bool require384Ppqn = true;      // When false, only exact lossless integer scaling to 384 PPQN is accepted.
    bool rejectMultiCv = true;
    bool rejectBankRoleMismatch = true;
    bool includeSilentTracks = false;
    // NATIVE_SOUND_WRITE_HOLD is strictly mandatory and non-disableable.
};

struct NativeStgBridgeOptions {
    CanonicalBridgeOptions canonical;
    std::string templateBytes;          // Empty -> buildStructuralStg(); non-empty -> strict coverage-verified patchStgTemplate()
    bool emitDiagnosticSmf = false;     // Optional diagnostic intermediate SMF (untouched by stgBytes)
    std::vector<ReadOnlySlotObservation> readOnlyInventory; // Optional read-only slot observations for HOLD diagnostics
    // Template patching is strictly fail-closed on missing source targets, unpatched non-empty
    // template tracks/scenes, and SceneDescription.xml meter mismatches (no non-strict bypass).
};

struct CanonicalBridgeResult {
    BridgeError error = BridgeError::None;
    std::string message;
    CanonicalStyle canonicalStyle;
    std::vector<UnresolvedParam> unresolvedParams;
    std::vector<std::string> diagnostics;

    bool ok() const noexcept { return error == BridgeError::None; }
};

struct BridgeSummary {
    NativeStgEmitMode emitMode = NativeStgEmitMode::StructuralBuilder;
    int ppqn = 384;
    double tempoBpm = 120.0;
    size_t activeElementCount = 0;
    size_t activeTrackCount = 0;
    size_t totalNoteCount = 0;
    size_t totalControlEventCount = 0;
    std::vector<std::string> activeElementNames;
    std::string epistemicLabel = kBridgeEpistemicLabel;
    bool hardwareVerified = false;
    std::string l3Status = kBridgeL3Status;
    bool nativeSoundWriteHoldActive = kBridgeNativeSoundWriteHoldActive;
    std::vector<std::string> unresolvedBlockers;
    std::vector<UnresolvedParam> unresolvedParams;
};

struct NativeStgBridgeResult {
    BridgeError error = BridgeError::None;
    std::string message;
    StgValidationCode validationCode = StgValidationCode::Ok;
    CanonicalStyle canonicalStyle;
    std::string stgBytes;                    // Always empty when !ok()
    std::vector<uint8_t> diagnosticSmfBytes; // Populated only when emitDiagnosticSmf == true; separate from stgBytes
    ResourceResolutionManifest resourceManifest;
    std::string resourceManifestJson;        // Deterministic, classic-locale JSON manifest from NF-06 (+ NF-12A templateCompatibility when audited)
    std::string resourceManifestText;        // Deterministic, classic-locale text manifest from NF-06
    StgTemplateCompatibilityReport templateCompatibility;
    std::string templateCompatibilityJson;
    std::string templateCompatibilityText;
    BridgeSummary summary;
    std::vector<std::string> diagnostics;

    bool ok() const noexcept { return error == BridgeError::None && !stgBytes.empty(); }
};

using NativeStgExportResult = NativeStgBridgeResult;

// Human-readable name for BridgeError values.
const char* bridgeErrorName(BridgeError error) noexcept;

// Independent fail-closed validator for emitted .stg bytes (delegates to NF-07 validateNativeStg
// with NATIVE_SOUND_WRITE_HOLD unconditionally enforced, plus defense-in-depth scan rejecting
// forbidden sound artifacts across all leaves including opaque template leaves).
StgValidationResult validateStgBytes(const std::string& bytes);

// Deterministic adapter converting REFERENCE_TRANSLATOR_V1 output (KorgStyle at 384 PPQN)
// and its MapReport into CanonicalStyle, failing closed on HOLD/sound/multi-CV/event/scaling violations.
CanonicalBridgeResult buildCanonicalStyleFromKorgStyle(
    const KorgStyle& korgStyle,
    const MapReport& report,
    const CanonicalBridgeOptions& options = {});

// Fail-closed native .stg emitter from CanonicalStyle (structural builder or strict coverage-verified
// template patcher) with mandatory independent post-emission validateStgBytes() verification.
NativeStgBridgeResult exportCanonicalStyleToNativeStg(
    const CanonicalStyle& canonicalStyle,
    const NativeStgBridgeOptions& options = {});

// End-to-end CCR-06 bridge: KorgStyle + MapReport -> CanonicalStyle -> Native Pa5X .stg
// (structural builder or strict coverage-verified template patcher) -> mandatory validateStgBytes() gate.
NativeStgBridgeResult exportKorgStyleToNativeStg(
    const KorgStyle& korgStyle,
    const MapReport& report,
    const NativeStgBridgeOptions& options = {});

} // namespace ai_arranger::media::panative
