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
    ValidationFailed,
    // Structural-builder strict checks (buildStructuralStg only): missing Var1, or a track parameter set as Known
    // that this writer cannot encode. The writer used to emit these silently (research finding F-5,
    // docs/research/ace-music-style-intelligence/PHASE1_STG_STRUCTURE_SPEC.md).
    StrictStructureRejected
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
    // Non-blocking findings from buildStructuralStg, e.g. a same-pitch note re-struck while still sounding. Real
    // Pa5X Styles contain these (11 of 12 files read on 2026-12-14), so they are written, but reading them back
    // cannot tell which note-off ends which note.
    std::vector<std::string> warnings;
    bool ok() const { return error == StgBuildError::None; }
};
// Strict structural checks applied by buildStructuralStg before emitting. Returns one finding per blocking
// problem (empty = pass). Not applied by patchStgTemplate, whose NF-12A rules are unchanged.
std::vector<std::string> strictStructuralFindings(const CanonicalStyle& style);
// Non-blocking structural findings, copied into StgBuildResult::warnings by buildStructuralStg.
std::vector<std::string> strictStructuralWarnings(const CanonicalStyle& style);
StgBuildResult buildStructuralStg(const CanonicalStyle& style);
// NF-12A Section 4: Strict fail-closed template compatibility enforcement and
// NATIVE_SOUND_WRITE_HOLD are always enforced regardless of the legacy `strict` parameter.
StgBuildResult patchStgTemplate(const std::string& templateBytes, const CanonicalStyle& style, bool strict = true);
}
