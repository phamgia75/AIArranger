#include "media/panative/canonical_style.h"
#include "exporters/korg/korg_style_smf.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
using namespace ai_arranger::media::panative;
int main() {
    CanonicalStyle s; s.identity = "synthetic"; s.provenance = "generated";
    auto& e = s.elements[0]; e.present = true; e.bars = 1; e.loopEnd = 1536;
    CanonicalCv a; CanonicalTrack t; t.sound.mappingConfidence = "unknown";
    CanonicalEvent n; n.tick = 2; n.duration = 100; n.pitch = 60; n.velocity = 90;
    t.events.push_back(n); a.tracks.push_back(t); e.cvs.push_back(a);
    auto b = a; b.cvIndex = 2; b.referenceChord = "minor"; e.cvs.push_back(b);
    assert(validateCanonicalStyle(s).empty());
    auto bytes = serializeCanonicalStyle(s); assert(!bytes.empty());
    CanonicalStyle copy; std::string error;
    assert(deserializeCanonicalStyle(bytes, copy, error));
    assert(copy.elements[0].cvs.size() == 2 && copy.elements[0].cvs[1].referenceChord == "minor");
    assert(serializeCanonicalStyle(copy) == bytes);
    assert(!deserializeCanonicalStyle(bytes + "x", copy, error));
    s.elements[0].meter.denominator = 3; assert(!validateCanonicalStyle(s).empty());
    ai_arranger::exporters::korg::Style source; source.ppqn = 384; source.mpqn = 500000;
    ai_arranger::exporters::korg::Element element; element.marker = "v1cv1"; element.length = 1536;
    element.events = {{0, 0x98, 60, 100}, {384, 0x88, 60, 0}}; source.elements.push_back(element);
    assert(fromKorgStyle(source, copy, error));
    assert(copy.elements[3].cvs[0].tracks[0].events[0].duration == 384);
    assert(!copy.diagnostics.empty());
}
