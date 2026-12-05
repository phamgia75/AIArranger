#pragma once

#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/korg_style_smf.h"
#include "media/panative/canonical_style.h"
#include "media/panative/stg_native_writer.h"
#include "media/panative/stg_validator.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ai_arranger::media::panative {

using KorgStyle = exporters::korg::Style;
using MapReport = exporters::korg::Report;

inline constexpr const char* kBridgeEpistemicLabel = "STRUCTURALLY VALID - NOT VERIFIED ON A PA5X";
inline constexpr const char* kBridgeL3Status = "NOT_TESTED";
inline constexpr bool kBridgeNativeSoundWriteHoldActive = true;

enum class BridgeError {
    None,
    InvalidKorgStyle,
    InvalidMarker,
    UnsupportedChannel,
    NonIntegralBarLength,
    MultiCvUnresolved,
    UserBankRejected,
    UnresolvedSoundSelection,
    BankRoleCrossContamination,
    MidClipBankSwitchRejected,
    UnsupportedEvent,
    CanonicalValidationFailed,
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
    bool require384Ppqn = true;
    bool rejectMultiCv = true;
    bool enforceNativeSoundWriteHold = true;
    bool rejectBankRoleMismatch = true;
    bool includeSilentTracks = false;
};

struct NativeStgBridgeOptions {
    CanonicalBridgeOptions canonical;
    std::string templateBytes;          // Empty -> buildStructuralStg(); non-empty -> patchStgTemplate()
    bool strictTemplatePatch = true;    // Passed to patchStgTemplate(..., strict)
    bool emitDiagnosticSmf = false;     // Optional diagnostic intermediate SMF (untouched by stgBytes)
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
    BridgeSummary summary;
    std::vector<std::string> diagnostics;

    bool ok() const noexcept { return error == BridgeError::None && !stgBytes.empty(); }
};

// Human-readable name for BridgeError values.
const char* bridgeErrorName(BridgeError error) noexcept;

// Independent fail-closed validator for emitted .stg bytes (delegates to NF-07 validateNativeStg
// and enforces defense-in-depth rejection of forbidden sound artifacts under NATIVE_SOUND_WRITE_HOLD).
StgValidationResult validateStgBytes(const std::string& bytes, bool enforceNativeSoundWriteHold = true);

// Deterministic adapter converting REFERENCE_TRANSLATOR_V1 output (KorgStyle at 384 PPQN)
// and its MapReport into CanonicalStyle, failing closed on HOLD/sound/multi-CV/event violations.
CanonicalBridgeResult buildCanonicalStyleFromKorgStyle(
    const KorgStyle& korgStyle,
    const MapReport& report,
    const CanonicalBridgeOptions& options = {});

// Fail-closed native .stg emitter from CanonicalStyle (structural builder or template patcher)
// with mandatory independent post-emission validateStgBytes() verification.
NativeStgBridgeResult exportCanonicalStyleToNativeStg(
    const CanonicalStyle& canonicalStyle,
    const NativeStgBridgeOptions& options = {});

// End-to-end CCR-06 bridge: KorgStyle + MapReport -> CanonicalStyle -> Native Pa5X .stg
// (structural builder or template patcher) -> mandatory independent validateStgBytes() gate.
NativeStgBridgeResult exportKorgStyleToNativeStg(
    const KorgStyle& korgStyle,
    const MapReport& report,
    const NativeStgBridgeOptions& options = {});

} // namespace ai_arranger::media::panative
