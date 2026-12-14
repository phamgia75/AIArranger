// Research-only: decode a native .stg (as written by the repo's structural writer) back into CanonicalStyle.
// Not product code. Uses only the repo's public header-only parsers (roottree, stgxml).
#pragma once
#include <string>
#include <vector>
#include "media/panative/canonical_style.h"

namespace research::phase1 {
struct DecodeResult {
    bool ok = false;
    std::string error;
    ai_arranger::media::panative::CanonicalStyle style;
    std::vector<std::string> notes;  // facts the decoder could not represent (e.g. SysEx, extra SMF tracks)
};
DecodeResult decodeStg(const std::string& bytes);
}
