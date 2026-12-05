#include "media/panative/stg_resource_resolver.h"
#include "media/panative/stg_validator.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
using namespace ai_arranger::media::panative;
int main() {
    CanonicalStyle s; s.identity="synthetic"; s.provenance="generated";
    for(int i: {0,3}) { auto& el=s.elements[i]; el.present=true; el.bars=1; el.loopEnd=1536; CanonicalCv cv;
        for(int role=1;role<=8;++role) { CanonicalTrack t; t.role=role; t.sound.selectionKnown=true; t.sound.bankMsb=(role==2||role==3)?120:121; t.sound.program=(role==2||role==3)?40:1; CanonicalEvent n; n.duration=384; n.pitch=60; n.velocity=90; t.events.push_back(n); cv.tracks.push_back(t); }
        cv.tracks[7].sound.bankMsb=0; cv.tracks[7].sound.program=99; el.cvs.push_back(cv);
    }
    auto m=resolveResourceDependencies(s); assert(m.canEmitNativeStg && m.totalActiveTracks==16 && m.factoryCatalogCount && m.gm2FallbackCount);
    assert(formatManifestJson(m)==formatManifestJson(resolveResourceDependencies(s))); assert(formatManifestText(m)==formatManifestText(resolveResourceDependencies(s)));
    auto copy=s; assert(applyResolvedFactorySounds(copy,m)); auto result=buildStructuralStg(copy); assert(result.ok()); assert(validateNativeStg(result.bytes).ok()); assert(resolveBeforeWrite(s).ok());
    for(int lsb=64;lsb<=75;++lsb) for(int role: {1,2}) { auto bad=s; auto& t=bad.elements[0].cvs[0].tracks[role-1]; t.sound.bankMsb=role==1?121:120; t.sound.bankLsb=lsb;
        auto blocked=resolveResourceDependencies(bad,{{{t.sound.bankMsb,lsb,t.sound.program},"slot\"\\\n"}}); assert(!blocked.canEmitNativeStg && blocked.blockedUserBankCount==1 && blocked.entries[role-1].readOnlyObserved); assert(formatManifestJson(blocked).find("slot\\\"\\\\\\u000a")!=std::string::npos); assert(!applyResolvedFactorySounds(bad,blocked));
    }
    auto bad=s; auto& sound=bad.elements[0].cvs[0].tracks[0].sound; sound={}; sound.isUserBank=true; auto blocked=resolveResourceDependencies(bad); assert(blocked.blockedUserBankCount==1 && !applyResolvedFactorySounds(bad,blocked));
    for(int value: {-1,128}) for(int field=0;field<3;++field) { bad=s; auto& x=bad.elements[0].cvs[0].tracks[0].sound; if(field==0)x.bankMsb=value; if(field==1)x.bankLsb=value; if(field==2)x.program=value; assert(resolveResourceDependencies(bad).invalidCount==1); }
    bad=s; bad.elements[0].cvs[0].tracks[1].sound.bankMsb=121; assert(resolveResourceDependencies(bad).invalidCount==1);
    assert(!resolveResourceDependencies(CanonicalStyle{}).canEmitNativeStg);
    bad=s; bad.elements[0].cvs[0].tracks[0].sound.selectionKnown=false; assert(resolveResourceDependencies(bad).invalidCount==1); assert(!applyResolvedFactorySounds(bad,resolveResourceDependencies(bad)));
    bad=s; bad.elements[0].cvs[0].tracks[0].sound.isUserBank=true; assert(!applyResolvedFactorySounds(bad,m));
    auto multi=s; multi.elements[0].cvs.push_back(multi.elements[0].cvs[0]); multi.elements[0].cvs[1].cvIndex=2; assert(resolveResourceDependencies(multi).totalActiveTracks==24);
}
