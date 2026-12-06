#include "media/panative/stg_resource_resolver.h"
#include "exporters/korg/pa5x_sound_matcher.h"
#include "media/panative/stg_template_audit.h"
#include <algorithm>
#include <cctype>
#include <iomanip>
#include <locale>
#include <sstream>
namespace ai_arranger::media::panative {
namespace {
const char* roles[]={"Bass","Drum","Perc","Acc1","Acc2","Acc3","Acc4","Acc5"};
const char* status(ResourceStatus s) {
    switch(s) { case ResourceStatus::FactoryCatalogMatch:return "FactoryCatalogMatch"; case ResourceStatus::FactoryGm2Fallback:return "FactoryGm2Fallback"; case ResourceStatus::BlockedUserBankHold:return "BlockedUserBankHold"; default:return "InvalidSoundAddress"; }
}
// Return the length of a valid UTF-8 scalar at pos, or zero for an invalid byte.
size_t utf8Length(const std::string& s, size_t pos) {
    const auto c=static_cast<unsigned char>(s[pos]);
    if(c<0x80) return 1;
    size_t n=c>=0xc2 && c<=0xdf?2:c>=0xe0 && c<=0xef?3:c>=0xf0 && c<=0xf4?4:0;
    if(!n || n>s.size()-pos) return 0;
    const auto d=static_cast<unsigned char>(s[pos+1]);
    if((d&0xc0)!=0x80 || (c==0xe0 && d<0xa0) || (c==0xed && d>=0xa0) || (c==0xf0 && d<0x90) || (c==0xf4 && d>=0x90)) return 0;
    for(size_t i=2;i<n;++i) if((static_cast<unsigned char>(s[pos+i])&0xc0)!=0x80) return 0;
    return n;
}
std::string safeSlot(const std::string& s) {
    std::string out;
    for(size_t i=0;i<s.size();) {
        size_t n=utf8Length(s,i); const std::string part=n?s.substr(i,n):std::string("\xef\xbf\xbd");
        if(out.size()+part.size()>128) break;
        out+=part; i+=n?n:1;
    }
    return out;
}
std::string redactHostPathsPreserveBytes(const std::string& s) {
    std::string lower = s;
    for (char& c : lower) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    static const std::string kHomeUnix = std::string("/") + "users" + "/";
    static const std::string kTmpUnix = std::string("/") + "tmp" + "/";
    static const std::string kVarFolders = std::string("/") + "var" + "/" + "folders" + "/";
    static const std::string kPrivateTmp = std::string("/") + "private" + "/" + "tmp" + "/";
    if (lower.find(kHomeUnix) == std::string::npos &&
        lower.find(kTmpUnix) == std::string::npos &&
        lower.find(kVarFolders) == std::string::npos &&
        lower.find(kPrivateTmp) == std::string::npos) {
        return s;
    }
    return sanitizeDiagnosticText(s, 256u);
}
std::string quote(const std::string& raw) {
    const std::string s = redactHostPathsPreserveBytes(raw);
    std::ostringstream o; o.imbue(std::locale::classic()); o << char(34);
    for(size_t i=0;i<s.size();) {
        const auto c=static_cast<unsigned char>(s[i]); const size_t n=utf8Length(s,i);
        if(!n || c<32 || c==127) { o << "\\u" << std::hex << std::setw(4) << std::setfill(char(48)) << int(c) << std::dec; ++i; }
        else if(c==34 || c==92) { o << char(92) << char(c); ++i; }
        else { o.write(s.data()+i,n); i+=n; }
    }
    o << char(34); return o.str();
}
std::string triple(SoundTriple t) { std::ostringstream o; o.imbue(std::locale::classic()); o << "[" << t.msb << "," << t.lsb << "," << t.program << "]"; return o.str(); }
bool userBank(int msb,int lsb) { return (msb==120 || msb==121) && lsb>=64 && lsb<=75; }
bool bankEvent(const CanonicalEvent& e) {
    return (e.kind==EventKind::ControlChange || e.kind==EventKind::Sustain || e.kind==EventKind::Expression || e.kind==EventKind::Mix) && (e.controller==0 || e.controller==32);
}
}
ResourceDependencyManifest resolveResourceDependencies(const CanonicalStyle& s,const std::vector<ReadOnlySlotObservation>& inventory) {
    ResourceDependencyManifest m;
    for(size_t i=0;i<s.elements.size();++i) { const auto& el=s.elements[i];
        if((!el.present && !el.cvs.empty()) || (el.present && el.cvs.empty()) || el.cvs.size()>6) ++m.invalidCount;
        bool cvIndices[7]={};
        for(size_t j=0;j<el.cvs.size();++j) { const auto& cv=el.cvs[j];
            if(cv.cvIndex<1 || cv.cvIndex>6 || cvIndices[cv.cvIndex]) ++m.invalidCount;
            else cvIndices[cv.cvIndex]=true;
            if(cv.tracks.size()>8) ++m.invalidCount;
            bool trackRoles[9]={};
            for(size_t k=0;k<cv.tracks.size();++k) { const auto& t=cv.tracks[k];
                ResourceResolution r; r.elementIndex=i; r.cvPosition=j; r.trackPosition=k; r.element=kElementMappings[i].name; r.cv=cv.cvIndex;
                r.role=t.role>=1 && t.role<=8 ? roles[t.role-1] : "InvalidRole";
                const auto& x=t.sound; r.sourceTriple={x.bankMsb,x.bankLsb,x.program}; r.resolvedTriple=r.sourceTriple;
                const bool drum=t.role==2 || t.role==3;
                const bool invalidRole=t.role<1 || t.role>8 || trackRoles[t.role];
                if(!invalidRole) trackRoles[t.role]=true;
                bool hold=x.isUserBank || userBank(x.bankMsb,x.bankLsb), bankChange=false;
                int msb=x.bankMsb, lsb=x.bankLsb;
                for(const auto& e:t.events) if(bankEvent(e)) {
                    bankChange=true; if(e.controller==0) msb=e.value; else lsb=e.value;
                    if(userBank(msb,lsb)) hold=true;
                }
                if(hold) {
                    r.status=ResourceStatus::BlockedUserBankHold; ++m.blockedUserBankCount;
                    if(userBank(x.bankMsb,x.bankLsb) && x.program>=0 && x.program<=127) {
                        const std::string* chosen=nullptr;
                        for(const auto& slot:inventory) if(slot.triple==r.sourceTriple && !slot.slot.empty() && (!chosen || slot.slot<*chosen)) chosen=&slot.slot;
                        if(chosen) { r.readOnlyObserved=true; r.observedSlot=safeSlot(*chosen); }
                    }
                    if(invalidRole) ++m.invalidCount;
                } else if(!x.selectionKnown || invalidRole || x.bankMsb<0 || x.bankMsb>127 || x.bankLsb<0 || x.bankLsb>127 || x.program<0 || x.program>127 || (drum && x.bankMsb==121) || (!drum && x.bankMsb==120) || ((x.bankMsb==120 || x.bankMsb==121) && x.bankLsb>75) || bankChange) {
                    r.status=ResourceStatus::InvalidSoundAddress; ++m.invalidCount;
                } else {
                    bool found=false;
                    if(x.bankMsb==(drum?120:121)) for(const auto& e:exporters::korg::quality::pa5xFactoryCatalog())
                        if(e.ref.msb==x.bankMsb && e.ref.lsb==x.bankLsb && e.ref.pc==x.program && e.is_drum_kit==drum) { found=true; break; }
                    if(found) { r.status=ResourceStatus::FactoryCatalogMatch; r.confidence="DOCUMENTED"; ++m.factoryCatalogCount; }
                    else {
                        // Unknown drum programs fail closed rather than inventing a kit.
                        constexpr int kits[]={0,8,16,24,25,32,40,48,56};
                        if(drum && std::find(std::begin(kits),std::end(kits),x.program)==std::end(kits)) { r.status=ResourceStatus::InvalidSoundAddress; ++m.invalidCount; }
                        else { r.status=ResourceStatus::FactoryGm2Fallback; r.confidence="FALLBACK"; r.resolvedTriple={drum?120:121,0,x.program}; ++m.gm2FallbackCount; }
                    }
                }
                ++m.totalActiveTracks;
                if(j<6 && k<8) m.entries.push_back(std::move(r));
            }
        }
    }
    m.canEmitNativeStg=m.totalActiveTracks>0 && m.blockedUserBankCount==0 && m.invalidCount==0; return m;
}
std::string formatManifestJson(const ResourceDependencyManifest& m) {
    std::ostringstream o; o.imbue(std::locale::classic()); o << "{\"totalActiveTracks\":" << m.totalActiveTracks << ",\"factoryCatalogCount\":" << m.factoryCatalogCount << ",\"gm2FallbackCount\":" << m.gm2FallbackCount << ",\"blockedUserBankCount\":" << m.blockedUserBankCount << ",\"invalidCount\":" << m.invalidCount << ",\"canEmitNativeStg\":" << (m.canEmitNativeStg?"true":"false") << ",\"holdNotices\":[";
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
StgBuildResult resolveBeforePatch(const std::string& bytes,const CanonicalStyle& style,bool strict) {
    auto copy=style; auto m=resolveResourceDependencies(copy);
    if(!applyResolvedFactorySounds(copy,m)) { StgBuildResult r; r.error=m.blockedUserBankCount?StgBuildError::UserBankRejected:StgBuildError::UnresolvedSoundSelection; r.message="resource resolution rejected"; return r; }
    return patchStgTemplate(bytes,copy,strict);
}

}
