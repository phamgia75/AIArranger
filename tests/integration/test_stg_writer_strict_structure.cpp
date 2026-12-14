// Strict structural checks in buildStructuralStg: a missing Var1 or an unencodable Known track parameter is
// rejected with StrictStructureRejected; a same-pitch overlap is written with a warning (real Pa5X Styles contain
// them); a clean style builds with no finding and no warning.
#include "media/panative/stg_native_writer.h"
#include "media/panative/stg_validator.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <string>
using namespace ai_arranger::media::panative;

namespace {
CanonicalStyle cleanStyle() {
    CanonicalStyle s; s.identity = "synthetic"; s.provenance = "generated";
    for (size_t idx = 0; idx < s.elements.size(); ++idx) {
        auto& e = s.elements[idx];
        e.present = true; e.loop = (idx >= 3 && idx <= 6); e.oneShot = !e.loop; e.bars = 1; e.loopEnd = 1536;
        CanonicalCv cv; CanonicalTrack t; t.role = 2; t.sound.selectionKnown = true;
        for (int k = 0; k < 4; ++k) {   // four quarter notes on the same pitch, back to back (touching, not overlapping)
            CanonicalEvent n; n.tick = 384 * k; n.duration = 384; n.pitch = 60; n.velocity = 90; t.events.push_back(n);
        }
        cv.tracks.push_back(t); e.cvs.push_back(cv);
    }
    return s;
}
void drop(CanonicalStyle& s, size_t idx) { s.elements[idx].present = false; s.elements[idx].cvs.clear(); }
bool rejected(const CanonicalStyle& s, const std::string& needle) {
    const auto r = buildStructuralStg(s);
    return r.error == StgBuildError::StrictStructureRejected && r.bytes.empty() && r.message.find(needle) != std::string::npos;
}
}  // namespace

int main() {
    // Clean style: no findings, builds, validates.
    auto clean = cleanStyle();
    assert(strictStructuralFindings(clean).empty());
    const auto ok = buildStructuralStg(clean);
    assert(ok.ok() && validateNativeStg(ok.bytes).ok() && ok.warnings.empty());

    // Var1 absent.
    { auto s = cleanStyle(); drop(s, 3); assert(rejected(s, "Var1 is missing")); }
    // Other elements may be absent.
    { auto s = cleanStyle(); drop(s, 0); drop(s, 11); assert(buildStructuralStg(s).ok()); }

    // Same pitch re-struck while still sounding: written, with one warning.
    { auto s = cleanStyle(); s.elements[4].cvs[0].tracks[0].events[1].tick = 300;
      assert(strictStructuralFindings(s).empty());
      const auto r = buildStructuralStg(s);
      assert(r.ok() && validateNativeStg(r.bytes).ok());
      assert(r.warnings.size() == 1u && r.warnings[0] == "Var2 role 2: pitch 60 re-struck at tick 300 while still sounding"); }
    // A different pitch may overlap.
    { auto s = cleanStyle(); auto& ev = s.elements[4].cvs[0].tracks[0].events; ev[1].tick = 300; ev[1].pitch = 64;
      const auto r = buildStructuralStg(s); assert(r.ok() && r.warnings.empty()); }
    // A failed build carries no warnings.
    { auto s = cleanStyle(); s.elements[4].cvs[0].tracks[0].events[1].tick = 300; drop(s, 3);
      const auto r = buildStructuralStg(s); assert(!r.ok() && r.warnings.empty()); }

    // Every track parameter that is Known but not encodable.
    const char* names[] = {"chordFollow", "ntr", "ntt", "limitLow", "limitHigh", "wrap", "bassInv", "guitarMode", "retrigger"};
    for (int p = 0; p < 9; ++p) {
        auto s = cleanStyle(); auto& t = s.elements[7].cvs[0].tracks[0];
        Parameter* params[] = {&t.chordFollow, &t.ntr, &t.ntt, &t.limitLow, &t.limitHigh, &t.wrap, &t.bassInv, &t.guitarMode, &t.retrigger};
        params[p]->state = Knowledge::Known; params[p]->value = 1;
        assert(rejected(s, std::string("Fill1 role 2: ") + names[p] + " is set but cannot be written yet"));
    }
    // Unsupported is not Known and still passes.
    { auto s = cleanStyle(); s.elements[7].cvs[0].tracks[0].chordFollow.state = Knowledge::Unsupported; assert(buildStructuralStg(s).ok()); }

    // Several findings: the message names the first and counts the rest.
    { auto s = cleanStyle(); drop(s, 3); s.elements[7].cvs[0].tracks[0].ntt.state = Knowledge::Known;
      assert(strictStructuralFindings(s).size() == 2u); assert(rejected(s, "Var1 is missing (+1 more)")); }

    // Existing hard rules still win: a user bank is still refused as NATIVE_SOUND_WRITE_HOLD, before the strict checks.
    { auto s = cleanStyle(); drop(s, 3); auto& snd = s.elements[0].cvs[0].tracks[0].sound;
      snd.bankMsb = 121; snd.bankLsb = 64; snd.isUserBank = true;
      assert(buildStructuralStg(s).error == StgBuildError::UserBankRejected); }
    return 0;
}
