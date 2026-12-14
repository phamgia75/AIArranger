// Research prototype (not product code): extra checks the Phase 1 test design asks for that the repo writer
// does not make today. Offered to the product team as a candidate; it changes nothing in src/.
#pragma once
#include <string>
#include <vector>
#include "media/panative/canonical_style.h"

namespace research::phase1 {
// Returns one finding per problem; empty = passes. Checks:
//  S1 Var1 must be present (a Style without its main variation is not usable)
//  S2 no two notes of one pitch may sound at once on a track (one MIDI channel cannot represent it)
//  S3 track parameters the writer cannot encode (chordFollow, NTR, NTT, limits, wrap, bassInv, guitarMode, retrigger)
//     must be Unknown; a Known value would be dropped silently (NF-12A pending)
std::vector<std::string> strictPreflight(const ai_arranger::media::panative::CanonicalStyle& style);
}
