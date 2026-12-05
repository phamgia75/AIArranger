#pragma once
#include "media/panative/canonical_style.h"
#include <string>
#include <vector>
namespace ai_arranger::media::panative {
enum class StgBuildError { None, InvalidCanonicalStyle, UnresolvedMultiCvNativeEncoding, UserBankRejected, UnresolvedSoundSelection, InvalidTemplate, MissingTarget, UnsupportedEvent, ValidationFailed };
struct StgBuildResult {
    StgBuildError error = StgBuildError::None;
    std::string message, bytes;
    std::string epistemicLabel = "STRUCTURALLY VALID - NOT VERIFIED ON A PA5X";
    bool hardwareVerified = false;
    std::string l3Status = "NOT_TESTED";
    std::vector<std::string> unresolvedBlockers = {"CHORD_TABLE", "NTT/Wrap/BassInv/GuitarMode", "Korg SysEx F0 42 7F/3F", "NF-12 hardware verification", "UnresolvedMultiCvNativeEncoding"};
    bool ok() const { return error == StgBuildError::None; }
};
StgBuildResult buildStructuralStg(const CanonicalStyle& style);
StgBuildResult patchStgTemplate(const std::string& templateBytes, const CanonicalStyle& style, bool strict = true);
}
