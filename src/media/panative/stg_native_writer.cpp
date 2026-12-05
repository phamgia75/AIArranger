#include "media/panative/stg_native_writer.h"
#include "media/panative/stg_validator.h"
#include "media/panative/kst_builders.h"
#include "media/panative/kst_closure.h"
#include "media/panative/stg_xml.h"
#include <algorithm>
#include <set>
namespace ai_arranger::media::panative {
namespace {
using namespace build;
using roottree::Node;
const char* names[] = {"Bass", "Drum", "Perc", "Acc1", "Acc2", "Acc3", "Acc4", "Acc5"};
StgBuildResult fail(StgBuildError e, const std::string& s) { StgBuildResult r; r.error=e; r.message=s; return r; }
StgBuildResult preflight(const CanonicalStyle& s) {
    for (const auto& el : s.elements) if (el.present) {
        if (el.cvs.size()>1 || (!el.cvs.empty() && el.cvs[0].cvIndex!=1)) return fail(StgBuildError::UnresolvedMultiCvNativeEncoding,"native CV mapping unresolved");
        for (const auto& cv : el.cvs) for (const auto& t : cv.tracks)
            if (t.sound.isUserBank || ((t.sound.bankMsb==120 || t.sound.bankMsb==121) && t.sound.bankLsb>=64 && t.sound.bankLsb<=75))
                return fail(StgBuildError::UserBankRejected,"native sound write hold");
            else if (!t.sound.selectionKnown) return fail(StgBuildError::UnresolvedSoundSelection,"sound bank and program are unresolved");
    }
    auto errors=validateCanonicalStyle(s); if (!errors.empty()) return fail(StgBuildError::InvalidCanonicalStyle,errors.front());
    return {};
}
Node* child(Node& n, const std::string& name) { for (auto& c:n.children) if(c.name==name) return &c; return nullptr; }
Node* styleSession(Node& root, std::string& path) {
    Node* main=child(root,"Main.ssn"); if (!main) return nullptr;
    Node* song=child(*main,"SongStyle1.scn"); if (!song) return nullptr;
    Node* clip=nullptr;
    for (auto& c:song->children) if(c.kind==Node::Branch && c.name.size()>4 && c.name.compare(c.name.size()-4,4,".stc")==0) { if(clip) return nullptr; clip=&c; }
    if (!clip) return nullptr; path="/Main.ssn/SongStyle1.scn/"+clip->name+"/Main.ssn"; return child(*clip,"Main.ssn");
}
bool sysexEvents(const std::string& b, std::vector<std::vector<build::detail::Ev>>& tracks) {
    std::vector<closure::Select> selects; std::string error;
    const auto* p=reinterpret_cast<const unsigned char*>(b.data()); size_t n=b.size();
    if (!closure::selects(p,n,selects,error)) return false;
    auto be32=[&](size_t i){return (uint32_t(p[i])<<24)|(uint32_t(p[i+1])<<16)|(uint32_t(p[i+2])<<8)|p[i+3];};
    auto vlq=[&](size_t& o,size_t end,uint32_t& v){v=0; for(int i=0;i<4 && o<end;++i){auto c=p[o++];v=(v<<7)|(c&127);if(!(c&128))return true;}return false;};
    size_t o=8+be32(4);
    while(o<n) {
        const size_t end=o+8+be32(o+4); o+=8; tracks.emplace_back(); uint32_t tick=0; unsigned status=0;
        while(o<end) {
            uint32_t d; if(!vlq(o,end,d) || o>=end || d>0x0fffffff-tick) return false; tick+=d;
            unsigned b0=p[o];
            if(b0==0xff) {o+=2; uint32_t len; if(!vlq(o,end,len)||len>end-o)return false; o+=len; status=0;}
            else if(b0==0xf0 || b0==0xf7) {size_t start=o++;uint32_t len;if(!vlq(o,end,len)||len>end-o)return false;o+=len;tracks.back().push_back({tick,6,b.substr(start,o-start)});status=0;}
            else {if(b0&128){status=b0;++o;} size_t k=((status&0xf0)==0xc0||(status&0xf0)==0xd0)?1:2;if(k>end-o)return false;o+=k;}
        }
    }
    return true;
}
bool midiFor(const CanonicalStyle& style,const CanonicalElement& el,const CanonicalTrack& t,const std::string* original,std::string& out) {
    std::vector<std::vector<build::detail::Ev>> events;
    if (original && !sysexEvents(*original,events)) return false;
    if (events.size()<2) events.resize(2);
    int power=0; for(int d=el.meter.denominator;d>1;d>>=1) ++power;
    const uint32_t us=uint32_t(60000000.0/style.tempoBpm);
    events[0].push_back({0,0,std::string("\xff\x58\x04",3)+char(el.meter.numerator)+char(power)+char(24)+char(8)});
    events[0].push_back({0,1,std::string("\xff\x51\x03",3)+char(us>>16)+char(us>>8)+char(us)});
    build::detail::select(events[0],{uint8_t(t.sound.bankMsb),uint8_t(t.sound.bankLsb),uint8_t(t.sound.program)});
    for(const auto& e:t.events) {
        const uint32_t tick=uint32_t(e.tick-el.loopStart);
        if(e.kind==EventKind::Note) {
            if(!e.articulation.empty()) return false;
            events[1].push_back({tick,1,{char(0x90),char(e.pitch),char(e.velocity)}});
            events[1].push_back({tick+uint32_t(e.duration),0,{char(0x80),char(e.pitch),char(0)}});
        } else if(e.kind==EventKind::ControlChange || e.kind==EventKind::Sustain || e.kind==EventKind::Expression || e.kind==EventKind::Mix) {
            if (e.controller==0 || e.controller==32) return false;
            events[1].push_back({tick,1,{char(0xb0),char(e.controller),char(e.value)}});
        } else if(e.kind==EventKind::PitchBend) events[1].push_back({tick,1,{char(0xe0),char(e.value&127),char(e.value>>7)}});
        else return false;
    }
    std::vector<std::string> encoded;
    for(auto& tr:events) { for(const auto& e:tr) if(e.tick>uint32_t(el.loopEnd-el.loopStart)) return false; encoded.push_back(build::detail::track(tr,uint32_t(el.loopEnd-el.loopStart))); }
    out=build::detail::smf(1,encoded); return true;
}
StgBuildResult finish(Node& root) {
    StgBuildResult r; std::string error;
    if(!roottree::write(root,r.bytes,error)) return fail(StgBuildError::ValidationFailed,error);
    auto validation=validateNativeStg(r.bytes); if(!validation.ok()) return fail(StgBuildError::ValidationFailed,validation.error);
    return r;
}
}
StgBuildResult buildStructuralStg(const CanonicalStyle& s) {
    auto check=preflight(s); if(!check.ok()) return check;
    StyleSpec spec; spec.name="Synthetic"; spec.bpm=uint32_t(s.tempoBpm);
    for(int i=0;i<4;++i){spec.kbdSetNames[size_t(i)]="Keyboard"+std::to_string(i+1);spec.pads[size_t(i)].name="Pad"+std::to_string(i+1);}
    Node root=styleTree(spec); std::string base; Node* session=styleSession(root,base); if(!session) return fail(StgBuildError::ValidationFailed,"missing generated session");
    for(size_t i=0;i<s.elements.size();++i) {
        Node* scene=child(*session,std::string(kElementMappings[i].name)+".scn"); if(!scene)return fail(StgBuildError::ValidationFailed,"missing generated scene");
        scene->children.clear(); build::detail::X xml{"SCENE",{}, {}};
        const auto& el=s.elements[i];
        if(el.present) for(const auto& t:el.cvs[0].tracks) {
            std::string bytes; if(!midiFor(s,el,t,nullptr,bytes)) return fail(StgBuildError::UnsupportedEvent,"unsupported track event");
            const std::string name=std::string(names[t.role-1])+".pdc";
            auto pad=padClipTree({uint8_t(t.sound.bankMsb),uint8_t(t.sound.bankLsb),uint8_t(t.sound.program)}, {},1,uint32_t(s.tempoBpm));
            child(pad,"Main.mid")->payload=std::move(bytes);
            scene->children.push_back(build::detail::branch(name,std::move(pad.children)));
            xml.kids.push_back({"RESOURCE",{{"name",name},{"track",std::to_string(t.role)},{"type","PadClip"}}, {}});
        }
        int power=0; for(int d=el.meter.denominator;d>1;d>>=1) ++power;
        build::detail::X meter{"TimeSignature",{{"beatsubdivisions","1"},{"denominator",std::to_string(power)},{"numerator",std::to_string(el.meter.numerator)}},{}};
        xml.kids.push_back({"PARAMS",{}, {meter,build::detail::tuning0()}});
        scene->children.push_back(build::detail::leaf("SceneDescription.xml",build::detail::xml(xml)));
    }
    return finish(root);
}
StgBuildResult patchStgTemplate(const std::string& input,const CanonicalStyle& s,bool strict) {
    auto check=preflight(s); if(!check.ok())return check;
    auto valid=validateNativeStg(input); if(!valid.ok())return fail(StgBuildError::InvalidTemplate,valid.error);
    auto tree=roottree::parse(reinterpret_cast<const uint8_t*>(input.data()),input.size()); std::string base;
    Node* session=styleSession(tree.root,base); if(!session)return fail(StgBuildError::InvalidTemplate,"missing style session");
    std::set<std::string> patched;
    for(size_t i=0;i<s.elements.size();++i) if(s.elements[i].present) {
        const auto& el=s.elements[i]; const std::string sceneName=std::string(kElementMappings[i].name)+".scn";
        Node* scene=child(*session,sceneName); if(!scene)return fail(StgBuildError::MissingTarget,sceneName);
        Node* desc=child(*scene,"SceneDescription.xml"); if(!desc)return fail(StgBuildError::InvalidTemplate,"missing scene description");
        stgxml::Element sceneXml; if(!stgxml::Parser(desc->payload).parse(sceneXml))return fail(StgBuildError::InvalidTemplate,"invalid scene description");
        const stgxml::Element* params=nullptr;
        for(const auto& c:sceneXml.children) if(c.name=="PARAMS") { if(params)return fail(StgBuildError::InvalidTemplate,"duplicate scene params"); params=&c; }
        const stgxml::Element* ts=nullptr;
        if(params) for(const auto& c:params->children) if(c.name=="TimeSignature") { if(ts)return fail(StgBuildError::InvalidTemplate,"duplicate scene time signature"); ts=&c; }
        unsigned num=0,denPow=0;
        if(!ts || !stgxml::number(*ts,"numerator",num) || !stgxml::number(*ts,"denominator",denPow) || denPow>7 ||
           num!=unsigned(el.meter.numerator) || (1u<<denPow)!=unsigned(el.meter.denominator))
            return fail(StgBuildError::InvalidTemplate,"scene time signature mismatch");
        for(const auto& t:el.cvs[0].tracks) {
            std::string name;
            for(const auto& resource:sceneXml.children) if(resource.name=="RESOURCE") {
                unsigned role=0; if(stgxml::number(resource,"track",role) && role==unsigned(t.role)) {
                    const auto* target=stgxml::attr(resource,"name"); if(!target || !name.empty())return fail(StgBuildError::InvalidTemplate,"duplicate track role"); name=*target;
                }
            }
            if(name.empty()) {if(strict)return fail(StgBuildError::MissingTarget,"track role missing");continue;}
            Node* clip=child(*scene,name); Node* mid=clip?child(*clip,"Main.mid"):nullptr;
            if(!mid || mid->kind!=Node::Leaf){if(strict)return fail(StgBuildError::MissingTarget,name);continue;}
            std::string bytes; if(!midiFor(s,el,t,&mid->payload,bytes))return fail(StgBuildError::UnsupportedEvent,"unsupported MIDI or event");
            mid->payload=std::move(bytes); patched.insert(base+"/"+sceneName+"/"+name+"/Main.mid");
        }
    }
    auto result=finish(tree.root); if(!result.ok())return result;
    auto preserved=verifyOpaqueLeavesPreserved(input,result.bytes,patched);
    if(!preserved.ok())return fail(StgBuildError::ValidationFailed,preserved.error);
    return result;
}
}
