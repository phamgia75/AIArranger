#pragma once
#include <set>
#include <string>
#include <vector>
namespace ai_arranger::media::panative {
enum class StgValidationCode { Ok, DisguisedMidiRejected, MalformedRootTree, InvalidStructure, InvalidMidi, UserBankRejected, OpaqueLeafChanged };
struct StgValidationResult { StgValidationCode code = StgValidationCode::Ok; std::string error; bool ok() const { return code == StgValidationCode::Ok; } };
StgValidationResult validateNativeStg(const std::string& bytes, bool enforceNativeSoundWriteHold = true);
StgValidationResult verifyOpaqueLeavesPreserved(const std::string& before, const std::string& after, const std::set<std::string>& patchedPaths);
}
