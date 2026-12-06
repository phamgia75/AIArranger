#pragma once
#include "media/panative/root_tree.h"
#include <set>
#include <string>
#include <vector>
namespace ai_arranger::media::panative {
enum class StgValidationCode { Ok, DisguisedMidiRejected, MalformedRootTree, InvalidStructure, InvalidMidi, UserBankRejected, OpaqueLeafChanged };
struct StgValidationResult { StgValidationCode code = StgValidationCode::Ok; std::string error; bool ok() const { return code == StgValidationCode::Ok; } };
// Validates native Pa5X .stg bytes. NATIVE_SOUND_WRITE_HOLD (User-bank rejection AND
// forbidden native sound artifact scanning) is unconditionally enforced and CANNOT be
// disabled even if legacy callers pass enforceNativeSoundWriteHold = false.
StgValidationResult validateNativeStg(const std::string& bytes, bool enforceNativeSoundWriteHold = true);
StgValidationResult verifyOpaqueLeavesPreserved(const std::string& before, const std::string& after, const std::set<std::string>& patchedPaths);

namespace detail {
// Runs the exact same unconditional validation (including NATIVE_SOUND_WRITE_HOLD and
// forbidden native sound artifact scanning) as validateNativeStg(). When validation
// succeeds and parsedRootOut is non-null, moves the parsed RootTree into *parsedRootOut
// so internal callers can audit/patch without re-parsing or re-scanning the same bytes.
StgValidationResult validateNativeStgWithTree(const std::string& bytes, roottree::Node* parsedRootOut);
} // namespace detail
}
