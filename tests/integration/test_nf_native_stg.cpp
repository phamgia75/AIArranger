#include "media/panative/stg_native_writer.h"
#include "media/panative/stg_validator.h"
#include "media/panative/kst_builders.h"
#include "media/panative/stg_xml.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
using namespace ai_arranger::media::panative;
int main() {
    CanonicalStyle s; s.identity="synthetic"; s.provenance="generated";
    for (size_t idx = 0; idx < s.elements.size(); ++idx) {
        auto& e = s.elements[idx];
        e.present=true; e.loop=(idx>=3&&idx<=6); e.oneShot=!e.loop; e.bars=1; e.loopEnd=1536; CanonicalCv cv; CanonicalTrack t; t.role=2; t.sound.selectionKnown=true;
        CanonicalEvent n; n.tick=0; n.duration=384; n.pitch=60; n.velocity=90; t.events.push_back(n);
        cv.tracks.push_back(t); e.cvs.push_back(cv);
    }
    auto result=buildStructuralStg(s); assert(result.ok()); assert(validateNativeStg(result.bytes).ok());
    auto tree=roottree::parse(reinterpret_cast<const uint8_t*>(result.bytes.data()),result.bytes.size()); assert(tree.ok);
    std::string reserialized,error; assert(roottree::write(tree.root,reserialized,error)); assert(reserialized==result.bytes);
    auto find=[](roottree::Node& n,const std::string& name)->roottree::Node* { for(auto& c:n.children) if(c.name==name)return &c; return nullptr; };
    auto* main=find(tree.root,"Main.ssn"); auto* song=find(*main,"SongStyle1.scn"); auto* clip=find(*song,"Synthetic.stc");
    auto* session=find(*clip,"Main.ssn"); auto* scene=find(*session,"Intro1.scn"); auto* drum=find(*scene,"Drum.pdc"); auto* midi=find(*drum,"Main.mid");
    // NF-12A: Clean compatible template preserves verified tick-0 GM System On header and matching Stage Tempo/Signature.
    auto head=build::detail::head(true,120); build::detail::select(head,{0,0,0});
    head.push_back({0,6,std::string("\xf0\x05\x7e\x7f\x09\x01\xf7",7)});
    midi->payload=build::detail::smf(1,{build::detail::track(head,1536),build::detail::notesTrack({},1536)});
    auto* stageDesc=find(tree.root,"StageDescription.xml");
    assert(stageDesc!=nullptr && stageDesc->payload.find("<Tempo value=\"120\" />")!=std::string::npos &&
           stageDesc->payload.find("<Signature value=\"4/4\" />")!=std::string::npos);
    std::string input; assert(roottree::write(tree.root,input,error)); assert(validateNativeStg(input).ok());
    s.elements[0].cvs[0].tracks[0].events[0].pitch=65;
    auto patched=patchStgTemplate(input,s); assert(patched.ok()); assert(validateNativeStg(patched.bytes).ok());
    assert(patched.templateCompatibility.audited && patched.templateCompatibility.compatible);
    auto after=roottree::parse(reinterpret_cast<const uint8_t*>(patched.bytes.data()),patched.bytes.size()); assert(after.ok);
    auto* afterMain=find(after.root,"Main.ssn"); auto* afterSong=find(*afterMain,"SongStyle1.scn"); auto* afterClip=find(*afterSong,"Synthetic.stc");
    auto* afterSession=find(*afterClip,"Main.ssn"); auto* afterScene=find(*afterSession,"Intro1.scn"); auto* afterDrum=find(*afterScene,"Drum.pdc");
    assert(find(*afterDrum,"Main.mid")->payload.find(std::string("\x90\x41\x5a",3))!=std::string::npos);
    assert(find(after.root,"StageDescription.xml")->payload==stageDesc->payload);
    assert(verifyOpaqueLeavesPreserved(input,patched.bytes,{"/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/Intro1.scn/Drum.pdc/Main.mid", "/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/Intro2.scn/Drum.pdc/Main.mid", "/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/CountIn.scn/Drum.pdc/Main.mid", "/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/Var1.scn/Drum.pdc/Main.mid", "/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/Var2.scn/Drum.pdc/Main.mid", "/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/Var3.scn/Drum.pdc/Main.mid", "/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/Var4.scn/Drum.pdc/Main.mid", "/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/Fill1.scn/Drum.pdc/Main.mid", "/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/Fill2.scn/Drum.pdc/Main.mid", "/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/Fill3.scn/Drum.pdc/Main.mid", "/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/Fill4.scn/Drum.pdc/Main.mid", "/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/Break.scn/Drum.pdc/Main.mid", "/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/End1.scn/Drum.pdc/Main.mid", "/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/End2.scn/Drum.pdc/Main.mid", "/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/End3.scn/Drum.pdc/Main.mid"}).ok());
    // NF-12A Families 8 & 10: unverified Korg SysEx and unknown container leaves MUST fail closed (even with strict=false).
    {
        auto unkTree=roottree::parse(reinterpret_cast<const uint8_t*>(input.data()),input.size());
        auto* uDrum=find(*find(*find(*find(*find(unkTree.root,"Main.ssn"),"SongStyle1.scn"),"Synthetic.stc"),"Main.ssn"),"Intro1.scn");
        find(*uDrum,"Drum.pdc")->children.push_back(build::detail::leaf("Unknown.xml","<PARAMS opaque=\"yes\"/>"));
        std::string unkBytes; assert(roottree::write(unkTree.root,unkBytes,error));
        assert(patchStgTemplate(unkBytes,s,true).error==StgBuildError::IncompatibleTemplate);
        assert(patchStgTemplate(unkBytes,s,false).error==StgBuildError::IncompatibleTemplate);
    }
    {
        auto sxTree=roottree::parse(reinterpret_cast<const uint8_t*>(input.data()),input.size());
        auto* sDrum=find(*find(*find(*find(*find(*find(sxTree.root,"Main.ssn"),"SongStyle1.scn"),"Synthetic.stc"),"Main.ssn"),"Intro1.scn"),"Drum.pdc");
        auto sxHead=build::detail::head(true,120); build::detail::select(sxHead,{0,0,0});
        sxHead.push_back({0,6,std::string("\xf0\x04\x42\x7f\x01\xf7",6)});
        find(*sDrum,"Main.mid")->payload=build::detail::smf(1,{build::detail::track(sxHead,1536),build::detail::notesTrack({},1536)});
        std::string sxBytes; assert(roottree::write(sxTree.root,sxBytes,error));
        assert(patchStgTemplate(sxBytes,s,true).error==StgBuildError::IncompatibleTemplate);
        assert(patchStgTemplate(sxBytes,s,false).error==StgBuildError::IncompatibleTemplate);
    }
    assert(validateNativeStg("MThd").code==StgValidationCode::DisguisedMidiRejected);
    assert(!validateNativeStg(input.substr(0,input.size()-1)).ok()); assert(!validateNativeStg(input+"x").ok());
    auto rejectStage=[&](const std::string& xml) {
        auto t=roottree::parse(reinterpret_cast<const uint8_t*>(input.data()),input.size());
        find(t.root,"StageDescription.xml")->payload=xml; std::string b; assert(roottree::write(t.root,b,error));
        assert(validateNativeStg(b).code==StgValidationCode::InvalidStructure);
    };
    rejectStage("<STAGE version=\"1\" release=\"2\">");
    rejectStage("<STAGE version=\"1\" release=\"2\"></OTHER>");
    rejectStage("<STAGE version=\"1\" version=\"1\" release=\"2\"/>");
    rejectStage("<!-- <STAGE version=\"1\" release=\"2\"/> --><OTHER/>");
    rejectStage("<OTHER value=\"&lt;STAGE version=&quot;1&quot; release=&quot;2&quot;/&gt;\"/>");
    rejectStage("<STAGE version=\"1\" release=\"2\"/>trailing");
    rejectStage("<STAGE version=\"1\" release=\"2\"/><!-- unclosed");
    rejectStage("<STAGE version=\"1\" release=\"2\"/><?unclosed");
    rejectStage(std::string("<STAGE\0/>",9));
    auto rejectSession=[&](const std::string& value,const std::string& replacement) {
        auto t=roottree::parse(reinterpret_cast<const uint8_t*>(input.data()),input.size());
        auto* rootMain=find(t.root,"Main.ssn"); auto* sc=find(*rootMain,"SongStyle1.scn"); auto* st=find(*sc,"Synthetic.stc");
        auto* ses=find(*st,"Main.ssn"); auto* desc=find(*ses,"SessionDescription.xml");
        auto at=desc->payload.find(value); assert(at!=std::string::npos); desc->payload.replace(at,value.size(),replacement);
        std::string b; assert(roottree::write(t.root,b,error)); assert(validateNativeStg(b).code==StgValidationCode::InvalidStructure);
    };
    rejectSession("scenenum=\"1\"","scenenum=\"-1\"");
    rejectSession("scenenum=\"1\"","scenenum=\"4294967296\"");
    rejectSession("role=\"4\"","role=\"xyz\"");
    rejectSession("role=\"4\"","role=\"-1\"");
    rejectSession("role=\"4\"","role=\"4294967296\"");
    rejectSession("name=\"Intro1.scn\"","name=\"Unknown.scn\"");
    stgxml::Element xmlRoot; std::string nested;
    for(int i=0;i<65;++i) nested+="<a>"; for(int i=0;i<65;++i) nested+="</a>";
    assert(!stgxml::Parser(nested).parse(xmlRoot));
    midi=find(*drum,"Main.mid"); midi->payload[12]=0; std::string invalid; assert(roottree::write(tree.root,invalid,error));
    assert(validateNativeStg(invalid).code==StgValidationCode::InvalidMidi);
    auto userHead=build::detail::head(true,120); build::detail::select(userHead,{121,64,0});
    midi->payload=build::detail::smf(1,{build::detail::track(userHead,1536),build::detail::notesTrack({},1536)});
    assert(roottree::write(tree.root,invalid,error)); assert(validateNativeStg(invalid).code==StgValidationCode::UserBankRejected);
    const std::string midiPath="/Main.ssn/SongStyle1.scn/Synthetic.stc/Main.ssn/Intro1.scn/Drum.pdc/Main.mid";
    auto parseInput=[&] { auto t=roottree::parse(reinterpret_cast<const uint8_t*>(input.data()),input.size()); assert(t.ok); return t; };
    auto introDrum=[&](roottree::Tree& t) {
        auto* m=find(t.root,"Main.ssn"); auto* so=find(*m,"SongStyle1.scn"); auto* c=find(*so,"Synthetic.stc");
        auto* se=find(*c,"Main.ssn"); auto* sc=find(*se,"Intro1.scn"); return find(*sc,"Drum.pdc");
    };
    auto encode=[&](const roottree::Tree& t) { std::string b; assert(roottree::write(t.root,b,error)); return b; };
    // P0-1: case variants must not evade MIDI or XML checks.
    auto mixed=parseInput(); mixed.root.children.push_back(build::detail::leaf("Extra.MID",midi->payload));
    assert(!validateNativeStg(encode(mixed)).ok());
    mixed=parseInput(); mixed.root.children.push_back(build::detail::leaf("Extra.XML","<ok/>")); assert(!validateNativeStg(encode(mixed)).ok());
    // P0-2: reordering siblings changes the preserved tree even if payloads match.
    auto reordered=parseInput(); std::swap(reordered.root.children[0],reordered.root.children[1]);
    assert(!verifyOpaqueLeavesPreserved(input,encode(reordered),{}).ok());
    // P1-1: a required MIDI branch cannot stand in for a leaf.
    auto branchMidi=parseInput(); auto* fake=find(*introDrum(branchMidi),"Main.mid"); fake->kind=roottree::Node::Branch; fake->payload.clear();
    assert(!validateNativeStg(encode(branchMidi)).ok());
    // P1-2: identical SysEx bytes at a different tick or in a different track are not preserved.
    auto moveSysex=parseInput(); auto* moveMid=find(*introDrum(moveSysex),"Main.mid");
    auto cleanHead=build::detail::head(true,120); build::detail::select(cleanHead,{0,0,0});
    auto shifted=cleanHead; shifted.push_back({1,6,std::string("\xf0\x05\x7e\x7f\x09\x01\xf7",7)});
    moveMid->payload=build::detail::smf(1,{build::detail::track(shifted,1536),build::detail::notesTrack({},1536)});
    assert(!verifyOpaqueLeavesPreserved(input,encode(moveSysex),{midiPath}).ok());
    std::vector<build::detail::Ev> moved={{0,6,std::string("\xf0\x05\x7e\x7f\x09\x01\xf7",7)}};
    moveMid->payload=build::detail::smf(1,{build::detail::track(cleanHead,1536),build::detail::track(moved,1536)});
    assert(!verifyOpaqueLeavesPreserved(input,encode(moveSysex),{midiPath}).ok());
    // P1-3: a user bank is rejected even without a program change, including running status.
    auto dangling=parseInput(); std::vector<build::detail::Ev> bank={{0,0,{char(0xb2),0,char(121)}},{1,0,{char(32),char(64)}}};
    dangling.root.children.push_back(build::detail::leaf("Extra.mid",build::detail::smf(0,{build::detail::track(bank,2)})));
    assert(validateNativeStg(encode(dangling)).code==StgValidationCode::UserBankRejected);
    // P2-1: reject invalid absent-element and XML time-signature meters.
    auto badMeter=s; badMeter.elements[0].present=false; badMeter.elements[0].cvs.clear(); badMeter.elements[0].meter={-5,0};
    assert(buildStructuralStg(badMeter).error==StgBuildError::InvalidCanonicalStyle);
    auto badXml=parseInput(); auto* badMain=find(badXml.root,"Main.ssn"); auto* badSong=find(*badMain,"SongStyle1.scn"); auto* badClip=find(*badSong,"Synthetic.stc");
    auto* badSession=find(*badClip,"Main.ssn"); auto* badScene=find(*badSession,"Intro1.scn"); auto* badDesc=find(*badScene,"SceneDescription.xml");
    const auto validSceneXml=badDesc->payload;
    auto badAt=badDesc->payload.find("numerator=\"4\""); assert(badAt!=std::string::npos); badDesc->payload.replace(badAt,13,"numerator=\"0\"");
    assert(!validateNativeStg(encode(badXml)).ok());
    badDesc->payload=validSceneXml; badAt=badDesc->payload.find("denominator=\"2\""); assert(badAt!=std::string::npos); badDesc->payload.replace(badAt,15,"denominator=\"-1\"");
    assert(!validateNativeStg(encode(badXml)).ok());
    badDesc->payload=validSceneXml; badAt=badDesc->payload.find("beatsubdivisions=\"1\""); assert(badAt!=std::string::npos); badDesc->payload.replace(badAt,20,"beatsubdivisions=\"0\"");
    assert(!validateNativeStg(encode(badXml)).ok());
    // P2-3: an explicit user-bank flag takes precedence over invalid address metadata.
    auto flagged=s; flagged.elements[0].cvs[0].tracks[0].sound.isUserBank=true;
    assert(buildStructuralStg(flagged).error==StgBuildError::UserBankRejected);
    assert(patchStgTemplate(input,flagged).error==StgBuildError::UserBankRejected);
    // P2-5: bare clip stems and unlinked extra style clips are rejected.
    auto extraClip=parseInput(); auto* extraSong=find(*find(extraClip.root,"Main.ssn"),"SongStyle1.scn");
    auto extra=*find(*extraSong,"Synthetic.stc"); extra.name="Other.stc"; extraSong->children.push_back(extra);
    assert(!validateNativeStg(encode(extraClip)).ok());
    auto bare=parseInput(); auto* bareSong=find(*find(bare.root,"Main.ssn"),"SongStyle1.scn");
    find(*bareSong,"Synthetic.stc")->name=".stc"; auto* bareDesc=find(*bareSong,"SceneDescription.xml");
    auto bareAt=bareDesc->payload.find("Synthetic.stc"); assert(bareAt!=std::string::npos); bareDesc->payload.replace(bareAt,13,".stc");
    assert(!validateNativeStg(encode(bare)).ok());
    auto barePad=parseInput(); auto* bm=find(barePad.root,"Main.ssn"); auto* bs=find(*bm,"SongStyle1.scn"); auto* bc=find(*bs,"Synthetic.stc"); auto* bses=find(*bc,"Main.ssn"); auto* bscene=find(*bses,"Intro1.scn");
    find(*bscene,"Drum.pdc")->name=".pdc"; auto* bdesc=find(*bscene,"SceneDescription.xml"); auto bp=bdesc->payload.find("Drum.pdc"); assert(bp!=std::string::npos); bdesc->payload.replace(bp,8,".pdc");
    assert(!validateNativeStg(encode(barePad)).ok());
    s.elements[0].cvs.push_back(s.elements[0].cvs[0]); s.elements[0].cvs[1].cvIndex=2;
    assert(buildStructuralStg(s).error==StgBuildError::UnresolvedMultiCvNativeEncoding);
    assert(patchStgTemplate(input,s).error==StgBuildError::UnresolvedMultiCvNativeEncoding);
    s.elements[0].cvs.pop_back(); s.elements[0].cvs[0].tracks[0].sound.selectionKnown=false;
    assert(buildStructuralStg(s).error==StgBuildError::UnresolvedSoundSelection);
    assert(patchStgTemplate(input,s).error==StgBuildError::UnresolvedSoundSelection);
    s.elements[0].cvs[0].tracks[0].sound.selectionKnown=true;
    auto& sound=s.elements[0].cvs[0].tracks[0].sound; sound.bankMsb=121; sound.bankLsb=64; sound.isUserBank=true;
    assert(buildStructuralStg(s).error==StgBuildError::UserBankRejected);
    assert(patchStgTemplate(input,s).error==StgBuildError::UserBankRejected);
}
