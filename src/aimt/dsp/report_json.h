// AIMT-M1 deterministic JSON serialization + fail-closed no-clobber file output.
#pragma once
#include <string>

#include "dsp/audio_analyzer.h"

namespace ai_arranger::aimt::dsp {

std::string jsonEscape(const std::string& s);
std::string reportToJson(const AudioQualityReport& r);

// Writes `content` to `path` only if `path` does not exist. Writes a temp file in the same
// directory, then publishes it with link(2) (atomic, fails with EEXIST instead of clobbering).
bool writeFileNoClobber(const std::string& path, const std::string& content, std::string& error);

}  // namespace ai_arranger::aimt::dsp
