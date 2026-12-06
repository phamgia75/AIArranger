#pragma once
#include "media/panative/canonical_style.h"
#include "media/panative/stg_template_audit.h"
#include <string>
#include <vector>
namespace ai_arranger::media::panative {
enum class StgBuildError {
    None,
    InvalidCanonicalStyle,
    UnresolvedMultiCvNativeEncoding,
    UserBankRejected,
    UnresolvedSoundSelection,
    InvalidTemplate,
    IncompatibleTemplate,
    MissingTarget,
    UnsupportedEvent,
    ValidationFailed
};
struct StgBuildResult {
    StgBuildError error = StgBuildError::None;
    std::string message, bytes;
    std::string epistemicLabel = "STRUCTURALLY VALID - NOT VERIFIED ON A PA5X";
    bool hardwareVerified = false;
    std::string l3Status = "NOT_TESTED";
    std::vector<std::string> unresolvedBlockers = {
        "CHORD_TABLE",
        "NTT/Wrap/BassInv/GuitarMode",
        "Korg SysEx F0 42 7F/3F",
        "NF-12 hardware verification",
        "UnresolvedMultiCvNativeEncoding"
    };
    StgTemplateCompatibilityReport templateCompatibility;
    bool ok() const { return error == StgBuildError::None; }
};
StgBuildResult buildStructuralStg(const CanonicalStyle& style);
// NF-12A Section 4: Strict fail-closed template compatibility enforcement and
// NATIVE_SOUND_WRITE_HOLD are always enforced regardless of the legacy `strict` parameter.
StgBuildResult patchStgTemplate(const std::string& templateBytes, const CanonicalStyle& style, bool strict = true);

namespace detail {

// Builds a structural .stg and reports the single mandatory post-emit validateNativeStg() result.
StgBuildResult buildStructuralStgValidated(
    const CanonicalStyle& style,
    StgValidationResult& postEmitValidationOut,
    bool& postEmitValidatedOut);

// Patches a template already validated+audited via detail::validateAndAuditStgTemplate().
// Fails closed if audited did not pass both structural/HOLD validation and NF-12A compatibility,
// and unconditionally runs post-emit validateNativeStg(..., true) + verifyOpaqueLeavesPreserved().
StgBuildResult patchAuditedStgTemplate(
    const std::string& templateBytes,
    ValidatedTemplateAudit&& audited,
    const CanonicalStyle& style,
    StgValidationResult& postEmitValidationOut,
    bool& postEmitValidatedOut);

} // namespace detail
}
