// Research prototype (not product code): writes the per-track PadClip parameters that the repo's structural
// writer omits, into the places L2 found them in 12 real Pa5X Styles (PadClip ClipDescription.xml /CLIP/PARAMS):
//   ntt -> <NTT value>, ntr -> <NTR value>, limitLow/limitHigh -> <KeyRange enabled="true"> <KeyLow> <KeyHigh>,
//   wrap -> <WrapAroundDegree value>, retrigger -> <ReTrigger mode>, and (opt-in) CV1 reference chord ->
//   <ORIGINAL_CHORD><CV1 root chord/></ORIGINAL_CHORD>.
// Only Known values are written; anything it cannot write faithfully is refused with a finding, never dropped.
// Element order inside PARAMS and the encoding of roots C#/Ab/Bb are UNVERIFIED (not seen in L2 data).
#pragma once
#include <string>
#include <vector>
#include "media/panative/canonical_style.h"

namespace research::phase1 {
struct TrackParamPatch {
    bool ok = false;
    std::string bytes;                  // patched .stg (only when ok)
    std::vector<std::string> findings;  // why it refused (empty when ok)
    int tracksWritten = 0, valuesWritten = 0;
};
// stg: bytes from buildStructuralStg for the same style (with its track parameters cleared or ignored).
TrackParamPatch writeTrackParams(const std::string& stg, const ai_arranger::media::panative::CanonicalStyle& style,
                                 bool writeOriginalChord = false);
// Inverse, used by the decoder: reads the same XML back into Known parameters (absent = Unknown).
bool readTrackParams(const std::string& clipDescriptionXml, ai_arranger::media::panative::CanonicalTrack& t, std::string& err);
}  // namespace research::phase1
