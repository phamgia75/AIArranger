// Research prototype (not product code): extra checks the Phase 1 test design asks for that the repo writer
// does not make today. Offered to the product team as a candidate; it changes nothing in src/.
#pragma once
#include <string>
#include <vector>
#include "media/panative/canonical_style.h"

namespace research::phase1 {
// Returns one finding per problem; empty = passes. Checks:
//  S1 Var1 must be present (a Style without its main variation is not usable)
//  S3 track parameters the writer cannot encode (chordFollow, NTR, NTT, limits, wrap, bassInv, guitarMode, retrigger)
//     must be Unknown; a Known value would be dropped silently (NF-12A pending)
std::vector<std::string> strictPreflight(const ai_arranger::media::panative::CanonicalStyle& style);
// Warnings only (do not block). S2: a pitch re-struck while still sounding on a track. L2 found this in 11 of 12
// real Pa5X files, so it is normal content; it is reported (first per track) so the caller can see it.
std::vector<std::string> strictWarnings(const ai_arranger::media::panative::CanonicalStyle& style);
}
