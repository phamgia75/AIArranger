#include "media/panative/canonical_style.h"
#include "exporters/korg/korg_style_smf.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <limits>
using namespace ai_arranger::media::panative;
int main() {
    CanonicalStyle s; s.identity = "synthetic"; s.provenance = "generated";
    auto& e = s.elements[0]; e.present = true; e.oneShot = true; e.bars = 1; e.loopEnd = 1536;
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
    auto replaceOnce=[](std::string text,const std::string& from,const std::string& to) {
        auto at=text.find(from); assert(at!=std::string::npos); text.replace(at,from.size(),to); return text;
    };
    // P0-3: invalid negative tick must be rejected before duration subtraction.
    auto extreme=replaceOnce(bytes," 0 2 100 1 60 90 "," 0 -9223372036854775808 100 1 60 90 ");
    assert(!deserializeCanonicalStyle(extreme,copy,error));
    auto extremeStyle=s; extremeStyle.elements[0].cvs[0].tracks[0].events[0].tick=std::numeric_limits<int64_t>::min();
    assert(!validateCanonicalStyle(extremeStyle).empty());
    // P1-4: reject invalid headers, oversized CV counts and unbounded strings.
    assert(!deserializeCanonicalStyle("BADHEADER " + std::string(100000,'9'),copy,error));
    assert(!deserializeCanonicalStyle("AICANON1 2 " + std::string(100000,'9'),copy,error));
    assert(!deserializeCanonicalStyle(replaceOnce(bytes," 0 1536 2 "," 0 1536 65536 "),copy,error));
    assert(!deserializeCanonicalStyle(replaceOnce(bytes,"\"Major7\" 0 0 0 0 1 ","\"Major7\" 0 0 0 0 9 "),copy,error));
    assert(!deserializeCanonicalStyle(replaceOnce(bytes," 1 0 2 100 1 60 90 "," 65537 0 2 100 1 60 90 "),copy,error));
    const std::string oneEvent=" 0 2 100 1 60 90 0 0 \"\" ";
    const std::string oneTrackEvents=" 1"+oneEvent;
    auto firstEvents=bytes.find(oneTrackEvents); auto secondEvents=bytes.find(oneTrackEvents,firstEvents+oneTrackEvents.size());
    assert(firstEvents!=std::string::npos && secondEvents!=std::string::npos);
    std::string manyFirst=" 32768",manySecond=" 32769";
    for(int i=0;i<32768;++i) manyFirst+=oneEvent;
    for(int i=0;i<32769;++i) manySecond+=oneEvent;
    auto tooManyEvents=bytes; tooManyEvents.replace(secondEvents,oneTrackEvents.size(),manySecond); tooManyEvents.replace(firstEvents,oneTrackEvents.size(),manyFirst);
    assert(!deserializeCanonicalStyle(tooManyEvents,copy,error));
    assert(!deserializeCanonicalStyle(replaceOnce(bytes,"\"synthetic\"","\""+std::string(4097,'a')+"\""),copy,error));
    // P2-4: strings must be quoted and unsigned fields cannot wrap negatives.
    assert(!deserializeCanonicalStyle(replaceOnce(bytes,"\"synthetic\"","synthetic"),copy,error));
    assert(!deserializeCanonicalStyle(replaceOnce(bytes,"\"Major7\" 0 0 0 ","\"Major7\" 0 -1 0 "),copy,error));
    assert(!deserializeCanonicalStyle(replaceOnce(bytes," 0 2 100 1 60 90 "," 0 2x 100 1 60 90 "),copy,error));
    // P2-2: invalid knowledge enums cannot serialize.
    auto invalidState=s; invalidState.elements[0].cvs[0].applicabilityState=static_cast<Knowledge>(3);
    assert(!validateCanonicalStyle(invalidState).empty() && serializeCanonicalStyle(invalidState).empty());
    invalidState=s; invalidState.elements[0].cvs[0].chordTableState=static_cast<Knowledge>(-1);
    assert(!validateCanonicalStyle(invalidState).empty() && serializeCanonicalStyle(invalidState).empty());
    // P2-1: absent elements cannot contain invalid meter values.
    auto invalidMeter=s; invalidMeter.elements[1].meter={-5,0}; assert(!validateCanonicalStyle(invalidMeter).empty());
    s.elements[0].meter.denominator = 3; assert(!validateCanonicalStyle(s).empty());
    ai_arranger::exporters::korg::Style source; source.ppqn = 384; source.mpqn = 500000;
    ai_arranger::exporters::korg::Element element; element.marker = "v1cv1"; element.length = 1536;
    element.events = {{0, 0x98, 60, 100}, {384, 0x88, 60, 0}}; source.elements.push_back(element);
    assert(fromKorgStyle(source, copy, error));
    assert(copy.elements[3].cvs[0].tracks[0].events[0].duration == 384);
    assert(!copy.diagnostics.empty());
}
