#include "media/panative/stg_validator.h"
#include "media/panative/canonical_style.h"
#include "media/panative/kst_closure.h"
#include "media/panative/root_tree.h"
#include "media/panative/stg_pipeline_internal.h"
#include "media/panative/stg_template_audit.h"
#include "media/panative/stg_xml.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <tuple>
namespace ai_arranger::media::panative {
namespace {
using Node = roottree::Node;
StgValidationResult fail(StgValidationCode c, std::string e) {
    return {c, sanitizeDiagnosticText(e, 320u)};
}
bool flatten(const Node& n, const std::string& path, std::map<std::string,const Node*>& nodes) {
    for (const auto& child : n.children) {
        if(child.name.empty() || child.name=="." || child.name==".." || child.name.find('/')!=std::string::npos || child.name.find('\\')!=std::string::npos) return false;
        const auto p = path + "/" + child.name;
        if (!nodes.emplace(p, &child).second || !flatten(child, p, nodes)) return false;
    }
    return true;
}
bool suffix(const std::string& s, const std::string& end) { return s.size() >= end.size() && s.compare(s.size()-end.size(), end.size(), end) == 0; }
bool suffixInsensitive(const std::string& s,const std::string& end) {
    if(s.size()<end.size())return false;
    for(size_t i=0;i<end.size();++i) if(std::tolower(static_cast<unsigned char>(s[s.size()-end.size()+i]))!=end[i])return false;
    return true;
}
bool numericAttributes(const stgxml::Element& e) {
    for (const char* key : {"version","release","revision","scene","scenenum","role","track","timebase","timeBase","ppqn","maxscenes","maxtracks","numerator","denominator","beatsubdivisions"}) {
        if (stgxml::attr(e,key)) { unsigned n; if (!stgxml::number(e,key,n)) return false; }
    }
    if(e.name=="TimeSignature") {
        unsigned n=0,d=0,b=0;
        if(!stgxml::number(e,"numerator",n)||n<1||n>255||!stgxml::number(e,"denominator",d)||d>7||
           !stgxml::number(e,"beatsubdivisions",b)||b<1||b>255)return false;
    }
    for (const auto& c:e.children) if (!numericAttributes(c)) return false;
    return true;
}
const stgxml::Element* uniqueChild(const stgxml::Element& e,const std::string& name) {
    const stgxml::Element* result=nullptr;
    for (const auto& c:e.children) if(c.name==name) { if(result)return nullptr; result=&c; }
    return result;
}
bool tickZeroSelect(const std::string& b) {
    const auto* p = reinterpret_cast<const unsigned char*>(b.data());
    auto be32 = [&](size_t i) { return (uint32_t(p[i])<<24)|(uint32_t(p[i+1])<<16)|(uint32_t(p[i+2])<<8)|p[i+3]; };
    auto vlq = [&](size_t& o, size_t end, uint32_t& v) { v=0; for (int i=0;i<4 && o<end;++i) { auto x=p[o++]; v=(v<<7)|(x&127); if (!(x&128)) return true; } return false; };
    bool msb=false,lsb=false,pc=false; size_t o=8+be32(4);
    while (o<b.size()) {
        const size_t end=o+8+be32(o+4); o+=8; unsigned status=0; uint64_t tick=0;
        while (o<end) {
            uint32_t delta; if (!vlq(o,end,delta) || o>=end) return false; tick+=delta;
            unsigned x=p[o];
            if (x==0xff) { o+=2; uint32_t len; if (!vlq(o,end,len) || len>end-o) return false; o+=len; status=0; }
            else if (x==0xf0 || x==0xf7) { ++o; uint32_t len; if (!vlq(o,end,len) || len>end-o) return false; o+=len; status=0; }
            else {
                if (x&128) { status=x; ++o; }
                const size_t count=((status&0xf0)==0xc0 || (status&0xf0)==0xd0) ? 1 : 2;
                if (count>end-o) return false;
                if (tick==0 && status==0xb0 && p[o]==0) msb=true;
                if (tick==0 && status==0xb0 && p[o]==32) lsb=true;
                if (tick==0 && status==0xc0 && msb && lsb) pc=true;
                o+=count;
            }
        }
    }
    return pc;
}
// Preserve complete SysEx event payloads, including F0/F7 status, in order.
using SysexEvent = std::tuple<size_t,uint64_t,std::string>;
struct BankEvent { uint64_t tick; size_t track; int channel, cc, value; };
bool sysex(const std::string& b, std::vector<SysexEvent>& result, std::vector<BankEvent>* banks=nullptr) {
    const auto* p = reinterpret_cast<const unsigned char*>(b.data()); size_t n = b.size();
    std::vector<closure::Select> selects; std::string error;
    if (!closure::selects(p,n,selects,error)) return false;
    auto be32 = [&](size_t i) { return (uint32_t(p[i])<<24)|(uint32_t(p[i+1])<<16)|(uint32_t(p[i+2])<<8)|p[i+3]; };
    auto vlq = [&](size_t& o, size_t end, uint32_t& v) { v=0; for (int i=0;i<4 && o<end;++i) { auto x=p[o++]; v=(v<<7)|(x&127); if (!(x&128)) return true; } return false; };
    size_t o = 8 + be32(4);
    size_t trackIndex=0;
    while (o < n) {
        size_t end = o + 8 + be32(o+4); o += 8; unsigned status = 0;
        uint64_t tick=0;
        while (o < end) {
            uint32_t v; if (!vlq(o,end,v) || o>=end) return false;
            tick+=v;
            unsigned b0 = p[o];
            if (b0 == 0xff) { o+=2; if (!vlq(o,end,v) || v>end-o) return false; o+=v; status=0; }
            else if (b0 == 0xf0 || b0 == 0xf7) {
                const size_t start=o++; if (!vlq(o,end,v) || v>end-o) return false;
                o+=v; result.emplace_back(trackIndex,tick,b.substr(start,o-start)); status=0;
            } else {
                if (b0 & 128) { status=b0; ++o; }
                size_t count = ((status&0xf0)==0xc0 || (status&0xf0)==0xd0) ? 1 : 2;
                if (count>end-o) return false;
                if(banks && (status&0xf0)==0xb0 && (p[o]==0 || p[o]==32)) banks->push_back({tick,trackIndex,int(status&15),p[o],p[o+1]});
                o+=count;
            }
        }
        ++trackIndex;
    }
    return true;
}
bool containsUserBank(const std::vector<BankEvent>& input) {
    auto events=input;
    std::stable_sort(events.begin(),events.end(),[](const auto& a,const auto& b){return std::tie(a.tick,a.track)<std::tie(b.tick,b.track);});
    int msb[16],lsb[16]; std::fill_n(msb,16,-1); std::fill_n(lsb,16,-1);
    for(const auto& e:events) {
        (e.cc==0?msb[e.channel]:lsb[e.channel])=e.value;
        if((msb[e.channel]==120||msb[e.channel]==121)&&lsb[e.channel]>=64&&lsb[e.channel]<=75)return true;
    }
    return false;
}
bool preserved(const Node& a,const Node& b,const std::string& path,const std::set<std::string>& patched,std::string& error) {
    if(a.kind!=b.kind || a.name!=b.name || a.children.size()!=b.children.size()) {error=path;return false;}
    if(a.kind==Node::Leaf) {
        if(patched.count(path) && suffix(path,".mid")) {
            std::vector<SysexEvent> x,y; if(!sysex(a.payload,x)||!sysex(b.payload,y)||x!=y){error=path;return false;}
        } else if(a.payload!=b.payload) {error=path;return false;}
        return true;
    }
    for(size_t i=0;i<a.children.size();++i) if(!preserved(a.children[i],b.children[i],path+"/"+a.children[i].name,patched,error))return false;
    return true;
}
}
namespace detail {
StgValidationResult validateNativeStgWithTree(const std::string& bytes, roottree::Node* parsedRootOut) {
    // NF-12A P1-6: NATIVE_SOUND_WRITE_HOLD (User-bank rejection AND forbidden native sound
    // artifact scanning) is strictly unconditional and CANNOT be disabled.
    if (bytes.size() >= 4u && (bytes.compare(0u, 4u, "MThd") == 0 || bytes.compare(0u, 4u, "RIFF") == 0 ||
                               bytes.compare(0u, 2u, "PK") == 0)) {
        return fail(StgValidationCode::DisguisedMidiRejected, "disguised non-RootTree input");
    }
    auto tree = roottree::parse(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    if (!tree.ok) {
        return fail(StgValidationCode::MalformedRootTree, tree.error);
    }
    std::map<std::string, const Node*> nodes;
    if (!flatten(tree.root, "", nodes)) {
        return fail(StgValidationCode::InvalidStructure, "duplicate node path");
    }
    for (const auto& [path, node] : nodes) {
        const bool mid = suffixInsensitive(path, ".mid");
        const bool xml = suffixInsensitive(path, ".xml");
        if ((mid && (!suffix(path, ".mid") || node->kind != Node::Leaf)) ||
            (xml && (!suffix(path, ".xml") || node->kind != Node::Leaf))) {
            return fail(StgValidationCode::InvalidStructure, "invalid MIDI or XML leaf name or kind");
        }
    }
    std::map<std::string, stgxml::Element> xmls;
    for (const auto& [path, node] : nodes) {
        if (node->kind == Node::Leaf && suffix(path, ".xml")) {
            stgxml::Element e;
            if (!stgxml::Parser(node->payload).parse(e) || !numericAttributes(e)) {
                return fail(StgValidationCode::InvalidStructure,
                            "malformed XML: " + formatRootTreeDiagnosticPath(path));
            }
            xmls.emplace(path, std::move(e));
        }
    }
    // Unconditional defense-in-depth scan for forbidden native sound artifacts (.PCG, .KMP,
    // .KSF, .PCM, PCM/, PCM\, USERDK, OC31, KORF magic, entity/comment obfuscations).
    std::string artifactOffender;
    if (findForbiddenSoundArtifactInTree(tree.root, artifactOffender)) {
        return fail(StgValidationCode::UserBankRejected,
                    "forbidden native sound artifact under NATIVE_SOUND_WRITE_HOLD: " + artifactOffender);
    }
    auto stage=xmls.find("/StageDescription.xml"); auto song=nodes.find("/Main.ssn/SongStyle1.scn");
    if(stage==xmls.end() || stage->second.name!="STAGE" || !stgxml::equals(stage->second,"type","1") || !stgxml::equals(stage->second,"version","1") ||
       !stgxml::equals(stage->second,"release","2") || song==nodes.end() || song->second->kind!=Node::Branch)
        return fail(StgValidationCode::InvalidStructure,"missing STAGE v1 r2 or SongStyle1");
    const auto* stageResource=uniqueChild(stage->second,"RESOURCE");
    if(!stageResource || !stgxml::equals(*stageResource,"mainsessionname","Main.ssn")) return fail(StgValidationCode::InvalidStructure,"invalid stage session link");
    auto mainSession=xmls.find("/Main.ssn/SessionDescription.xml"), songScene=xmls.find("/Main.ssn/SongStyle1.scn/SceneDescription.xml");
    if(mainSession==xmls.end() || mainSession->second.name!="SESSION" || songScene==xmls.end() || songScene->second.name!="SCENE")
        return fail(StgValidationCode::InvalidStructure,"missing main session or SongStyle1 description");
    unsigned songLinks=0;
    for(const auto& r:mainSession->second.children) if(r.name=="RESOURCE" && stgxml::equals(r,"name","SongStyle1.scn")) {
        unsigned sceneNo=0; if(!stgxml::number(r,"scenenum",sceneNo)||sceneNo!=1)return fail(StgValidationCode::InvalidStructure,"invalid SongStyle1 link"); ++songLinks;
    }
    if(songLinks!=1)return fail(StgValidationCode::InvalidStructure,"missing or duplicate SongStyle1 link");
    std::string core; unsigned styleLinks=0;
    for(const auto& r:songScene->second.children) if(r.name=="RESOURCE" && stgxml::equals(r,"type","StyleClip")) {
        const auto* name=stgxml::attr(r,"name"); if(!name || name->size()<=4 || !suffix(*name,".stc") || name->find('/')!=std::string::npos)return fail(StgValidationCode::InvalidStructure,"invalid style clip name");
        for(int i=1;i<=8;++i){unsigned track=0;if(!stgxml::number(r,"t"+std::to_string(i),track)||track!=unsigned(i+8))return fail(StgValidationCode::InvalidStructure,"invalid style track routing");}
        core="/Main.ssn/SongStyle1.scn/"+*name; ++styleLinks;
    }
    if(styleLinks!=1 || !nodes.count(core) || nodes.at(core)->kind!=Node::Branch)return fail(StgValidationCode::InvalidStructure,"missing or duplicate style clip");
    size_t styleBranches=0;
    for(const auto& n:song->second->children) if(n.kind==Node::Branch && suffixInsensitive(n.name,".stc")) {
        if(n.name.size()<=4 || !suffix(n.name,".stc") || "/Main.ssn/SongStyle1.scn/"+n.name!=core) return fail(StgValidationCode::InvalidStructure,"unlinked style clip");
        ++styleBranches;
    }
    if(styleBranches!=1)return fail(StgValidationCode::InvalidStructure,"invalid style clip count");
    auto clip=xmls.find(core+"/ClipDescription.xml");
    if(clip==xmls.end() || clip->second.name!="CLIP" || !stgxml::equals(clip->second,"type","StyleClip") || !stgxml::equals(clip->second,"version","0") || !stgxml::equals(clip->second,"release","7"))
        return fail(StgValidationCode::InvalidStructure,"invalid StyleClip version");
    const auto* clipResource=uniqueChild(clip->second,"RESOURCE");
    if(!clipResource || !stgxml::equals(*clipResource,"name","Main.ssn"))return fail(StgValidationCode::InvalidStructure,"invalid StyleClip session link");
    bool midiFound=false;
    for (const auto& [path,node] : nodes) {
        if (node->kind != Node::Leaf || !suffix(path,".mid")) continue;
        midiFound=true; const auto& b=node->payload;
        if (b.size()<14 || uint8_t(b[12])!=1 || uint8_t(b[13])!=128) return fail(StgValidationCode::InvalidMidi,"MIDI leaf is not 384 PPQN");
        std::vector<closure::Select> selects; std::string error;
        if (!closure::selects(reinterpret_cast<const uint8_t*>(b.data()), b.size(), selects, error)) {
            return fail(StgValidationCode::InvalidMidi, error);
        }
        {
            std::vector<SysexEvent> ignored;
            std::vector<BankEvent> banks;
            if (!sysex(b, ignored, &banks)) {
                return fail(StgValidationCode::InvalidMidi, "invalid MIDI");
            }
            if (containsUserBank(banks)) {
                return fail(StgValidationCode::UserBankRejected, "native sound write hold");
            }
        }
        if (suffix(path, ".pdc/Main.mid") && !tickZeroSelect(b)) {
            return fail(StgValidationCode::InvalidMidi, "missing tick-zero channel 1 bank/program select");
        }
        for (const auto& s : selects) {
            if (s.msb < 0 || s.lsb < 0) {
                return fail(StgValidationCode::InvalidMidi, "unresolved bank select");
            }
            if ((s.msb == 120 || s.msb == 121) && s.lsb >= 64 && s.lsb <= 75) {
                return fail(StgValidationCode::UserBankRejected, "native sound write hold");
            }
        }
    }
    if (!midiFound) return fail(StgValidationCode::InvalidStructure,"missing MIDI");
    auto session=xmls.find(core+"/Main.ssn/SessionDescription.xml");
    if (session==xmls.end() || session->second.name!="SESSION") return fail(StgValidationCode::InvalidStructure,"missing style session");
    const auto& xml=session->second;
    for(const auto& r:xml.children) if(r.name=="RESOURCE") {
        const auto* name=stgxml::attr(r,"name"); bool recognized=false;
        for(const auto& m:kElementMappings) if(name && *name==std::string(m.name)+".scn") recognized=true;
        if(!recognized)return fail(StgValidationCode::InvalidStructure,"unknown scene link");
    }
    for (const auto& m : kElementMappings) {
        const std::string name=std::string(m.name)+".scn", path=core+"/Main.ssn/"+name;
        if (!nodes.count(path) || !nodes.count(path+"/SceneDescription.xml")) return fail(StgValidationCode::InvalidStructure,"missing element scene");
        unsigned links=0;
        for(const auto& r:xml.children) if(r.name=="RESOURCE" && stgxml::equals(r,"name",name)) {
            unsigned role=0,number=0;
            if(!stgxml::number(r,"role",role)||role!=unsigned(m.role)||!stgxml::number(r,"scenenum",number)||number!=unsigned(m.scene))
                return fail(StgValidationCode::InvalidStructure,"invalid scene link");
            ++links;
        }
        if(links!=1)return fail(StgValidationCode::InvalidStructure,"missing or duplicate scene link");
        auto scene=xmls.find(path+"/SceneDescription.xml");
        if(scene==xmls.end() || scene->second.name!="SCENE")return fail(StgValidationCode::InvalidStructure,"invalid scene description");
        std::set<unsigned> roles; std::set<std::string> linked;
        for(const auto& r:scene->second.children) if(r.name=="RESOURCE") {
            unsigned track=0; const auto* target=stgxml::attr(r,"name");
            if(!stgxml::number(r,"track",track)||track<1||track>8||!roles.insert(track).second||!target||target->size()<=4||!suffix(*target,".pdc")||target->find('/')!=std::string::npos||
               !linked.insert(*target).second||!stgxml::equals(r,"type","PadClip")||!nodes.count(path+"/"+*target)||
               nodes.at(path+"/"+*target)->kind!=Node::Branch||!nodes.count(path+"/"+*target+"/Main.mid")||nodes.at(path+"/"+*target+"/Main.mid")->kind!=Node::Leaf)
                return fail(StgValidationCode::InvalidStructure,"invalid or duplicate scene track link");
            auto pd=xmls.find(path+"/"+*target+"/ClipDescription.xml");
            if(pd==xmls.end()||pd->second.name!="CLIP"||!stgxml::equals(pd->second,"type","PadClip")||!stgxml::equals(pd->second,"version","0")||!stgxml::equals(pd->second,"release","4"))
                return fail(StgValidationCode::InvalidStructure,"invalid track clip description");
            const auto* res=uniqueChild(pd->second,"RESOURCE"); if(!res||!stgxml::equals(*res,"name","Main.mid"))return fail(StgValidationCode::InvalidStructure,"invalid MIDI resource link");
        }
        for(const auto& n:nodes) if(n.first.find(path+"/")==0 && suffix(n.first,".mid")) {
            auto rest=n.first.substr(path.size()+1); auto slash=rest.find('/');
            if(slash==std::string::npos || rest.substr(slash)!="/Main.mid" || !linked.count(rest.substr(0,slash)))return fail(StgValidationCode::InvalidStructure,"unlinked MIDI leaf");
        }
    }
    const auto* params=uniqueChild(xml,"PARAMS"); if(!params)return fail(StgValidationCode::InvalidStructure,"missing track role table");
    std::set<unsigned> roleTracks;
    for(const auto& r:params->children) if(r.name=="TrackRole") {
        unsigned track=0,role=0;
        if(!stgxml::number(r,"track",track)||!stgxml::number(r,"role",role)||track<1||track>10||role!=track-1||!roleTracks.insert(track).second)
            return fail(StgValidationCode::InvalidStructure,"invalid track role mapping");
    }
    for(unsigned i=1;i<=8;++i) if(!roleTracks.count(i))return fail(StgValidationCode::InvalidStructure,"missing track role mapping");
    if (parsedRootOut != nullptr) {
        *parsedRootOut = std::move(tree.root);
    }
    return {};
}
} // namespace detail
StgValidationResult validateNativeStg(const std::string& bytes, bool hold) {
    // NF-12A P1-6: NATIVE_SOUND_WRITE_HOLD (User-bank rejection AND forbidden native sound
    // artifact scanning) is strictly unconditional and CANNOT be disabled via hold=false.
    (void)hold;
    return detail::validateNativeStgWithTree(bytes, nullptr);
}
StgValidationResult verifyOpaqueLeavesPreserved(const std::string& before,const std::string& after,const std::set<std::string>& patched) {
    auto a=roottree::parse(reinterpret_cast<const uint8_t*>(before.data()),before.size());
    auto b=roottree::parse(reinterpret_cast<const uint8_t*>(after.data()),after.size());
    if (!a.ok || !b.ok) return fail(StgValidationCode::MalformedRootTree,"invalid RootTree");
    std::map<std::string,const Node*> x,y;
    if (!flatten(a.root,"",x) || !flatten(b.root,"",y)) return fail(StgValidationCode::OpaqueLeafChanged,"invalid structure");
    std::string path;
    if (!preserved(a.root, b.root, "", patched, path)) {
        return fail(StgValidationCode::OpaqueLeafChanged, formatRootTreeDiagnosticPath(path));
    }
    return {};
}
}
