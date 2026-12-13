#include "media/panative/stg_resource_resolver.h"
#include "media/panative/stg_validator.h"
#include "exporters/korg/pa5x_sound_matcher.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <locale>
#include <algorithm>
using namespace ai_arranger::media::panative;
struct Grouping : std::numpunct<char> { char do_thousands_sep() const override { return chr(); } std::string do_grouping() const override { return "\1"; } static char chr() { return char(44); } };

static void checkCatalogLineage(CanonicalStyle style) {
    using namespace ai_arranger::exporters::korg;
    using namespace ai_arranger::exporters::korg::quality;
    using ai_arranger::uasf::TrackRole;

    SoundMatchOptions options;
    options.enable_factory_catalog = true;
    options.enable_gm2_family_fallback = true;
    const auto bell = matchTrackSound(
        profileTrackTimbre(0, 0, 88, "Bell", TrackRole::Accompaniment, {}, {}, 15, 15), {}, nullptr, options);
    const auto missing = matchTrackSound(
        profileTrackTimbre(-1, -1, -1, "User 5", TrackRole::Accompaniment, {}, {}, 15, 15), {}, nullptr, options);
    auto& acc5 = style.elements[0].cvs[0].tracks[7].sound;

    assert(bell.selected && bell.hasSourceSignalConflict() && bell.isFallbackLandingOnCatalogAddress());
    assert(std::string_view(bell.lineageKind()) == "GM2_FAMILY_FALLBACK");
    acc5 = {bell.selected->msb, bell.selected->lsb, bell.selected->pc, true, false, {}, {}};
    const auto catalog = resolveResourceDependencies(style);
    assert(catalog.canEmitNativeStg && catalog.entries[7].status == ResourceStatus::FactoryCatalogMatch);
    assert(catalog.entries[7].sourceTriple == SoundTriple({121, 0, 11}));
    assert(catalog.entries[7].resolvedTriple == catalog.entries[7].sourceTriple);

    assert(missing.selected && !missing.hasSourceSignalConflict() && !missing.isFallbackLandingOnCatalogAddress());
    assert(std::string_view(missing.lineageKind()) == "GM2_FAMILY_FALLBACK");
    acc5 = {missing.selected->msb, missing.selected->lsb, missing.selected->pc, true, false, {}, {}};
    const auto fallback = resolveResourceDependencies(style);
    assert(fallback.canEmitNativeStg && fallback.entries[7].status == ResourceStatus::FactoryGm2Fallback);
    assert(fallback.entries[7].resolvedTriple == SoundTriple({121, 0, 0}));

    acc5 = {-1, -1, -1, false, false, {}, {}};
    const auto invalid = resolveResourceDependencies(style);
    assert(!invalid.canEmitNativeStg && invalid.invalidCount == 1);
    assert(invalid.entries[7].status == ResourceStatus::InvalidSoundAddress);
    const auto write = resolveBeforeWrite(style);
    assert(!write.ok() && write.bytes.empty());
}

int main() {
    CanonicalStyle s; s.identity="synthetic"; s.provenance="generated";
    for(int i: {0,3}) { auto& el=s.elements[i]; el.present=true; el.loop=(i==3); el.oneShot=!el.loop; el.bars=1; el.loopEnd=1536; CanonicalCv cv;
        for(int role=1;role<=8;++role) { CanonicalTrack t; t.role=role; t.sound.selectionKnown=true; t.sound.bankMsb=(role==2||role==3)?120:121; t.sound.program=(role==2||role==3)?40:1; CanonicalEvent n; n.duration=384; n.pitch=60; n.velocity=90; t.events.push_back(n); cv.tracks.push_back(t); }
        cv.tracks[7].sound.bankMsb=0; cv.tracks[7].sound.program=99; el.cvs.push_back(cv);
    }
    auto m=resolveResourceDependencies(s); assert(m.canEmitNativeStg && m.totalActiveTracks==16 && m.factoryCatalogCount==14 && m.gm2FallbackCount==2 && m.blockedUserBankCount==0 && m.invalidCount==0);
    assert(formatManifestJson(m)==formatManifestJson(resolveResourceDependencies(s))); assert(formatManifestText(m)==formatManifestText(resolveResourceDependencies(s)));
    auto copy=s; assert(applyResolvedFactorySounds(copy,m)); auto result=buildStructuralStg(copy); assert(result.ok()); assert(validateNativeStg(result.bytes).ok()); assert(resolveBeforeWrite(s).ok());
    checkCatalogLineage(s);
    for(int lsb=64;lsb<=75;++lsb) for(int role: {1,2}) { auto bad=s; auto& t=bad.elements[0].cvs[0].tracks[role-1]; t.sound.bankMsb=role==1?121:120; t.sound.bankLsb=lsb;
        auto blocked=resolveResourceDependencies(bad,{{{t.sound.bankMsb,lsb,t.sound.program},"slot\"\\\n"}}); assert(!blocked.canEmitNativeStg && blocked.blockedUserBankCount==1 && blocked.entries[role-1].readOnlyObserved); assert(formatManifestJson(blocked).find("slot\\\"\\\\\\u000a")!=std::string::npos); assert(!applyResolvedFactorySounds(bad,blocked));
        assert(blocked.entries[role-1].status == ResourceStatus::BlockedUserBankHold);
        const auto write = resolveBeforeWrite(bad);
        const auto patch = resolveBeforePatch(result.bytes, bad);
        assert(!write.ok() && write.bytes.empty() && !patch.ok() && patch.bytes.empty());
    }
    auto bad=s; auto& sound=bad.elements[0].cvs[0].tracks[0].sound; sound={}; sound.isUserBank=true; auto blocked=resolveResourceDependencies(bad); assert(blocked.blockedUserBankCount==1 && !applyResolvedFactorySounds(bad,blocked));
    for(int value: {-1,128}) for(int field=0;field<3;++field) { bad=s; auto& x=bad.elements[0].cvs[0].tracks[0].sound; if(field==0)x.bankMsb=value; if(field==1)x.bankLsb=value; if(field==2)x.program=value; assert(resolveResourceDependencies(bad).invalidCount==1); }
    bad=s; bad.elements[0].cvs[0].tracks[1].sound.bankMsb=121; assert(resolveResourceDependencies(bad).invalidCount==1);
    assert(!resolveResourceDependencies(CanonicalStyle{}).canEmitNativeStg);
    bad=s; bad.elements[0].cvs[0].tracks[0].sound.selectionKnown=false; assert(resolveResourceDependencies(bad).invalidCount==1); assert(!applyResolvedFactorySounds(bad,resolveResourceDependencies(bad)));
    bad=s; bad.elements[0].cvs[0].tracks[0].sound.isUserBank=true; assert(!applyResolvedFactorySounds(bad,m));
    auto multi=s; multi.elements[0].cvs.push_back(multi.elements[0].cvs[0]); multi.elements[0].cvs[1].cvIndex=2; assert(resolveResourceDependencies(multi).totalActiveTracks==24);
    assert(m.entries[7].resolvedTriple==SoundTriple({121,0,99}));
    assert(m.entries[0].hardwareVerified==false && m.entries[0].epistemicLabel=="DOCUMENTED_NOT_HW_VERIFIED");
    assert((m.holdNotices==std::vector<std::string>{"NATIVE_SOUND_WRITE_HOLD=ACTIVE","hardwareVerified=false","l3Status=NOT_TESTED"}));
    for(const auto& forbidden: {".PCG","RAM.KMP","PCM/","USERDK","OC31"}) assert(result.bytes.find(forbidden)==std::string::npos);
    assert(resolveBeforePatch(result.bytes,s).ok());
    bad=s; bad.elements[0].cvs[0].tracks[0].events.clear(); bad.elements[0].cvs[0].tracks[0].sound.bankMsb=0;
    auto noNotes=resolveResourceDependencies(bad); assert(noNotes.canEmitNativeStg && noNotes.totalActiveTracks==16 && noNotes.entries[0].resolvedTriple==SoundTriple({121,0,1}));
    auto noNotesCopy=bad; assert(applyResolvedFactorySounds(noNotesCopy,noNotes)); assert(noNotesCopy.elements[0].cvs[0].tracks[0].sound.bankMsb==121); assert(resolveBeforeWrite(bad).ok()); assert(resolveBeforePatch(result.bytes,bad).ok());
    bad.elements[0].cvs[0].tracks[0].sound.program=128; assert(!resolveResourceDependencies(bad).canEmitNativeStg);
    bad=s; bad.elements[0].cvs[0].tracks[0].sound.bankMsb=120; assert(resolveResourceDependencies(bad).invalidCount==1);
    for(auto kind:{EventKind::ControlChange,EventKind::Sustain,EventKind::Expression,EventKind::Mix}) for(int controller:{0,32}) {
        bad=s; auto& t=bad.elements[0].cvs[0].tracks[0]; CanonicalEvent e; e.kind=kind; e.controller=controller; e.value=controller==32?64:120;
        t.events.push_back(e); auto report=resolveResourceDependencies(bad);
        if(controller==32) assert(report.blockedUserBankCount==1); else assert(report.invalidCount==1);
        assert(!report.canEmitNativeStg); auto write=resolveBeforeWrite(bad); auto patch=resolveBeforePatch(result.bytes,bad);
        assert(!write.ok() && write.bytes.empty() && !patch.ok() && patch.bytes.empty());
    }
    bad=s; { auto& t=bad.elements[0].cvs[0].tracks[0]; CanonicalEvent a; a.kind=EventKind::ControlChange; a.controller=0; a.value=120; t.events.push_back(a); a.controller=32; a.value=64; t.events.push_back(a); }
    assert(resolveResourceDependencies(bad).blockedUserBankCount==1);
    bad=s; { auto& t=bad.elements[0].cvs[0].tracks[0]; t.events.clear(); t.sound.bankMsb=0; t.sound.bankLsb=64; CanonicalEvent e; e.kind=EventKind::ControlChange; e.controller=0; e.value=121; t.events.push_back(e); }
    assert(resolveResourceDependencies(bad).blockedUserBankCount==1 && resolveBeforeWrite(bad).bytes.empty() && resolveBeforePatch(result.bytes,bad).bytes.empty());
    for(int program:{99,127}) { bad=s; auto& x=bad.elements[0].cvs[0].tracks[1].sound; x.bankMsb=0; x.program=program; auto report=resolveResourceDependencies(bad); assert(report.invalidCount==1 && !report.canEmitNativeStg); }
    bad=s; bad.elements[0].cvs[0].tracks[1].sound={0,0,8,true,false,{},{}}; assert(resolveResourceDependencies(bad).entries[1].resolvedTriple==SoundTriple({120,0,8}));
    for(int bank:{120,121}) { bad=s; auto& x=bad.elements[0].cvs[0].tracks[bank==120?1:0].sound; x.bankLsb=76; assert(resolveResourceDependencies(bad).invalidCount==1); }
    bad=s; bad.elements[0].present=false; bad.elements[0].cvs[0].tracks[0].sound.isUserBank=true; { auto report=resolveResourceDependencies(bad); assert(report.invalidCount>=1 && report.blockedUserBankCount==1); }
    bad=s; bad.elements[0].cvs.clear(); assert(resolveResourceDependencies(bad).invalidCount==1);
    bad=s; bad.elements[0].cvs.push_back(bad.elements[0].cvs[0]); assert(resolveResourceDependencies(bad).invalidCount==1);
    for(int index:{0,7}) { bad=s; bad.elements[0].cvs[0].cvIndex=index; assert(resolveResourceDependencies(bad).invalidCount==1); }
    bad=s; bad.elements[0].cvs[0].tracks[1].role=1; assert(resolveResourceDependencies(bad).invalidCount==1);
    bad=s; bad.elements[0].cvs[0].tracks[1].role=9; assert(resolveResourceDependencies(bad).invalidCount==1);
    bad=s; auto& x=bad.elements[0].cvs[0].tracks[0].sound; x.bankLsb=64;
    std::vector<ReadOnlySlotObservation> slots={{{121,64,1},"z"},{{121,64,1},"a"},{{121,64,1},""}};
    auto first=resolveResourceDependencies(bad,slots); std::reverse(slots.begin(),slots.end()); auto second=resolveResourceDependencies(bad,slots);
    assert(first.entries[0].observedSlot=="a" && formatManifestJson(first)==formatManifestJson(second));
    slots={{{121,64,1},std::string(127,char(97))+"\xc3\xa9"}}; assert(resolveResourceDependencies(bad,slots).entries[0].observedSlot.size()==127);
    slots={{{121,64,1},std::string(126,char(97))+"\xc3\xa9"}}; assert(resolveResourceDependencies(bad,slots).entries[0].observedSlot.size()==128);
    slots={{{121,64,1},std::string("\xff\x7f",2)}}; auto sanitized=resolveResourceDependencies(bad,slots); auto json=formatManifestJson(sanitized); assert(json.find("\xff")==std::string::npos && json.find("\\u007f")!=std::string::npos);
    auto manual=m; manual.entries[0].role=std::string("\xff\x7f",2); json=formatManifestJson(manual); assert(json.find("\\u00ff\\u007f")!=std::string::npos);
    bad=s; bad.elements[0].cvs[0].tracks[0].sound={}; bad.elements[0].cvs[0].tracks[0].sound.isUserBank=true;
    assert(!resolveResourceDependencies(bad,{{{0,0,0},"a"}}).entries[0].readOnlyObserved);
    const auto original=std::locale(); const auto baseline=formatManifestJson(m); std::locale::global(std::locale(original,new Grouping)); assert(formatManifestJson(m)==baseline); std::locale::global(original);
    bad=s; bad.elements[0].cvs[0].tracks[0].sound.bankLsb=64; auto w=resolveBeforeWrite(bad); auto p=resolveBeforePatch(result.bytes,bad); assert(!w.ok() && w.bytes.empty() && !p.ok() && p.bytes.empty());

}
