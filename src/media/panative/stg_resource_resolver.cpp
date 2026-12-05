#include "media/panative/stg_resource_resolver.h"
#include "exporters/korg/pa5x_sound_matcher.h"
#include <algorithm>
#include <iomanip>
#include <sstream>
namespace ai_arranger::media::panative {
namespace {
const char* roles[]={"Bass","Drum","Perc","Acc1","Acc2","Acc3","Acc4","Acc5"};
const char* status(ResourceStatus s) {
    switch(s) { case ResourceStatus::FactoryCatalogMatch:return "FactoryCatalogMatch"; case ResourceStatus::FactoryGm2Fallback:return "FactoryGm2Fallback"; case ResourceStatus::BlockedUserBankHold:return "BlockedUserBankHold"; default:return "InvalidSoundAddress"; }
}
std::string quote(const std::string& s) {
    std::ostringstream o; o << char(34);
    for(unsigned char c:s) { if(c==34 || c==92) o << char(92) << char(c); else if(c<32) o << "\\u" << std::hex << std::setw(4) << std::setfill(char(48)) << int(c) << std::dec; else o << char(c); }
    o << char(34); return o.str();
}
std::string triple(SoundTriple t) { return "["+std::to_string(t.msb)+","+std::to_string(t.lsb)+","+std::to_string(t.program)+"]"; }
}
ResourceDependencyManifest resolveResourceDependencies(const CanonicalStyle& s,const std::vector<ReadOnlySlotObservation>& inventory) {
    ResourceDependencyManifest m;
    for(size_t i=0;i<s.elements.size();++i) { const auto& el=s.elements[i]; if(!el.present) continue;
        // Canonical limits bound the manifest even for hostile in-memory inputs.
        if(el.cvs.size()>6) { ++m.invalidCount; continue; }
        for(size_t j=0;j<el.cvs.size();++j) { const auto& cv=el.cvs[j]; if(cv.tracks.size()>8) { ++m.invalidCount; continue; }
            for(size_t k=0;k<cv.tracks.size();++k) { const auto& t=cv.tracks[k];
                if(std::none_of(t.events.begin(),t.events.end(),[](const auto& e){return e.kind==EventKind::Note;}) && !t.sound.isUserBank && !((t.sound.bankMsb==120 || t.sound.bankMsb==121) && t.sound.bankLsb>=64 && t.sound.bankLsb<=75)) continue;
                ResourceResolution r; r.elementIndex=i; r.cvPosition=j; r.trackPosition=k; r.element=kElementMappings[i].name; r.cv=cv.cvIndex;
                r.role=t.role>=1 && t.role<=8 ? roles[t.role-1] : "InvalidRole";
                const auto& x=t.sound; r.sourceTriple={x.bankMsb,x.bankLsb,x.program}; r.resolvedTriple=r.sourceTriple;
                bool drum=t.role==2 || t.role==3;
                if(x.isUserBank || ((x.bankMsb==120 || x.bankMsb==121) && x.bankLsb>=64 && x.bankLsb<=75)) {
                    r.status=ResourceStatus::BlockedUserBankHold; ++m.blockedUserBankCount;
                    for(const auto& slot:inventory) if(slot.triple==r.sourceTriple) { r.readOnlyObserved=true; r.observedSlot=slot.slot.substr(0,128); break; }
                } else if(!x.selectionKnown || t.role<1 || t.role>8 || x.bankMsb<0 || x.bankMsb>127 || x.bankLsb<0 || x.bankLsb>127 || x.program<0 || x.program>127 || (drum && x.selectionKnown && x.bankMsb==121)) {
                    r.status=ResourceStatus::InvalidSoundAddress; ++m.invalidCount;
                } else {
                    bool found=false;
                    if(x.selectionKnown && x.bankMsb==(drum?120:121)) for(const auto& e:exporters::korg::quality::pa5xFactoryCatalog())
                        if(e.ref.msb==x.bankMsb && e.ref.lsb==x.bankLsb && e.ref.pc==x.program && e.is_drum_kit==drum) { found=true; break; }
                    if(found) { r.status=ResourceStatus::FactoryCatalogMatch; r.confidence="DOCUMENTED"; ++m.factoryCatalogCount; }
                    else { r.status=ResourceStatus::FactoryGm2Fallback; r.confidence="FALLBACK"; r.resolvedTriple={drum?120:121,0,x.program}; ++m.gm2FallbackCount; }
                }
                ++m.totalActiveTracks; m.entries.push_back(std::move(r));
            }
        }
    }
    m.canEmitNativeStg=m.totalActiveTracks>0 && m.blockedUserBankCount==0 && m.invalidCount==0; return m;
}
std::string formatManifestJson(const ResourceDependencyManifest& m) {
    std::ostringstream o; o << "{\"totalActiveTracks\":" << m.totalActiveTracks << ",\"factoryCatalogCount\":" << m.factoryCatalogCount << ",\"gm2FallbackCount\":" << m.gm2FallbackCount << ",\"blockedUserBankCount\":" << m.blockedUserBankCount << ",\"invalidCount\":" << m.invalidCount << ",\"canEmitNativeStg\":" << (m.canEmitNativeStg?"true":"false") << ",\"holdNotices\":[";
    for(size_t i=0;i<m.holdNotices.size();++i) { if(i)o << ","; o << quote(m.holdNotices[i]); } o << "],\"entries\":[";
    for(size_t i=0;i<m.entries.size();++i) { const auto& e=m.entries[i]; if(i)o << ","; o << "{\"element\":" << quote(e.element) << ",\"cv\":" << e.cv << ",\"role\":" << quote(e.role) << ",\"sourceTriple\":" << triple(e.sourceTriple) << ",\"resolvedTriple\":" << triple(e.resolvedTriple) << ",\"status\":" << quote(status(e.status)) << ",\"confidence\":" << quote(e.confidence) << ",\"epistemicLabel\":" << quote(e.epistemicLabel) << ",\"hardwareVerified\":false,\"readOnlyObserved\":" << (e.readOnlyObserved?"true":"false") << ",\"observedSlot\":" << quote(e.observedSlot) << "}"; }
    o << "]}"; return o.str();
}
std::string formatManifestText(const ResourceDependencyManifest& m) { return formatManifestJson(m)+"\n"; }
bool applyResolvedFactorySounds(CanonicalStyle& s,const ResourceDependencyManifest& m) {
    auto fresh=resolveResourceDependencies(s);
    if(!fresh.canEmitNativeStg || !m.canEmitNativeStg || m.blockedUserBankCount || m.invalidCount || m.entries.size()!=fresh.entries.size()) return false;
    for(size_t i=0;i<m.entries.size();++i) { const auto& a=m.entries[i]; const auto& b=fresh.entries[i];
        if(a.elementIndex!=b.elementIndex || a.cvPosition!=b.cvPosition || a.trackPosition!=b.trackPosition || !(a.sourceTriple==b.sourceTriple) || !(a.resolvedTriple==b.resolvedTriple) || a.status!=b.status) return false;
    }
    for(const auto& e:fresh.entries) { auto& x=s.elements[e.elementIndex].cvs[e.cvPosition].tracks[e.trackPosition].sound; x.bankMsb=e.resolvedTriple.msb; x.bankLsb=e.resolvedTriple.lsb; x.program=e.resolvedTriple.program; x.selectionKnown=true; x.isUserBank=false; x.mappingConfidence=e.confidence; }
    return true;
}
StgBuildResult resolveBeforeWrite(const CanonicalStyle& style) {
    auto copy=style; auto m=resolveResourceDependencies(copy);
    if(!applyResolvedFactorySounds(copy,m)) { StgBuildResult r; r.error=m.blockedUserBankCount?StgBuildError::UserBankRejected:StgBuildError::UnresolvedSoundSelection; r.message="resource resolution rejected"; return r; }
    return buildStructuralStg(copy);
}
}
