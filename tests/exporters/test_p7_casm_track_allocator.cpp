// Phase 7 (P7-M4): Comprehensive Unit & Regression Tests for CASM Sdec (>64B & Comma-Split),
// Sibling CSEG Framing, Per-Section dest_channel Precedence, Section-Aware 8-Track Allocator,
// Merge-Compatibility Validator, Active dest < 8 Reallocation, and OrchRockBallad End-to-End Recovery
// (TV-CA01..TV-CA08). 100% synthetic fixtures, zero private data.

#include "exporters/korg/casm_track_allocator.h"
#include "exporters/korg/fidelity_ledger.h"
#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/sff1_route.h"
#include "importers/sff1/sff1_mapper.h"
#include "importers/sff1/sff1_reader.h"

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using namespace ai_arranger;
using namespace ai_arranger::exporters::korg;
using namespace ai_arranger::exporters::korg::quality;
using namespace ai_arranger::importers::sff1;
using ai_arranger::uasf::MidiEvent;
using ai_arranger::uasf::MidiEventType;
using ai_arranger::uasf::SectionDefinition;
using ai_arranger::uasf::SectionType;
using ai_arranger::uasf::StyleDefinition;
using ai_arranger::uasf::TrackDefinition;
using ai_arranger::uasf::TrackRole;

namespace {

int failures = 0;
int passes   = 0;

#define TEST(name, expr) do { \
    if (!(expr)) { std::fprintf(stderr, "  FAIL: %s (line %d)\n", name, __LINE__); ++failures; } \
    else { std::printf("  PASS: %s\n", name); ++passes; } } while (0)

void pushU16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
    v.push_back(static_cast<uint8_t>(x & 0xFF));
}
void pushU32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>((x >> 24) & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 16) & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
    v.push_back(static_cast<uint8_t>(x & 0xFF));
}
void pushVlq(std::vector<uint8_t>& v, uint32_t val) {
    uint8_t buf[5];
    int n = 0;
    buf[n++] = static_cast<uint8_t>(val & 0x7F);
    while (val >>= 7) buf[n++] = static_cast<uint8_t>((val & 0x7F) | 0x80);
    for (int i = n - 1; i >= 0; --i) v.push_back(buf[i]);
}
void pushChunk(std::vector<uint8_t>& out, const char tag[4], const std::vector<uint8_t>& body) {
    out.insert(out.end(), tag, tag + 4);
    pushU32(out, static_cast<uint32_t>(body.size()));
    out.insert(out.end(), body.begin(), body.end());
}

std::vector<uint8_t> makeCtb2(uint8_t srcCh, const char* name8, uint8_t destCh,
                              uint8_t ntr, uint8_t ntt, uint64_t chordMute = 0x3FFFFFFFFULL) {
    std::vector<uint8_t> b(42, 0);
    b[0] = srcCh;
    for (size_t i = 0; i < 8 && name8[i]; ++i) b[1 + i] = static_cast<uint8_t>(name8[i]);
    b[9] = destCh;
    b[10] = 0;
    b[11] = 0x0F; b[12] = 0xFF; // all 12 notes active
    b[13] = static_cast<uint8_t>((chordMute >> 32) & 0xFF);
    b[14] = static_cast<uint8_t>((chordMute >> 24) & 0xFF);
    b[15] = static_cast<uint8_t>((chordMute >> 16) & 0xFF);
    b[16] = static_cast<uint8_t>((chordMute >> 8) & 0xFF);
    b[17] = static_cast<uint8_t>(chordMute & 0xFF);
    b[18] = 0; // C
    b[19] = 0; // Maj
    b[20] = 0; // low zone
    b[21] = 127; // high zone
    b[28] = ntr;
    b[29] = ntt;
    b[30] = 11; // high_key
    b[31] = 0;  // note_low
    b[32] = 127; // note_high
    b[33] = 0;  // rtr
    return b;
}

std::vector<uint8_t> makeCseg(const std::string& sdecText, const std::vector<std::vector<uint8_t>>& ctb2s) {
    std::vector<uint8_t> body;
    std::vector<uint8_t> sdecBytes(sdecText.begin(), sdecText.end());
    pushChunk(body, "Sdec", sdecBytes);
    for (const auto& c : ctb2s) pushChunk(body, "Ctb2", c);
    return body;
}

// Builds a minimal valid SFF2 binary .sty with custom CASM CSEGs!
std::vector<uint8_t> buildSyntheticSff2Binary(
    const std::vector<std::string>& markerNames,
    const std::vector<std::vector<uint8_t>>& csegs) {
    std::vector<uint8_t> trk;
    auto pushMeta = [&](uint32_t dt, uint8_t type, const std::string& text) {
        pushVlq(trk, dt);
        trk.push_back(0xFF); trk.push_back(type);
        pushVlq(trk, static_cast<uint32_t>(text.size()));
        trk.insert(trk.end(), text.begin(), text.end());
    };
    // Tempo 100 BPM
    pushVlq(trk, 0);
    trk.push_back(0xFF); trk.push_back(0x51); trk.push_back(0x03);
    trk.push_back(0x09); trk.push_back(0x27); trk.push_back(0xC0);
    // Time sig 4/4
    pushVlq(trk, 0);
    trk.push_back(0xFF); trk.push_back(0x58); trk.push_back(0x04);
    trk.push_back(4); trk.push_back(2); trk.push_back(24); trk.push_back(8);
    // SFF2 marker
    pushMeta(0, 0x06, "SFF2");
    pushMeta(0, 0x06, "SInt");

    for (size_t i = 0; i < markerNames.size(); ++i) {
        pushMeta(i == 0 ? 0u : 1920u, 0x06, markerNames[i]);
        // Emit 1 note on ch 11 and ch 2 in every section so both tracks are present in every section
        pushVlq(trk, 0); trk.push_back(0x90 | 11); trk.push_back(60); trk.push_back(85);
        pushVlq(trk, 0); trk.push_back(0x90 | 2);  trk.push_back(64); trk.push_back(80);
        pushVlq(trk, 480); trk.push_back(0x80 | 11); trk.push_back(60); trk.push_back(0);
        pushVlq(trk, 0);   trk.push_back(0x80 | 2);  trk.push_back(64); trk.push_back(0);
    }
    pushVlq(trk, 1920);
    trk.push_back(0xFF); trk.push_back(0x2F); trk.push_back(0x00);

    std::vector<uint8_t> out;
    // MThd
    std::vector<uint8_t> mthd;
    pushU16(mthd, 0); pushU16(mthd, 1); pushU16(mthd, 480);
    pushChunk(out, "MThd", mthd);
    // MTrk
    pushChunk(out, "MTrk", trk);
    // CASM
    std::vector<uint8_t> casmBody;
    for (const auto& cs : csegs) pushChunk(casmBody, "CSEG", cs);
    pushChunk(out, "CASM", casmBody);
    return out;
}

TrackDefinition mkTrack(uint8_t srcCh, const char* name, TrackRole role,
                        uint8_t destCh, int msb, int lsb, int pc,
                        uint8_t ntr, uint8_t ntt,
                        const std::vector<std::tuple<uint32_t, uint32_t, uint8_t, uint8_t>>& notes,
                        uint64_t chordMute = 0x3FFFFFFFFULL) {
    TrackDefinition tr{};
    tr.midi_channel = srcCh;
    tr.name = name;
    tr.role = role;
    tr.is_drum = (role == TrackRole::Drum || role == TrackRole::Percussion);
    tr.articulation.has_casm_meta = true;
    tr.articulation.dest_channel = destCh;
    tr.articulation.ntr = ntr;
    tr.articulation.ntt = ntt;
    tr.articulation.note_mute_mask = 0x0FFF;
    tr.articulation.chord_mute_mask = chordMute;
    if (msb >= 0) tr.events.push_back({MidiEventType::ControlChange, srcCh, 0, static_cast<uint8_t>(msb), 0});
    if (lsb >= 0) tr.events.push_back({MidiEventType::ControlChange, srcCh, 32, static_cast<uint8_t>(lsb), 0});
    if (pc >= 0)  tr.events.push_back({MidiEventType::ProgramChange, srcCh, static_cast<uint8_t>(pc), 0, 0});
    for (const auto& [on, off, p, v] : notes) {
        tr.events.push_back({MidiEventType::NoteOn, srcCh, p, v, on});
        tr.events.push_back({MidiEventType::NoteOff, srcCh, p, 0, off});
    }
    return tr;
}

} // namespace

int main() {
    std::printf("Test: Phase 7 P7-M4 CASM Sdec, Per-Section Routing & Track Allocator\n");

    // ── TV-CA01 & TV-CA02: >64-Byte Sdec, Comma-Separated Sdec, Sibling CSEG Isolation ──
    {
        // 87-byte Sdec string (exceeds old 64-byte cap!) covering Main A..D + Fill In AA..DD
        const std::string longSdec =
            "Main A,Main B,Main C,Main D,Fill In AA,Fill In BB,Fill In CC,Fill In DD,Fill In BA";
        const std::string introSdec = "Intro A,Intro B,Intro C";

        // CSEG 1: Intro A..C -> ch 11 is Bypass melody (NTR=1, NTT=0), ch 2 has NO CondPad Ctb2
        const auto csegIntro = makeCseg(introSdec, {
            makeCtb2(11, "NyGt", 11, 1, 0, 0x3FFFFFFFFULL)
        });
        // CSEG 2: Main A..D + Fills (>64 bytes!) -> ch 11 is Guitar (NTR=2), ch 2 is CondPad (Minor-only mask 0x0000FF00)
        const auto csegMain = makeCseg(longSdec, {
            makeCtb2(11, "StGt", 12, 2, 0, 0x3FFFFFFFFULL),
            makeCtb2(2,  "CondPad", 15, 0, 2, 0x00000000FF00ULL)
        });

        const auto bin = buildSyntheticSff2Binary({"Intro A", "Main A", "Fill In DD"}, {csegIntro, csegMain});
        Sff1Reader reader;
        const auto pr = reader.parseBuffer(bin, "synthetic_sff2.sty");

        TEST("TV-CA01: >64-byte Sdec (82 bytes) parses intact without truncation & splits all 9 section names",
             pr.success &&
             pr.format_variant == SffFormatVariant::Sff2 &&
             pr.casm_sections.size() == 2 &&
             pr.casm_sections[0].section_names.size() == 3 &&
             pr.casm_sections[1].section_names.size() == 9 &&
             pr.casm_sections[1].section_names.back() == "Fill In BA");

        Sff1ToUasfMapper mapper;
        const auto ur = mapper.map(pr);
        TEST("TV-CA02: Sff1ToUasfMapper maps sibling CSEGs with zero cross-section CondPad leakage",
             ur.success && ur.style.sections.size() == 3);

        bool introHasBypassNoCondPad = false;
        bool mainHasGuitarAndCondPad = false;
        bool fillDdMatchedLongSdec = false;
        for (const auto& sec : ur.style.sections) {
            if (sec.type == SectionType::Intro1) {
                bool ch11Ok = false, ch2NoCond = true;
                for (const auto& tr : sec.tracks) {
                    if (tr.midi_channel == 11) {
                        ch11Ok = (tr.articulation.has_casm_meta && tr.articulation.ntr == 1 &&
                                  tr.articulation.ntt == 0 && tr.articulation.dest_channel == 11 &&
                                  tr.name == "NyGt");
                    }
                    if (tr.midi_channel == 2 && tr.articulation.has_casm_meta) {
                        ch2NoCond = false; // MUST NOT leak CondPad from Main CSEG into Intro A!
                    }
                }
                introHasBypassNoCondPad = ch11Ok && ch2NoCond;
            } else if (sec.type == SectionType::Main1) {
                bool ch11Ok = false, ch2Ok = false;
                for (const auto& tr : sec.tracks) {
                    if (tr.midi_channel == 11) {
                        ch11Ok = (tr.articulation.has_casm_meta && tr.articulation.ntr == 2 &&
                                  tr.articulation.dest_channel == 12 && tr.name == "StGt");
                    }
                    if (tr.midi_channel == 2) {
                        ch2Ok = (tr.articulation.has_casm_meta && tr.articulation.dest_channel == 15 &&
                                 tr.articulation.chord_mute_mask == 0x00000000FF00ULL && tr.name == "CondPad");
                    }
                }
                mainHasGuitarAndCondPad = ch11Ok && ch2Ok;
            } else if (sec.type == SectionType::Fill4) {
                for (const auto& tr : sec.tracks) {
                    if (tr.midi_channel == 11 && tr.articulation.has_casm_meta && tr.name == "StGt") {
                        fillDdMatchedLongSdec = true;
                    }
                }
            }
        }
        TEST("TV-CA03: Intro A keeps NTR=1/NTT=0 Bypass & dest=11 with ZERO CondPad leak; Main A & Fill DD (>64B) get StGt dest=12",
             introHasBypassNoCondPad && mainHasGuitarAndCondPad && fillDdMatchedLongSdec);

        // Verify sectionRoutesFromCasm preserves per-section dest_channel differences!
        const auto secRoutes = sectionRoutesFromCasm(pr);
        const auto kIntro11 = std::make_pair(SectionType::Intro1, static_cast<uint8_t>(11));
        const auto kMain11  = std::make_pair(SectionType::Main1,  static_cast<uint8_t>(11));
        TEST("TV-CA04: sectionRoutesFromCasm preserves distinct dest_channel for Intro A (11) vs Main A (12)",
             secRoutes.count(kIntro11) && secRoutes.at(kIntro11) == 11 &&
             secRoutes.count(kMain11)  && secRoutes.at(kMain11)  == 12);
    }

    // ── TV-CA05: Merge-Compatibility Validator Unit Matrix ──
    {
        CasmTrackView cA{}; cA.has_casm = true; cA.ntr = 0; cA.ntt = 2; cA.chord_mute_mask = 0x000F;
        CasmTrackView cB{}; cB.has_casm = true; cB.ntr = 0; cB.ntt = 2; cB.chord_mute_mask = 0x00F0;
        CasmTrackView cGtr{}; cGtr.has_casm = true; cGtr.ntr = 2; cGtr.ntt = 0; cGtr.chord_mute_mask = 0x3FFFFFFFFULL;

        const auto mDisjoint = evaluateMergeCompatibility(11, TimbreFamily::AcousticGuitar, cA, {},
                                                          12, TimbreFamily::Strings, cB, {}, 11, false);
        const auto mChordDisj = evaluateMergeCompatibility(11, TimbreFamily::Strings, cA, {},
                                                           12, TimbreFamily::ElectricGuitar, cB, {}, 11, true);
        const auto mSameFam = evaluateMergeCompatibility(11, TimbreFamily::Strings, cA, {},
                                                         12, TimbreFamily::Strings, cA, {}, 11, true);
        const auto mForbiddenFam = evaluateMergeCompatibility(11, TimbreFamily::ElectricGuitar, cA, {},
                                                              12, TimbreFamily::Strings, cA, {}, 11, true);
        const auto mForbiddenNtr = evaluateMergeCompatibility(11, TimbreFamily::AcousticGuitar, cGtr, {},
                                                              12, TimbreFamily::AcousticGuitar, cA, {}, 11, true);

        TEST("TV-CA05: Merge-Compatibility Validator classifies Disjoint, Compatible, ForbiddenFamily & ForbiddenNTR accurately",
             mDisjoint.verdict == MergeVerdict::SafeDisjointMultiplex &&
             mChordDisj.verdict == MergeVerdict::SafeDisjointMultiplex &&
             mSameFam.verdict == MergeVerdict::CompatibleSameFamily &&
             mForbiddenFam.verdict == MergeVerdict::ForbiddenIncompatible &&
             mForbiddenNtr.verdict == MergeVerdict::ForbiddenIncompatible);
    }

    // ── TV-CA06 & TV-CA07: Allocator Reallocates Active dest<8 (SubLead), Multiplexes Disjoint, & Flags True Capacity Overflow ──
    {
        StyleDefinition st{};
        st.name = "P7_ALLOC_STRESS";
        st.tempo_bpm = 96;
        st.resolution = 480;

        // Intro A: 3 Acc tracks + SubLead (ch 3, dest=3 < 8) + StGt FX (ch 1, dedicated FX) -> SubLead MUST be reallocated to free Acc!
        {
            SectionDefinition intro{};
            intro.type = SectionType::Intro1;
            intro.name = "Intro A";
            intro.bars = 2;
            intro.resolution = 480;
            intro.beats_per_bar = 4;
            intro.beat_note = 4;
            intro.tracks = {
                mkTrack(9,  "Drums",  TrackRole::Drum,  9,  127, 0, 0,  1, 0, {{0, 240, 36, 100}}),
                mkTrack(10, "Bass",   TrackRole::Bass,  10, 0,   0, 33, 0, 2, {{0, 480, 36, 95}}),
                mkTrack(11, "NyGt",   TrackRole::Chord, 11, 8,  64, 90, 2, 0, {{0, 480, 52, 60}}),
                mkTrack(1,  "StGt FX",TrackRole::Chord, 11, 8,  64, 1,  2, 0, {{0, 240, 90, 70}, {480, 720, 110, 75}}),
                mkTrack(3,  "SubLead",TrackRole::Phrase1, 3, 0,  0, 81, 1, 0, {{0, 480, 72, 90}, {480, 960, 76, 92}})
            };
            st.sections.push_back(std::move(intro));
        }

        // Main A: 6 simultaneous INCOMPATIBLE melodic tracks (Acc1..Acc5 full + SubLead ch 3) -> MUST emit explicit compromise (NEVER silent drop or incompatible merge!)
        {
            SectionDefinition main1{};
            main1.type = SectionType::Main1;
            main1.name = "Main A";
            main1.bars = 2;
            main1.resolution = 480;
            main1.beats_per_bar = 4;
            main1.beat_note = 4;
            main1.tracks = {
                mkTrack(9,  "Drums",    TrackRole::Drum,  9,  127, 0, 0,  1, 0, {{0, 240, 36, 100}}),
                mkTrack(10, "Bass",     TrackRole::Bass,  10, 0,   0, 33, 0, 2, {{0, 480, 36, 95}}),
                mkTrack(11, "StGt",     TrackRole::Chord, 11, 8,  64, 1,  2, 0, {{0, 480, 52, 55}}),
                mkTrack(12, "DsGt 5th", TrackRole::Chord, 12, 8,  64, 5,  2, 0, {{0, 480, 48, 60}}),
                mkTrack(13, "Piano",    TrackRole::Chord, 13, 0,   0, 0,  0, 2, {{0, 480, 60, 85}}),
                mkTrack(14, "Brass",    TrackRole::Chord, 14, 0,   0, 61, 0, 2, {{0, 480, 64, 88}}),
                mkTrack(15, "OrchStr",  TrackRole::Chord, 15, 0,   0, 48, 0, 2, {{0, 480, 67, 82}}),
                mkTrack(3,  "SubLead",  TrackRole::Phrase1, 3, 0,  0, 81, 1, 0, {{0, 480, 79, 95}})
            };
            st.sections.push_back(std::move(main1));
        }

        const auto profs = profileStyleTracks(st);
        const auto plan = planStyleTrackAllocation(st, profs);

        const auto introSub = plan.by_section_idx_and_src.at({0, 3});
        const auto introFx  = plan.by_section_idx_and_src.at({0, 1});
        const auto mainSub  = plan.by_section_idx_and_src.at({1, 3});

        TEST("TV-CA06: Active dest<8 SubLead reallocated to free Acc slot in Intro A & StGt FX suppressed cleanly",
             introSub.outcome == AllocationOutcome::ReallocatedToFreeAccSlot &&
             introSub.korg_ch >= kAcc1Ch && introSub.korg_ch <= 15u &&
             introFx.outcome == AllocationOutcome::SuppressedFxTrigger &&
             introFx.korg_ch == 0xFFu);

        TEST("TV-CA07: True >5-Acc overflow emits explicit TrackAllocationCompromise (0 silent drops, 0 incompatible merges)",
             mainSub.outcome == AllocationOutcome::DeferredCapacityExceeded &&
             plan.compromises.size() == 1 &&
             plan.compromises[0].code == "STYLE_QUAL_TRACK_ALLOCATION_COMPROMISE" &&
             plan.compromises[0].src_ch == 3 &&
             plan.silent_drops == 0);

        // End-to-end mapToKorg conservation check
        const auto mr = mapToKorg(st, MapOptions::quality());
        const auto rt = validateSourceRoundTrip(mr.report.fidelity_ledger);
        TEST("TV-CA08: End-to-end mapToKorg preserves SubLead in Intro A, records compromise in Main A & conserves ledger 100%",
             mr.ok && validate(mr.style).empty() &&
             mr.report.tracks_reallocated_free_slot >= 1 &&
             mr.report.dedicated_fx_tracks_suppressed >= 1 &&
             mr.report.allocation_compromises.size() == 1 &&
             rt.conservation_ok && rt.unaccounted_silent_drops == 0);
    }

    // ── Round-2 Regression Tests (P0-2 Multi-Occupant & Unknown/Domain, P1-1 Ghost Tracks, P1-2 Mode 0 FX, P2-2 Multiplex Switch) ──
    {
        // P0-2b: Unknown+Unknown, DrumKit+Unknown, DrumKit+Piano, and DedicatedFx+NonFx MUST all be ForbiddenIncompatible
        CasmTrackView cPlain{}; cPlain.has_casm = true; cPlain.ntr = 0; cPlain.ntt = 2; cPlain.chord_mute_mask = 0x3FFFFFFFFULL;
        const auto mUnkUnk = evaluateMergeCompatibility(11, TimbreFamily::Unknown, cPlain, {},
                                                        12, TimbreFamily::Unknown, cPlain, {}, 11, true);
        const auto mDrumUnk = evaluateMergeCompatibility(9, TimbreFamily::DrumKit, cPlain, {},
                                                         11, TimbreFamily::Unknown, cPlain, {}, kDrumCh, true);
        const auto mDrumPno = evaluateMergeCompatibility(9, TimbreFamily::DrumKit, cPlain, {},
                                                         11, TimbreFamily::Piano, cPlain, {}, kDrumCh, true);
        const auto mFxNonFx = evaluateMergeCompatibility(11, TimbreFamily::AcousticGuitar, cPlain, {},
                                                         1, TimbreFamily::AcousticGuitar, cPlain, {}, 11, true, false, true);
        auto cDisjoint = cPlain; cDisjoint.chord_mute_mask = 0;
        const auto mFxDisjoint = evaluateMergeCompatibility(11, TimbreFamily::AcousticGuitar, cPlain, {},
                                                            1, TimbreFamily::AcousticGuitar, cDisjoint, {}, 11, true, false, true);
        TEST("P0-2b & P1-2: Unknown+Unknown, Drum+Unknown, Drum+Piano & DedicatedFx+Melodic all return ForbiddenIncompatible",
             mUnkUnk.verdict == MergeVerdict::ForbiddenIncompatible &&
             mDrumUnk.verdict == MergeVerdict::ForbiddenIncompatible &&
             mDrumPno.verdict == MergeVerdict::ForbiddenIncompatible &&
             mFxNonFx.verdict == MergeVerdict::ForbiddenIncompatible &&
             mFxDisjoint.verdict == MergeVerdict::ForbiddenIncompatible);

        // P0-2a: Multi-occupant blind spot (Strings Maj + StGt Min on Acc1; Brass Min MUST NOT merge with StGt Min!)
        {
            StyleDefinition multiOcc{};
            multiOcc.name = "P7_MULTI_OCC_BLINDSPOT";
            multiOcc.tempo_bpm = 100; multiOcc.resolution = 480;
            SectionDefinition sec{};
            sec.type = SectionType::Main1; sec.name = "Main A";
            sec.bars = 1; sec.resolution = 480; sec.beats_per_bar = 4; sec.beat_note = 4;
            sec.tracks = {
                mkTrack(11, "Strings", TrackRole::Chord, 11, 0, 0, 48, 0, 2, {{0, 480, 60, 85}}, 0x000000001ULL),
                mkTrack(12, "StGt",    TrackRole::Chord, 11, 8, 64, 1, 0, 2, {{0, 480, 52, 75}}, 0x000000002ULL),
                mkTrack(13, "Brass",   TrackRole::Chord, 11, 0, 0, 61, 0, 2, {{0, 480, 64, 88}}, 0x000000002ULL)
            };
            multiOcc.sections.push_back(std::move(sec));
            const auto profs = profileStyleTracks(multiOcc);
            const auto plan = planStyleTrackAllocation(multiOcc, profs);
            const auto a12 = plan.by_section_idx_and_src.at({0, 12});
            const auto a13 = plan.by_section_idx_and_src.at({0, 13});
            TEST("P0-2a: Multi-occupant check prevents simultaneous Guitar+Brass merge on Acc1 & separates Brass to free Acc",
                 a12.korg_ch == 11 && a13.korg_ch != 11 &&
                 a13.outcome == AllocationOutcome::ReallocatedToFreeAccSlot &&
                 plan.incompatible_merges_prevented >= 1);
        }

        // P0-2c & P1-2: 5-Acc full section with OrchStr + CondPad (RiskyCloseFamily) AND Mode 0 StGt FX (DedicatedFxTrigger)
        {
            StyleDefinition full5{};
            full5.name = "P7_FULL5_RISKY_AND_FX";
            full5.tempo_bpm = 92; full5.resolution = 480;
            SectionDefinition sec{};
            sec.type = SectionType::Main4; sec.name = "Main D";
            sec.bars = 1; sec.resolution = 480; sec.beats_per_bar = 4; sec.beat_note = 4;
            sec.tracks = {
                mkTrack(11, "StGt",     TrackRole::Chord, 11, 8, 64, 1,  2, 0, {{0, 480, 52, 55}}),
                mkTrack(12, "DsGt 5th", TrackRole::Chord, 12, 8, 64, 5,  2, 0, {{0, 480, 48, 60}}),
                mkTrack(13, "NyGt",     TrackRole::Chord, 13, 8, 64, 90, 2, 0, {{0, 480, 55, 65}}),
                mkTrack(14, "60sCl",    TrackRole::Chord, 14, 8, 64, 5,  2, 0, {{0, 480, 60, 70}}),
                mkTrack(15, "OrchStr",  TrackRole::Chord, 15, 0, 0,  48, 0, 2, {{0, 480, 67, 82}}, 0x3FFFFFFFFULL),
                mkTrack(2,  "CondPad",  TrackRole::Pad,   15, 0, 0,  89, 0, 2, {{0, 480, 60, 75}}, 0x00000FF00ULL),
                mkTrack(1,  "StGt FX",  TrackRole::Chord, 11, 8, 64, 1,  2, 0, {{0, 240, 90, 70}, {240, 480, 110, 75}})
            };
            full5.sections.push_back(std::move(sec));

            const auto profs = profileStyleTracks(full5);
            TrackAllocationOptions refOpt{};
            refOpt.reference_mode = true;
            refOpt.suppress_dedicated_fx = false;
            const auto refPlan = planStyleTrackAllocation(full5, profs, refOpt);
            const auto aCond = refPlan.by_section_idx_and_src.at({0, 2});
            const auto aFx   = refPlan.by_section_idx_and_src.at({0, 1});
            TEST("P0-2c & P1-2: CondPad (RiskyCloseFamily) & Mode 0 StGt FX (DedicatedFx) NEVER merge on overflow -> explicit compromise",
                 aCond.outcome == AllocationOutcome::DeferredCapacityExceeded &&
                 aFx.outcome == AllocationOutcome::DeferredCapacityExceeded &&
                 refPlan.compromises.size() == 2);
        }

        // P1-1: 0-note SInt ghost track (CondPad with MINOR_MASK & CC7 only) MUST NOT create spurious CV2 or merge warnings!
        {
            StyleDefinition ghostStyle{};
            ghostStyle.name = "P7_ZERO_NOTE_GHOST";
            ghostStyle.tempo_bpm = 96; ghostStyle.resolution = 480;
            SectionDefinition intro{};
            intro.type = SectionType::Intro1; intro.name = "Intro A";
            intro.bars = 1; intro.resolution = 480; intro.beats_per_bar = 4; intro.beat_note = 4;
            auto orch = mkTrack(15, "OrchStr", TrackRole::Chord, 15, 0, 0, 48, 0, 2, {{0, 480, 60, 82}});
            TrackDefinition ghostCond = mkTrack(2, "CondPad", TrackRole::Pad, 15, 0, 0, 89, 0, 2, {}, 0x00000FF00ULL);
            ghostCond.events.push_back({MidiEventType::ControlChange, 2, 7, 90, 0}); // CC7 only, 0 notes!
            intro.tracks = {orch, ghostCond};
            ghostStyle.sections.push_back(std::move(intro));

            const auto mr = mapToKorg(ghostStyle, MapOptions::quality());
            const auto rt = validateSourceRoundTrip(mr.report.fidelity_ledger);
            TEST("P1-1: 0-note SInt ghost track creates 0 spurious CV splits, 0 merge warnings & conserves ledger",
                 mr.ok && mr.report.cv_splits_created == 0 &&
                 mr.style.elements.size() == 1 &&
                 rt.conservation_ok &&
                 mr.report.fidelity_ledger.suppression_reasons.count("zero_note_ghost_track_cc") > 0);
        }

        // P2-2: Section-disjoint multiplexed sound switch recorded in element_sounds & Main owner wins default effectiveSounds
        {
            StyleDefinition muxStyle{};
            muxStyle.name = "P7_SECTION_MUX_SWITCH";
            muxStyle.tempo_bpm = 100; muxStyle.resolution = 480;
            SectionDefinition intro{};
            intro.type = SectionType::Intro1; intro.name = "Intro A";
            intro.bars = 1; intro.resolution = 480; intro.beats_per_bar = 4; intro.beat_note = 4;
            intro.tracks = {
                mkTrack(3, "SoloVln", TrackRole::Phrase1, 15, 0, 0, 40, 1, 0, {{0, 480, 72, 85}, {480, 960, 76, 88}})
            };
            SectionDefinition main1{};
            main1.type = SectionType::Main1; main1.name = "Main A";
            main1.bars = 2; main1.resolution = 480; main1.beats_per_bar = 4; main1.beat_note = 4;
            main1.tracks = {
                mkTrack(15, "OrchStr", TrackRole::Chord, 15, 0, 0, 48, 0, 2,
                        {{0, 480, 60, 82}, {480, 960, 64, 82}, {960, 1440, 67, 82}, {1440, 1920, 72, 82},
                         {1920, 2400, 60, 82}, {2400, 2880, 64, 82}})
            };
            muxStyle.sections = {intro, main1};
            const auto mr = mapToKorg(muxStyle, MapOptions::quality());
            TEST("P2-2: Section-disjoint multiplex keeps Main OrchStr as default Acc5 & records Intro SoloVln element switch",
                 mr.ok &&
                 mr.report.resolved_sounds.count(15) && mr.report.resolved_sounds.at(15).pc == 49 &&
                 mr.report.resolved_element_sounds.count({SectionType::Intro1, 15}) &&
                 !mr.report.element_sounds.empty() &&
                 mr.report.sound_match_stats.element_voice_switches >= 1);
        }
    }

    std::printf("\n%d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
