#include "exporters/korg/genos_to_korg.h"
#include "exporters/korg/casm_track_allocator.h"
#include "exporters/korg/cv_splitter.h"
#include "exporters/korg/groove_normalizer.h"
#include "exporters/korg/megavoice_translator.h"
#include "exporters/korg/mix_normalizer.h"
#include "exporters/korg/pa5x_sound_matcher.h"
#include "exporters/korg/same_pitch_lifecycle.h"
#include "exporters/korg/section_controller_state.h"
#include "exporters/korg/timbre_profiler.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <set>
#include <tuple>

namespace ai_arranger::exporters::korg {

using uasf::MidiEventType;
using uasf::SectionType;

const char* korgTrackName(uint8_t ch) noexcept {
    switch (ch) {
        case kBassCh: return "Bass";
        case kDrumCh: return "Drum";
        case kPercCh: return "Percussion";
        case 11: return "Acc1";
        case 12: return "Acc2";
        case 13: return "Acc3";
        case 14: return "Acc4";
        case 15: return "Acc5";
        default: return "-";
    }
}

uint8_t korgChannelFor(uint8_t g) noexcept {
    // Genos part channels 9..16: Rhythm1, Rhythm2, Bass, Chord1, Chord2, Pad,
    // Phrase1, Phrase2. Rhythm2 carries the main kit in every corpus style.
    switch (g) {
        case 8:  return kPercCh;   // Rhythm1 -> Percussion
        case 9:  return kDrumCh;   // Rhythm2 -> Drum
        case 10: return kBassCh;   // Bass    -> Bass
        case 11: case 12: case 13: case 14: case 15:
            return g;              // Chord1, Chord2, Pad, Phrase1, Phrase2 -> Acc1..Acc5
        default: return 0xFF;
    }
}

const char* korgMarkerFor(SectionType t) noexcept {
    return korgMarkerFor(t, BreakPolicy::Withhold);
}

const char* korgMarkerFor(SectionType t, BreakPolicy policy) noexcept {
    // One Chord Variation per element: Genos sections have no chord variations.
    // Codes per Pa5X User Manual v1.4 p.1035. Break ("br", no number, no CV) is
    // emitted under BreakPolicy::Yamaha1BarCap (1-bar cap per Wierzba/Bedesem
    // v2.1 §5.1.1.2) and withheld under BreakPolicy::Withhold.
    switch (t) {
        case SectionType::Main1:   return "v1cv1";
        case SectionType::Main2:   return "v2cv1";
        case SectionType::Main3:   return "v3cv1";
        case SectionType::Main4:   return "v4cv1";
        case SectionType::Intro1:  return "i1cv1";
        case SectionType::Intro2:  return "i2cv1";
        case SectionType::Intro3:  return "i3cv1";
        case SectionType::Fill1:   return "f1cv1";
        case SectionType::Fill2:   return "f2cv1";
        case SectionType::Fill3:   return "f3cv1";
        case SectionType::Fill4:   return "f4cv1";
        case SectionType::Ending1: return "e1cv1";
        case SectionType::Ending2: return "e2cv1";
        case SectionType::Ending3: return "e3cv1";
        case SectionType::Break:   return policy == BreakPolicy::Yamaha1BarCap ? "br" : nullptr;
        default: return nullptr;
    }
}

namespace {
std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Unified instrument family display string delegating to yamaha_voice_catalog.h
// (eliminates duplicated keyword table & recognizes StGt, NyGt, DsGt, 60sCl, etc.,
// while preserving canonical short display names for TrackRow::family).
std::string familyOf(const std::string& name, uasf::TrackRole role, uint8_t korgCh) {
    if (korgCh == kDrumCh) return "Drum Kit";
    if (korgCh == kPercCh) return "Percussion";
    const auto lex = quality::classifyYamahaTrackName(name, role, korgCh);
    if (lex.confidence > 0 && lex.sub.family != quality::TimbreFamily::Unknown) {
        switch (lex.sub.family) {
            case quality::TimbreFamily::Piano:
            case quality::TimbreFamily::ElectricPiano:
                return "Piano/EP";
            case quality::TimbreFamily::Organ:
                return "Organ";
            case quality::TimbreFamily::AcousticGuitar:
            case quality::TimbreFamily::ElectricGuitar:
                return "Guitar";
            case quality::TimbreFamily::AcousticBass:
            case quality::TimbreFamily::ElectricBass:
            case quality::TimbreFamily::SynthBass:
                return "Bass";
            case quality::TimbreFamily::Strings:
                return "Strings";
            case quality::TimbreFamily::Brass:
            case quality::TimbreFamily::SaxReed:
            case quality::TimbreFamily::FlutePipe:
                return "Brass";
            case quality::TimbreFamily::SynthPad:
            case quality::TimbreFamily::ChoirPad:
                return "Pad";
            case quality::TimbreFamily::SynthLead:
                return "Synth";
            default:
                return quality::timbreFamilyName(lex.sub.family);
        }
    }
    if (role == uasf::TrackRole::Pad)  return "Pad";
    if (role == uasf::TrackRole::Bass) return "Bass";
    return "Unidentified";
}

int rank(const Event& e) {
    const uint8_t hi = e.status & 0xF0;
    if (hi == 0xB0 && e.d1 == 0) return 0;
    if (hi == 0xB0 && e.d1 == 32) return 1;
    if (hi == 0xC0) return 2;
    if (hi == 0x80) return 4;
    if (hi == 0x90) return 5;
    return 3;
}

void addUniqueDiag(std::vector<std::string>& diags, const std::string& code) {
    if (std::find(diags.begin(), diags.end(), code) == diags.end()) {
        diags.push_back(code);
    }
}

struct VoiceSelect {
    int msb = -1;
    int lsb = -1;
    int pc  = -1;
};

uint8_t resolveRoutedChannel(const uasf::TrackDefinition& tr, const MapOptions& opt) noexcept {
    // Respect explicit user mute via opt.route[src] == 0xFF.
    auto rit = opt.route.find(tr.midi_channel);
    if (rit != opt.route.end() && rit->second == 0xFFu) return 0xFFu;
    // Phase 7 (P7-M4): Per-section CASM dest_channel takes precedence over flat opt.route.
    // (StyleEditor::setPart keeps tr.articulation.dest_channel synchronized with opt.route.)
    if (tr.articulation.has_casm_meta && tr.articulation.dest_channel <= 15) {
        return tr.articulation.dest_channel;
    }
    if (rit != opt.route.end()) return rit->second;
    return tr.midi_channel;
}

bool isMelodicIntroOrEnding(SectionType st) noexcept {
    return st == SectionType::Intro1 || st == SectionType::Intro2 || st == SectionType::Intro3 ||
           st == SectionType::Ending1 || st == SectionType::Ending2 || st == SectionType::Ending3;
}

// Same-tick CC7/CC11 conflict deduplication (last-wins per (tick, channel, cc))
// and cross-section CC11 fade-out leakage prevention (Phase 7 P1-3).
void applyStructuralCcHygiene(Element& el,
                              std::array<uint8_t, 16>& crossSectionLastCc11,
                              Report& rep,
                              bool isPrimaryBucket) {
    // 1. Deduplicate same-tick CC7 / CC11 on the same channel (keep last value in stream order).
    std::vector<bool> keep(el.events.size(), true);
    std::map<std::tuple<uint32_t, uint8_t, uint8_t>, size_t> lastCcIdx;
    uint32_t elDeduped = 0;
    for (size_t i = 0; i < el.events.size(); ++i) {
        const auto& ev = el.events[i];
        if ((ev.status & 0xF0u) == 0xB0u && (ev.d1 == 7u || ev.d1 == 11u)) {
            const uint8_t ch = ev.status & 0x0Fu;
            auto key = std::make_tuple(ev.tick, ch, ev.d1);
            auto [it, inserted] = lastCcIdx.emplace(key, i);
            if (!inserted) {
                keep[it->second] = false;
                it->second = i;
                ++elDeduped;
            }
        }
    }
    if (elDeduped > 0) {
        rep.same_tick_cc_conflicts_resolved += elDeduped;
        if (isPrimaryBucket) {
            rep.fidelity_ledger.reclassifySourceEventsToSuppressed(elDeduped, "same_tick_cc_dedup", false);
        }
        std::vector<Event> deduped;
        deduped.reserve(el.events.size());
        for (size_t i = 0; i < el.events.size(); ++i) {
            if (keep[i]) deduped.push_back(el.events[i]);
        }
        el.events.swap(deduped);
    }

    // 2. Section-boundary CC11 safety init: if a channel plays notes in this element and has
    //    no CC11 at or before its first NoteOn while a prior section left CC11 < 100 (e.g.
    //    fade-out to 0 or Main B decrescendo to 40), insert tick-0 CC11=127 so this element is
    //    never silenced or attenuated by cross-section CC11 leakage!
    std::array<bool, 16> hasNote{};
    std::array<uint32_t, 16> firstNoteTick{};
    firstNoteTick.fill(UINT32_MAX);
    std::array<bool, 16> hasCc11BeforeNote{};
    std::array<uint8_t, 16> elemTrailingCc11{};
    elemTrailingCc11.fill(127u);
    for (const auto& ev : el.events) {
        const uint8_t hi = ev.status & 0xF0u;
        const uint8_t ch = ev.status & 0x0Fu;
        if (hi == 0x90u && ev.d2 > 0u) {
            if (!hasNote[ch]) {
                hasNote[ch] = true;
                firstNoteTick[ch] = ev.tick;
            }
        } else if (hi == 0xB0u && ev.d1 == 11u) {
            if (!hasNote[ch] || ev.tick <= firstNoteTick[ch]) {
                hasCc11BeforeNote[ch] = true;
            }
            elemTrailingCc11[ch] = ev.d2;
        }
    }

    std::vector<Event> cc11Inits;
    for (uint8_t ch = 0; ch < 16u; ++ch) {
        if (hasNote[ch] && !hasCc11BeforeNote[ch] &&
            (crossSectionLastCc11[ch] < 100u || elemTrailingCc11[ch] < 100u)) {
            cc11Inits.push_back(Event{0u, static_cast<uint8_t>(0xB0u | ch), 11u, 127u});
            ++rep.section_boundary_cc11_inits;
            rep.fidelity_ledger.addSynthesizedEvents(1, "section_boundary_cc11_init", false);
            crossSectionLastCc11[ch] = 127u;
        }
    }
    if (!cc11Inits.empty()) {
        size_t pos = 0;
        while (pos < el.events.size() && el.events[pos].tick == 0u) {
            const uint8_t hi = el.events[pos].status & 0xF0u;
            const bool isVoiceSel = (hi == 0xC0u) || (hi == 0xB0u && (el.events[pos].d1 == 0u || el.events[pos].d1 == 32u));
            if (!isVoiceSel) break;
            ++pos;
        }
        el.events.insert(el.events.begin() + static_cast<std::ptrdiff_t>(pos),
                         cc11Inits.begin(), cc11Inits.end());
    }

    // Update cross-section trailing CC11 state for every channel active in this element.
    for (const auto& ev : el.events) {
        if ((ev.status & 0xF0u) == 0xB0u && ev.d1 == 11u) {
            crossSectionLastCc11[ev.status & 0x0Fu] = ev.d2;
        }
    }
}

bool isTargetSoundFamilyCompatible(const SoundRef& sel,
                                   const quality::TrackTimbreProfile& prof,
                                   bool isDrumKch) noexcept {
    const bool msbOk = isDrumKch ? (sel.msb == 120u) : (sel.msb == 121u);
    if (!msbOk) return false;
    if (prof.inferred.family == quality::TimbreFamily::Unknown) return true;
    for (const auto& entry : quality::pa5xFactoryCatalog()) {
        if (entry.ref.msb == sel.msb && entry.ref.lsb == sel.lsb && entry.ref.pc == sel.pc) {
            return quality::evaluateFamilyCompatibility(prof.inferred.family, entry.family) !=
                   quality::FamilyCompatibility::ForbiddenCrossFamily;
        }
    }
    return true;
}

quality::CasmTrackView buildCasmTrackView(const uasf::TrackDefinition& tr, uint8_t routedCh) noexcept {
    quality::CasmTrackView v{};
    v.src_ch = tr.midi_channel;
    v.dest_ch = routedCh;
    const auto& a = tr.articulation;
    v.has_casm = a.has_casm_meta;
    v.ntr = a.ntr;
    v.ntt = a.ntt;
    v.ntt_bass = a.ntt_bass;
    v.high_key = a.high_key;
    v.note_low = a.note_low;
    v.note_high = a.note_high;
    v.rtr = a.rtr;
    v.source_chord_root = a.source_chord_root;
    v.source_chord_type = a.source_chord_type;
    if (a.has_casm_meta) {
        // Watchpoint #1: legacy SFF2 Ctb2 blocks leave bytes [11..17] all-zero
        // (note_mute_mask == 0 && chord_mute_mask == 0) to signify "unrestricted".
        // Normalize that legacy all-zero pair to all-active so cv_splitter.h
        // never silently drops tracks, while still honoring single-axis mute masks.
        if (a.note_mute_mask == 0 && a.chord_mute_mask == 0) {
            v.note_mute_mask = quality::kMaskAllNotes;
            v.chord_mute_mask = quality::kMaskAllChords;
        } else {
            v.note_mute_mask = a.note_mute_mask;
            v.chord_mute_mask = a.chord_mute_mask;
        }
    } else {
        v.note_mute_mask = quality::kMaskAllNotes;
        v.chord_mute_mask = quality::kMaskAllChords;
    }
    return v;
}

importers::sff1::XgPartMixParams toXgPartMixParams(const uasf::XgPartMetadata& p) noexcept {
    importers::sff1::XgPartMixParams out{};
    out.volume = p.volume;
    out.pan = p.pan;
    out.dry_level = p.dry_level;
    out.chorus_send = p.chorus_send;
    out.reverb_send = p.reverb_send;
    out.variation_send = p.variation_send;
    out.eq_low_gain_db = p.eq_low_gain_db;
    out.eq_high_gain_db = p.eq_high_gain_db;
    out.eq_mid_gain_db = p.eq_mid_gain_db;
    out.bank_msb = p.bank_msb;
    out.bank_lsb = p.bank_lsb;
    out.program = p.program;
    out.part_mode = p.part_mode;
    out.filter_cutoff_offset = p.filter_cutoff_offset;
    out.filter_res_offset = p.filter_res_offset;
    out.megavoice_hint = p.megavoice_hint;
    out.revo_drum_hint = p.revo_drum_hint;
    return out;
}

importers::sff1::XgSysExSummary toXgSysExSummary(const uasf::XgSysExMetadata& m) {
    importers::sff1::XgSysExSummary out{};
    out.total_sysex_seen = m.total_sysex_seen;
    out.recognized_xg_count = m.recognized_xg_count;
    out.unrecognized_count = m.unrecognized_count;
    out.malformed_count = m.malformed_count;
    out.dsp_sysex_count = m.dsp_sysex_count;
    out.xg_system_on = m.xg_system_on;
    out.gm1_system_on = m.gm1_system_on;
    out.gm2_system_on = m.gm2_system_on;
    out.gs_reset = m.gs_reset;
    out.reverb_type = m.reverb_type;
    out.chorus_type = m.chorus_type;
    out.variation_type = m.variation_type;
    out.master_volume = m.master_volume;
    out.master_eq_type = m.master_eq_type;
    out.master_eq_low_gain_db = m.master_eq_low_gain_db;
    out.master_eq_mid_gain_db = m.master_eq_mid_gain_db;
    out.master_eq_high_gain_db = m.master_eq_high_gain_db;
    for (const auto& [part, pm] : m.parts) {
        out.parts.emplace(part, toXgPartMixParams(pm));
    }
    out.drum_overrides.reserve(m.drum_overrides.size());
    for (const auto& d : m.drum_overrides) {
        importers::sff1::XgDrumKeyOverride ov{};
        ov.drum_setup = d.drum_setup;
        ov.key = d.key;
        ov.level = d.level;
        ov.pan = d.pan;
        ov.reverb_send = d.reverb_send;
        ov.pitch_coarse = d.pitch_coarse;
        out.drum_overrides.push_back(ov);
    }
    out.advisory_codes = m.advisory_codes;
    return out;
}

} // namespace

MapResult mapToKorg(const uasf::StyleDefinition& style, const MapOptions& opt) {
    MapResult r;
    Report& rep = r.report;
    uint64_t nextProvenanceId = 1;
    std::map<const uasf::MidiEvent*, uint64_t> sourceNoteIds;
    for (const auto& section : style.sections)
        for (const auto& track : section.tracks)
            for (const auto& event : track.events)
                if (event.type == uasf::MidiEventType::NoteOn && event.data2)
                    sourceNoteIds.emplace(&event, nextProvenanceId++);
    std::map<uint64_t, quality::NoteSpan> sourceNoteSpans;

    const uint32_t dst = opt.ppqn ? opt.ppqn : style.resolution;
    if (dst == 0 || dst > 0x7FFF) { r.error = "target PPQN " + std::to_string(dst) + " out of range 1..32767"; return r; }
    r.style.ppqn = static_cast<uint16_t>(dst);
    if (style.tempo_bpm) r.style.mpqn = (60'000'000u + style.tempo_bpm / 2) / style.tempo_bpm;
    else rep.warnings.push_back("style has no tempo; set it on Pa5X");

    // Record live XG SysEx telemetry from UASF style metadata.
    rep.xg_sysex_seen = style.xg_sysex.total_sysex_seen;
    rep.xg_sysex_recognized = style.xg_sysex.recognized_xg_count;
    rep.xg_sysex_malformed = style.xg_sysex.malformed_count;
    if (opt.enable_mix_groove_normalization) {
        for (const auto& code : style.xg_sysex.advisory_codes) {
            addUniqueDiag(rep.quality_diagnostics, code);
        }
    }
    const bool grooveEnabled = opt.enable_mix_groove_normalization && opt.enable_groove_normalization;
    const bool mixEnabled = opt.enable_mix_groove_normalization && opt.enable_mix_normalization;

    if (!opt.soundmap_style_name.empty()) {
        rep.fidelity_ledger.style_name = opt.soundmap_style_name;
    } else {
        // Strip any local filesystem directory prefix (e.g. "Imported from /abs/path/foo.sty" -> "foo.sty")
        std::string sn = style.name;
        const size_t slash = sn.find_last_of("/\\");
        if (slash != std::string::npos && slash + 1 < sn.size()) {
            sn = sn.substr(slash + 1);
        }
        rep.fidelity_ledger.style_name = std::move(sn);
    }
    rep.fidelity_ledger.conversion_mode = opt.reference_mode
                                              ? "reference"
                                              : ((!opt.enable_cv_split && !opt.enable_drum_remap &&
                                                  !opt.enable_source_chord_normalization && !opt.enable_sound_matching)
                                                     ? "raw"
                                                     : "faithful");

    // Phase 7 (P0-1): Independently count raw source events and notes ONCE at entry
    // so validateSourceRoundTrip() is genuinely non-tautological and catches any silent drop!
    {
        uint64_t totalSrcNotes = 0;
        uint64_t totalSrcOther = 0;
        for (const auto& sec : style.sections) {
            for (const auto& tr : sec.tracks) {
                for (const auto& e : tr.events) {
                    if (e.type == MidiEventType::NoteOn && e.data2 > 0) ++totalSrcNotes;
                    else if (e.type == MidiEventType::NoteOff || (e.type == MidiEventType::NoteOn && e.data2 == 0)) continue;
                    else ++totalSrcOther;
                }
            }
        }
        rep.fidelity_ledger.setSourceTotals(totalSrcNotes + totalSrcOther, totalSrcNotes);

        // P7.1-M2: raw-source diagnostics from the parsed source, before any target adaptation.
        auto& led0 = rep.fidelity_ledger;
        led0.raw_source_note_count = totalSrcNotes;
        led0.raw_source_section_count = style.sections.size();
        for (const auto& sec : style.sections) {
            for (const auto& tr : sec.tracks) {
                ++led0.raw_source_track_count;
                if (tr.articulation.has_casm_meta) ++led0.raw_source_casm_track_count;
                {   // NoteOns followed (in source order) by a same-tick CC7/CC11 on this channel: target orders controllers first
                    std::map<uint32_t, uint32_t> onsAtTick;
                    std::map<uint32_t, uint32_t> counted;   // per tick: NoteOns already attributed to an earlier CC
                    for (const auto& e : tr.events) {
                        if (e.type == MidiEventType::NoteOn && e.data2 > 0) ++onsAtTick[e.tick];
                        else if (e.type == MidiEventType::ControlChange && (e.data1 == 7 || e.data1 == 11) && onsAtTick.count(e.tick)) {
                            // every NoteOn preceding this CC at the same tick, counted once across all such CCs
                            led0.raw_source_same_tick_cc_after_noteon_notes += onsAtTick[e.tick] - counted[e.tick];
                            counted[e.tick] = onsAtTick[e.tick];
                        }
                    }
                }
                std::vector<const uasf::MidiEvent*> ev;
                for (const auto& e : tr.events)
                    if (e.type == MidiEventType::NoteOn || e.type == MidiEventType::NoteOff) ev.push_back(&e);
                std::stable_sort(ev.begin(), ev.end(), [](const uasf::MidiEvent* a, const uasf::MidiEvent* b) {
                    const bool offA = a->type == MidiEventType::NoteOff || a->data2 == 0;
                    const bool offB = b->type == MidiEventType::NoteOff || b->data2 == 0;
                    return a->tick != b->tick ? a->tick < b->tick : (offA && !offB);
                });
                std::map<uint8_t, int> active;
                for (const auto* e : ev) {
                    const bool off = e->type == MidiEventType::NoteOff || e->data2 == 0;
                    int& n = active[e->data1];
                    if (off) { if (n > 0) --n; }
                    else { if (n > 0) ++led0.raw_source_same_pitch_overlaps; ++n; }
                }
            }
        }
    }

    // Pre-scan initial Yamaha Bank/PC per source channel (with XG SysEx part fallback)
    // so sections after SInt/Intro still know their active Yamaha voice.
    std::map<uint8_t, VoiceSelect> activeVoice;
    for (const auto& sec : style.sections) {
        for (const auto& tr : sec.tracks) {
            auto& vs = activeVoice[tr.midi_channel];
            for (const auto& e : tr.events) {
                if (e.type == MidiEventType::ControlChange && e.data1 == 0 && vs.msb < 0) vs.msb = e.data2;
                else if (e.type == MidiEventType::ControlChange && e.data1 == 32 && vs.lsb < 0) vs.lsb = e.data2;
                else if (e.type == MidiEventType::ProgramChange && vs.pc < 0) vs.pc = e.data1;
            }
            if (vs.pc < 0) {
                if (const auto xgit = style.xg_sysex.parts.find(tr.midi_channel);
                    xgit != style.xg_sysex.parts.end()) {
                    if (vs.msb < 0 && xgit->second.bank_msb.has_value()) vs.msb = static_cast<int>(*xgit->second.bank_msb);
                    if (vs.lsb < 0 && xgit->second.bank_lsb.has_value()) vs.lsb = static_cast<int>(*xgit->second.bank_lsb);
                    if (xgit->second.program.has_value()) vs.pc = static_cast<int>(*xgit->second.program);
                }
            }
        }
    }
    const std::map<uint8_t, VoiceSelect> initialVoice = activeVoice;

    // Style-wide Stage 2a: verify Rhythm1 (ch8) vs Rhythm2 (ch9) drum/perc swap risk
    // consistently across all sections (avoids partial-section flip on sparse Breaks).
    if (opt.enable_drum_remap) {
        std::vector<quality::NoteSpan> ch8All, ch9All;
        for (const auto& sec : style.sections) {
            if (!korgMarkerFor(sec.type, opt.break_policy) || sec.bars == 0) continue;
            for (const auto& tr : sec.tracks) {
                const uint8_t routed = resolveRoutedChannel(tr, opt);
                if (routed != 8 && routed != 9) continue;
                auto& dstVec = (routed == 8) ? ch8All : ch9All;
                for (const auto& e : tr.events) {
                    if (e.type == MidiEventType::NoteOn && e.data2 > 0) {
                        const uint32_t on = static_cast<uint32_t>(std::min<uint64_t>(e.tick, UINT32_MAX - 1));
                        dstVec.push_back({on, on + 1u, e.data1, e.data2, false});
                    }
                }
            }
        }
        const auto swapDecision = quality::detectRhythmTrackSwap(ch8All, ch9All);
        rep.rhythm_tracks_swapped = swapDecision.swap_drum_and_perc;
        if (rep.rhythm_tracks_swapped) {
            rep.warnings.push_back("Rhythm1/Rhythm2 swapped: " + swapDecision.reason);
        }
    }

    auto resolveKorgCh = [&](uint8_t routed) noexcept -> uint8_t {
        if (rep.rhythm_tracks_swapped) {
            if (routed == 8) return kDrumCh;
            if (routed == 9) return kPercCh;
        }
        return korgChannelFor(routed);
    };

    // ── Phase 7 (P7-M4) Section-Aware CASM Track Allocator & Merge-Compatibility Validator ──
    // Runs before Stage 5 so reallocated channels (e.g., active Yamaha dest < 8 tracks like SubLead)
    // and section-disjoint multiplexed channels receive accurate Korg slots and Stage 5 sound matches!
    quality::StyleAllocationPlan allocPlan;
    if (opt.enable_casm_track_allocator) {
        std::vector<quality::TrackTimbreProfile> preProfiles;
        {
            // Quick timbre pre-profile for family-aware merge compatibility checking.
            const auto baseProfs = quality::profileStyleTracks(style, opt.route);
            preProfiles = baseProfs;
            for (auto& p : preProfiles) {
                if (rep.rhythm_tracks_swapped) {
                    if (p.korg_ch == kPercCh) p.korg_ch = kDrumCh;
                    else if (p.korg_ch == kDrumCh) p.korg_ch = kPercCh;
                }
            }
        }
        quality::TrackAllocationOptions allocOpt{};
        allocOpt.reference_mode = opt.reference_mode;
        allocOpt.suppress_dedicated_fx = !opt.reference_mode;
        allocOpt.fx_suppression_requires_fx_range = opt.gate_fx_suppression_on_content;
        allocOpt.flat_route_fallback = opt.route;
        allocPlan = quality::planStyleTrackAllocation(style, preProfiles, allocOpt);

        // Apply style-wide Rhythm1/2 swap consistently to allocator outputs.
        if (rep.rhythm_tracks_swapped) {
            auto swapSlot = [](uint8_t& kch) noexcept {
                if (kch == kPercCh) kch = kDrumCh;
                else if (kch == kDrumCh) kch = kPercCh;
            };
            for (auto& a : allocPlan.assignments) swapSlot(a.korg_ch);
            for (auto& [key, a] : allocPlan.by_section_idx_and_src) swapSlot(a.korg_ch);
            for (auto& mr : allocPlan.merge_reports) swapSlot(mr.target_korg_ch);
        }

        rep.tracks_reallocated_free_slot = allocPlan.reallocated_free_slot;
        rep.tracks_section_multiplexed = allocPlan.section_multiplexed;
        rep.incompatible_merges_prevented = allocPlan.incompatible_merges_prevented;
        rep.dedicated_fx_tracks_suppressed = allocPlan.suppressed_fx_tracks;
        rep.allocation_compromises = allocPlan.compromises;
        rep.fidelity_ledger.compromises = allocPlan.compromises;

        for (const auto& mr : allocPlan.merge_reports) {
            quality::MergeLedgerRecord mlr{};
            mlr.src_ch_a = mr.src_ch_a;
            mlr.src_ch_b = mr.src_ch_b;
            mlr.target_korg_ch = mr.target_korg_ch;
            mlr.verdict = mr.verdict;
            mlr.compromise_flagged = mr.compromise_required;
            mlr.reason = mr.reason;
            rep.fidelity_ledger.merges.push_back(std::move(mlr));
        }
        for (const auto& comp : allocPlan.compromises) {
            addUniqueDiag(rep.quality_diagnostics, comp.code);
            rep.warnings.push_back(comp.code + ": ch " + std::to_string(comp.src_ch + 1) +
                                   " '" + comp.track_name + "' (" + comp.reason + ")");
        }
    }

    // Precompute allocator ownership maps for P1-1 (0-note SInt ghost track hygiene).
    std::set<uint8_t> suppressedFxSrcChannels;
    std::map<std::pair<size_t, uint8_t>, std::set<uint8_t>> activeOwnersBySecAndKch;
    if (opt.enable_casm_track_allocator) {
        for (const auto& [key, a] : allocPlan.by_section_idx_and_src) {
            if (a.outcome == quality::AllocationOutcome::SuppressedFxTrigger) {
                suppressedFxSrcChannels.insert(a.src_ch);
            }
            if (a.korg_ch < 16u && a.note_count > 0) {
                activeOwnersBySecAndKch[{key.first, a.korg_ch}].insert(a.src_ch);
            }
        }
    }

    auto resolveAllocatedTrack = [&](size_t secIdx, const uasf::TrackDefinition& tr,
                                     quality::AllocationOutcome* outOutcome = nullptr) noexcept -> uint8_t {
        if (opt.enable_casm_track_allocator) {
            if (const auto it = allocPlan.by_section_idx_and_src.find({secIdx, tr.midi_channel});
                it != allocPlan.by_section_idx_and_src.end()) {
                if (outOutcome) *outOutcome = it->second.outcome;
                return it->second.korg_ch;
            }
        }
        if (outOutcome) *outOutcome = quality::AllocationOutcome::DirectCanonicalSlot;
        return resolveKorgCh(resolveRoutedChannel(tr, opt));
    };

    // ── Stage 5 (Q4-Wire): Timbre Profiler -> Pa5X Sound Matcher (post-swap & post-allocator aware, fail-closed) ──
    // Runs whenever sound matching is enabled OR when caller requests `capture_soundmap_dump`
    // (single source of truth so `--dump-soundmap` can NEVER diverge from SMF Bank/PC emission!).
    std::map<uint8_t, SoundRef> effectiveSounds = opt.sounds;
    std::map<std::pair<SectionType, uint8_t>, SoundRef> effectiveElementSounds = opt.element_sounds;
    std::map<uint8_t, quality::TrackSoundMatch> matchBySrcCh;
    std::map<uint8_t, quality::TrackSoundMatch> matchByKorgCh;
    std::map<std::pair<SectionType, uint8_t>, std::string> elementSoundLabels;
    quality::StyleSoundMatchResult stage5StyleMatch;
    quality::SoundMatchOptions stage5MatchOpt{};

    if (opt.enable_sound_matching || opt.capture_soundmap_dump) {
        struct ProfileAccum {
            uint8_t src_ch = 0;
            uint8_t korg_ch = 0xFF;
            std::string name;
            uasf::TrackRole role = uasf::TrackRole::Accompaniment;
            int dominant_msb = -1;
            int dominant_lsb = -1;
            int dominant_pc = -1;
            std::map<std::tuple<int, int, int>, uint32_t> voice_freq;
            std::map<SectionType, std::tuple<int, int, int>> element_voices;
            std::map<SectionType, std::string> element_names;
            std::map<SectionType, std::vector<quality::NoteSpan>> element_notes;
            std::vector<quality::NoteSpan> notes;
            uint32_t main_note_count = 0;
            uint32_t total_note_count = 0;
            uint64_t total_bars = 0;
            uint32_t ppqn = 480;
            uint64_t bar_ticks = 1920;
            bool has_explicit_name = false;   // P7.1-M3: any section names this channel non-generically
        };

        const uint32_t tempoMpqn = r.style.mpqn ? r.style.mpqn : 500000u;
        std::map<uint8_t, ProfileAccum> bySrc;
        std::set<SectionType> seenProfiledSectionTypes;
        for (size_t secIdx = 0; secIdx < style.sections.size(); ++secIdx) {
            const auto& sec = style.sections[secIdx];
            const bool sectionExportable = (korgMarkerFor(sec.type, opt.break_policy) != nullptr && sec.bars > 0);
            // Match the exporter's first-wins duplicate-section-type rule (P2-1):
            // never let a dropped duplicate SectionType overwrite an already-recorded element voice or pollute profiles.
            if (sectionExportable && !seenProfiledSectionTypes.insert(sec.type).second) {
                continue;
            }
            const bool isMainSection = (sec.type >= SectionType::Main1 && sec.type <= SectionType::Main4);
            const uint32_t secPpqn = sec.resolution ? sec.resolution : (style.resolution ? style.resolution : 480u);
            const uint64_t sNum = sec.beats_per_bar ? uint64_t{sec.beats_per_bar} : 4u;
            const uint64_t sDen = sec.beat_note ? uint64_t{sec.beat_note} : 4u;
            const uint64_t barTicks64 = std::max<uint64_t>(1u, (uint64_t{secPpqn} * 4u * sNum) / sDen);
            const uint64_t secBars64 = std::max<uint64_t>(1u, uint64_t{sec.bars});
            const uint64_t secEnd64 = (secBars64 > uint64_t{UINT32_MAX} / barTicks64)
                                          ? uint64_t{UINT32_MAX}
                                          : (secBars64 * barTicks64);

            for (const auto& tr : sec.tracks) {
                const uint8_t srcCh = tr.midi_channel;
                const uint8_t kch = resolveAllocatedTrack(secIdx, tr);
                const uasf::TrackRole effRole = (kch == kDrumCh) ? uasf::TrackRole::Drum
                                              : (kch == kPercCh) ? uasf::TrackRole::Percussion
                                                                 : tr.role;

                auto [it, fresh] = bySrc.try_emplace(srcCh);
                ProfileAccum& acc = it->second;
                const auto spans = quality::extractNoteSpansFromEvents(tr.events, static_cast<uint32_t>(secEnd64));
                if (!quality::isGenericYamahaTrackName(tr.name)) acc.has_explicit_name = true;
                if (fresh) {
                    acc.src_ch = srcCh;
                    acc.korg_ch = kch;
                    acc.name = tr.name;
                    acc.role = effRole;
                    acc.ppqn = secPpqn;
                    acc.bar_ticks = barTicks64;
                } else {
                    if (acc.korg_ch == 0xFF && kch != 0xFF) acc.korg_ch = kch;
                    // Prefer Main-section track name over an Intro-only alias if Main has notes (P2-2).
                    // P7.1-M3: a synthesized generic latch ("Channel 5") never locks out an explicit CASM name from a
                    // note-bearing section (mirrors timbre_profiler.h profileStyleTracks).
                    if ((acc.name.empty() && !tr.name.empty()) ||
                        (isMainSection && acc.main_note_count == 0 && !spans.empty() && !tr.name.empty() &&
                         !quality::isGenericYamahaTrackName(tr.name)) ||
                        (!spans.empty() && quality::isGenericYamahaTrackName(acc.name) && !quality::isGenericYamahaTrackName(tr.name))) {
                        acc.name = tr.name;
                    }
                }
                if (sectionExportable && !tr.name.empty()) {
                    acc.element_names.try_emplace(sec.type, tr.name);
                }
                if (sectionExportable && !spans.empty()) {
                    acc.element_notes.try_emplace(sec.type, spans);
                }

                auto [vMsb, vLsb, vPc] = quality::extractSectionYamahaVoice(tr.events);
                if (vPc < 0) {
                    if (const auto xgit = style.xg_sysex.parts.find(srcCh); xgit != style.xg_sysex.parts.end()) {
                        if (vMsb < 0 && xgit->second.bank_msb.has_value()) vMsb = static_cast<int>(*xgit->second.bank_msb);
                        if (vLsb < 0 && xgit->second.bank_lsb.has_value()) vLsb = static_cast<int>(*xgit->second.bank_lsb);
                        if (xgit->second.program.has_value()) vPc = static_cast<int>(*xgit->second.program);
                    }
                }
                const auto voice = std::make_tuple(vMsb, vLsb, vPc);
                if (vMsb >= 0 || vLsb >= 0 || vPc >= 0) {
                    if (sectionExportable) {
                        // First-wins per (srcCh, SectionType): never silently clobber an already-recorded element voice.
                        acc.element_voices.try_emplace(sec.type, voice);
                    }
                    if (vPc >= 0) {
                        acc.voice_freq[voice]++;
                        if (acc.dominant_pc < 0) {
                            acc.dominant_msb = vMsb;
                            acc.dominant_lsb = vLsb;
                            acc.dominant_pc = vPc;
                        }
                    }
                }

                const uint64_t offset64 = (acc.bar_ticks > 0 && acc.total_bars > UINT64_MAX / acc.bar_ticks)
                                              ? UINT64_MAX
                                              : (acc.total_bars * acc.bar_ticks);
                for (auto ns : spans) {
                    const uint64_t on64 = (offset64 >= uint64_t{UINT32_MAX} - ns.on_tick)
                                              ? uint64_t{UINT32_MAX}
                                              : (offset64 + uint64_t{ns.on_tick});
                    const uint64_t off64 = (offset64 >= uint64_t{UINT32_MAX} - ns.off_tick)
                                               ? uint64_t{UINT32_MAX}
                                               : (offset64 + uint64_t{ns.off_tick});
                    ns.on_tick = static_cast<uint32_t>(on64);
                    ns.off_tick = static_cast<uint32_t>(off64);
                    acc.notes.push_back(ns);
                }
                acc.total_note_count += static_cast<uint32_t>(spans.size());
                if (isMainSection) acc.main_note_count += static_cast<uint32_t>(spans.size());
                if (acc.total_bars <= UINT64_MAX - secBars64) {
                    acc.total_bars += secBars64;
                } else {
                    acc.total_bars = UINT64_MAX;
                }
            }
        }

        std::vector<quality::TrackTimbreProfile> profiles;
        std::map<uint8_t, bool> explicitNameBySrc;
        profiles.reserve(bySrc.size());
        for (const auto& [srcCh, acc] : bySrc) {
            explicitNameBySrc[srcCh] = acc.has_explicit_name;
            int bestMsb = acc.dominant_msb;
            int bestLsb = acc.dominant_lsb;
            int bestPc = acc.dominant_pc;
            uint32_t bestCount = 0;
            for (const auto& [voice, cnt] : acc.voice_freq) {
                if (cnt > bestCount) {
                    bestCount = cnt;
                    std::tie(bestMsb, bestLsb, bestPc) = voice;
                }
            }
            quality::TimbreProfileOptions topt{};
            topt.ppqn = acc.ppqn;
            topt.tempo_mpqn = tempoMpqn;
            topt.bar_ticks = static_cast<uint32_t>(std::min<uint64_t>(acc.bar_ticks, UINT32_MAX));
            topt.bars = static_cast<uint32_t>(std::min<uint64_t>(acc.total_bars, UINT32_MAX));
            profiles.push_back(quality::profileTrackTimbre(
                bestMsb, bestLsb, bestPc, acc.name, acc.role, acc.notes,
                acc.element_voices, srcCh, acc.korg_ch, topt));
        }

        for (const auto& d : quality::propagateSameTupleIdentity(profiles, explicitNameBySrc))
            addUniqueDiag(rep.quality_diagnostics, d.code == "same_tuple_propagated" ? "STYLE_QUAL_SAME_TUPLE_PROPAGATED"
                                                                                      : "STYLE_QUAL_TUPLE_LABEL_CONFLICT");

        quality::TargetSoundCatalogView localTargetCatalog;
        const quality::TargetSoundCatalogView* targetCatalogPtr = opt.target_sound_catalog;
        if (!targetCatalogPtr && opt.target_sounds != nullptr) {
            localTargetCatalog.entries = *opt.target_sounds;
            targetCatalogPtr = &localTargetCatalog;
        }

        stage5MatchOpt.enable_factory_catalog = opt.enable_sound_matching;
        stage5MatchOpt.prefer_target_user_sounds = opt.enable_sound_matching && opt.prefer_target_user_sounds;
        stage5MatchOpt.enable_gm2_family_fallback = opt.enable_sound_matching && opt.enable_gm2_family_fallback;
        stage5MatchOpt.min_auto_select_score = std::max<uint8_t>(opt.min_sound_match_score, uint8_t{40u});

        stage5StyleMatch = quality::matchStyleSounds(
            profiles, opt.sounds, targetCatalogPtr, stage5MatchOpt, opt.element_sounds);

        if (opt.enable_sound_matching) {
            rep.sound_match_stats.unsupported += stage5StyleMatch.target_entries_skipped_oos;
            if (stage5StyleMatch.target_entries_skipped_oos > 0) {
                addUniqueDiag(rep.quality_diagnostics, "STYLE_QUAL_TARGET_KST_OUT_OF_SPEC_SKIPPED");
            }
            if (stage5StyleMatch.target_partial_inspect) {
                addUniqueDiag(rep.quality_diagnostics, "STYLE_QUAL_TARGET_KST_PARTIAL_INSPECT");
                if (!stage5StyleMatch.target_partial_notice.empty()) {
                    rep.warnings.push_back("Target KST partial inspect: " + stage5StyleMatch.target_partial_notice);
                }
            }

            // Defense-in-depth fail-closed audit:
            //   1. NEVER auto-select any non-user sound when profile.confidence < 40.
            //   2. NEVER allow melodic-to-drum, drum-to-melodic, OR forbidden melodic cross-family (P1-5).
            //   3. Prefer Main-section / highest-note-count owner as default effectiveSounds[kch] (P2-2).
            //   4. Explicit user --sound-map / element_sounds ALWAYS take highest precedence.
            effectiveSounds = opt.sounds;
            effectiveElementSounds = opt.element_sounds;

            std::map<uint8_t, std::pair<uint32_t, uint32_t>> defaultOwnerWeightByKch;
            for (auto& m : stage5StyleMatch.tracks) {
                if (m.korg_ch == 0xFF) continue;
                const bool isDrumKch = (m.korg_ch == kDrumCh || m.korg_ch == kPercCh);

                if (m.selected.has_value() && m.selected_origin != quality::MatchOrigin::UserSoundMap) {
                    const bool isGm2Fallback = (m.selected_epistemic_tag == quality::kEpistemicGm2FamilyFallback);
                    const bool lowConf = (!isGm2Fallback) && (m.profile.confidence < 40u);
                    const bool familyOk = isGm2Fallback
                                              ? (isDrumKch ? (m.selected->msb == 120u) : (m.selected->msb == 121u))
                                              : isTargetSoundFamilyCompatible(*m.selected, m.profile, isDrumKch);
                    if (lowConf || !familyOk) {
                        m.selected.reset();
                        m.selected_epistemic_tag.clear();
                        if (lowConf) addUniqueDiag(rep.quality_diagnostics, "STYLE_QUAL_SOUND_LOW_CONFIDENCE_REJECTED");
                        if (!familyOk) addUniqueDiag(rep.quality_diagnostics, "STYLE_QUAL_SOUND_CROSS_FAMILY_REJECTED");
                    }
                }

                // Re-profile per-section track-name changes (e.g., Intro A "NyGt" -> Main A "StGt" on same srcCh, P2-2).
                if (const auto ait = bySrc.find(m.profile.src_ch); ait != bySrc.end()) {
                    const auto& acc = ait->second;
                    for (const auto& [st, secName] : acc.element_names) {
                        if (secName.empty() || secName == acc.name) continue;
                        if (opt.element_sounds.count({st, m.korg_ch}) || m.element_selected.count(st)) continue;
                        int vMsb = m.profile.yamaha_msb, vLsb = m.profile.yamaha_lsb, vPc = m.profile.yamaha_pc;
                        if (const auto vit = acc.element_voices.find(st); vit != acc.element_voices.end()) {
                            std::tie(vMsb, vLsb, vPc) = vit->second;
                        }
                        const auto& elNotes = acc.element_notes.count(st) ? acc.element_notes.at(st) : acc.notes;
                        const auto elProf = quality::profileTrackTimbre(
                            vMsb, vLsb, vPc, secName, acc.role, elNotes, {}, acc.src_ch, m.korg_ch);
                        const auto elMatch = quality::matchTrackSound(
                            elProf, opt.sounds, targetCatalogPtr, stage5MatchOpt);
                        if (elMatch.selected.has_value() &&
                            isTargetSoundFamilyCompatible(*elMatch.selected, elProf, isDrumKch)) {
                            const bool differs = !m.selected.has_value() ||
                                                 elMatch.selected->msb != m.selected->msb ||
                                                 elMatch.selected->lsb != m.selected->lsb ||
                                                 elMatch.selected->pc != m.selected->pc;
                            if (differs) {
                                m.element_selected[st] = *elMatch.selected;
                                if (!elMatch.top_candidates.empty()) {
                                    m.element_candidates[st] = elMatch.top_candidates.front();
                                }
                            }
                        }
                    }
                }

                std::pair<uint32_t, uint32_t> candWeight{0u, 0u};
                if (const auto ait = bySrc.find(m.profile.src_ch); ait != bySrc.end()) {
                    candWeight = {ait->second.main_note_count, ait->second.total_note_count};
                }

                if (m.selected.has_value()) {
                    if (m.selected_origin == quality::MatchOrigin::UserSoundMap) {
                        effectiveSounds[m.korg_ch] = *m.selected;
                        defaultOwnerWeightByKch[m.korg_ch] = {UINT32_MAX, UINT32_MAX};
                    } else if (!opt.sounds.count(m.korg_ch)) {
                        auto wit = defaultOwnerWeightByKch.find(m.korg_ch);
                        if (wit == defaultOwnerWeightByKch.end() || candWeight > wit->second) {
                            effectiveSounds[m.korg_ch] = *m.selected;
                            defaultOwnerWeightByKch[m.korg_ch] = candWeight;
                        }
                    }
                }

                for (auto it = m.element_selected.begin(); it != m.element_selected.end(); ) {
                    const SectionType st = it->first;
                    const SoundRef& elRef = it->second;
                    const bool userEl = opt.element_sounds.count({st, m.korg_ch}) > 0;
                    const bool msbOk = isDrumKch ? (elRef.msb == 120u) : (elRef.msb == 121u);
                    if (!userEl && !msbOk) {
                        addUniqueDiag(rep.quality_diagnostics, "STYLE_QUAL_SOUND_CROSS_FAMILY_REJECTED");
                        it = m.element_selected.erase(it);
                        continue;
                    }
                    if (!userEl && !effectiveElementSounds.count({st, m.korg_ch})) {
                        effectiveElementSounds[{st, m.korg_ch}] = elRef;
                        if (const auto cit = m.element_candidates.find(st); cit != m.element_candidates.end()) {
                            elementSoundLabels[{st, m.korg_ch}] = cit->second.display_name;
                        }
                    }
                    ++it;
                }

                matchBySrcCh[m.profile.src_ch] = m;
                auto kit = matchByKorgCh.find(m.korg_ch);
                std::pair<uint32_t, uint32_t> curKitWeight{0u, 0u};
                if (kit != matchByKorgCh.end()) {
                    if (const auto ait = bySrc.find(kit->second.profile.src_ch); ait != bySrc.end()) {
                        curKitWeight = {ait->second.main_note_count, ait->second.total_note_count};
                    }
                }
                if (kit == matchByKorgCh.end() ||
                    m.selected_origin == quality::MatchOrigin::UserSoundMap ||
                    (m.selected.has_value() && !kit->second.selected.has_value()) ||
                    (m.selected.has_value() && kit->second.selected.has_value() && candWeight > curKitWeight)) {
                    matchByKorgCh[m.korg_ch] = m;
                }
            }

            // Keep `stage5StyleMatch` resolved maps synchronized with the audited `effective*` maps.
            stage5StyleMatch.resolved_sounds = effectiveSounds;
            stage5StyleMatch.element_sounds = effectiveElementSounds;
        }
    }

    std::set<std::pair<SectionType, uint8_t>> emittedElementSwitches;

    std::map<uint8_t, TrackRow> rows;
    std::set<std::pair<uint8_t, uint8_t>> mergeWarned;
    std::map<uint8_t, std::string> mergedWarningByKch;
    // P7.1-M4: per-source-owner section-start CC7/CC11 (mode of the owner's own non-zero tick-0 values), keyed by
    // source channel; the per-element owner levels derived from it feed the section-entry controller pass.
    std::map<uint8_t, std::map<int, std::map<int, uint32_t>>> ownerTick0Hist;   // src ch -> cc -> value -> count
    std::map<std::tuple<size_t, uint8_t, int>, int> secOwnerTick0Cc;            // (secIdx, srcCh, cc) -> last tick-0 value > 0
    quality::ControllerOwnerHints controllerOwnerHints;
    for (size_t s0 = 0; s0 < style.sections.size(); ++s0) {
        const auto& sec0 = style.sections[s0];
        for (const auto& tr0 : sec0.tracks) {
            bool trHasNotes = false;
            for (const auto& e : tr0.events) {
                if (e.type == MidiEventType::NoteOn && e.data2 > 0) { trHasNotes = true; break; }
            }
            for (const auto& e : tr0.events) {
                if (e.type == MidiEventType::ControlChange && e.tick == 0 && (e.data1 == 7 || e.data1 == 11) && e.data2 > 0) {
                    ++ownerTick0Hist[tr0.midi_channel][e.data1][e.data2];
                    if (trHasNotes) secOwnerTick0Cc[{s0, tr0.midi_channel, e.data1}] = e.data2;
                }
            }
        }
    }
    auto ownerMode = [&](uint8_t srcCh, int cc) {
        const auto a = ownerTick0Hist.find(srcCh);
        if (a == ownerTick0Hist.end()) return -1;
        const auto b = a->second.find(cc);
        if (b == a->second.end()) return -1;
        int best = -1; uint32_t bestN = 0;
        for (const auto& [v, n] : b->second) if (n > bestN || (n == bestN && v > best)) { best = v; bestN = n; }
        return best;
    };
    std::map<uint8_t, std::string> zoneAdvisoryByKch;
    std::set<SectionType> exportedSectionTypes;
    std::map<uint8_t, quality::Pa5xTrackEditAdvice> adviceByKch;
    std::vector<std::pair<std::string, quality::Pa5xTrackEditAdvice>> rawElementAdvice;
    std::array<uint8_t, 16> crossSectionLastCc11{};
    crossSectionLastCc11.fill(127u);

    auto countTrackSourceEvents = [](const uasf::TrackDefinition& tr, uint64_t& noteOns, uint64_t& otherEvs) noexcept {
        noteOns = 0;
        otherEvs = 0;
        for (const auto& e : tr.events) {
            if (e.type == MidiEventType::NoteOn && e.data2 > 0) ++noteOns;
            else if (e.type == MidiEventType::NoteOff || (e.type == MidiEventType::NoteOn && e.data2 == 0)) continue;
            else ++otherEvs;
        }
    };

    for (size_t secIdx = 0; secIdx < style.sections.size(); ++secIdx) {
        const auto& sec = style.sections[secIdx];
        SectionRow row{sec.name, "", sec.bars, ""};
        const char* baseMarker = korgMarkerFor(sec.type, opt.break_policy);
        size_t secEvents = 0;
        uint64_t secNoteOns = 0, secOtherEvs = 0;
        for (const auto& t : sec.tracks) {
            secEvents += t.events.size();
            uint64_t tn = 0, to = 0;
            countTrackSourceEvents(t, tn, to);
            secNoteOns += tn;
            secOtherEvs += to;
        }
        if (!baseMarker) {
            row.note = "Break not exported: marker form unconfirmed on Pa5X, Genos break import open (#26); source section '" + sec.name +
                       "' (" + std::to_string(secNoteOns) + " notes) is withheld by --break-policy withhold and accounted in the ledger as section_not_exported; use --break-policy cap to export it as a 1-bar 'br'";
            rep.dropped[kDropSection] += static_cast<uint32_t>(secEvents);
            rep.fidelity_ledger.addSuppressedEvents(secNoteOns, "section_not_exported", true);
            rep.fidelity_ledger.addSuppressedEvents(secOtherEvs, "section_not_exported", false);
            rep.sections.push_back(row);
            continue;
        }
        if (sec.bars == 0) {
            row.note = "zero-length section";
            rep.dropped[kDropSection] += static_cast<uint32_t>(secEvents);
            rep.fidelity_ledger.addSuppressedEvents(secNoteOns, "section_zero_bars", true);
            rep.fidelity_ledger.addSuppressedEvents(secOtherEvs, "section_zero_bars", false);
            rep.sections.push_back(row);
            continue;
        }
        if (!exportedSectionTypes.insert(sec.type).second) {
            row.note = "duplicate section type";
            rep.dropped[kDropSection] += static_cast<uint32_t>(secEvents);
            rep.fidelity_ledger.addSuppressedEvents(secNoteOns, "duplicate_section_type", true);
            rep.fidelity_ledger.addSuppressedEvents(secOtherEvs, "duplicate_section_type", false);
            rep.sections.push_back(row);
            continue;
        }

        const bool breakTruncated = (sec.type == SectionType::Break &&
                                     opt.break_policy == BreakPolicy::Yamaha1BarCap &&
                                     sec.bars > 1);
        const uint32_t effectiveBars = breakTruncated ? 1u : sec.bars;
        if (breakTruncated) {
            row.bars = 1;
            row.note = std::string(kDiagBreakTailTruncated) + ": truncated " +
                       std::to_string(sec.bars) + "-bar Break to Yamaha 1-bar cap";
            rep.warnings.push_back(std::string(kDiagBreakTailTruncated) +
                                   ": Fill In BA truncated from " +
                                   std::to_string(sec.bars) + " bars to 1 bar");
            addUniqueDiag(rep.quality_diagnostics, kDiagBreakTailTruncated);
        }

        const uint32_t src = sec.resolution ? sec.resolution : style.resolution;
        const uint8_t num = static_cast<uint8_t>(sec.beats_per_bar ? sec.beats_per_bar : 4);
        const uint8_t den = static_cast<uint8_t>(sec.beat_note ? sec.beat_note : 4);
        if (src == 0) { r.error = "section '" + sec.name + "' has no resolution"; return r; }
        const uint64_t barNum = uint64_t{dst} * 4 * num;
        if (barNum % den) { r.error = "meter " + std::to_string(num) + "/" + std::to_string(den) +
                                      " has no whole-tick bar at " + std::to_string(dst) + " PPQN"; return r; }
        const uint64_t len64 = uint64_t{effectiveBars} * (barNum / den);
        if (len64 > 0x0FFFFFFF) { r.error = "section '" + sec.name + "' too long"; return r; }
        const uint32_t len = static_cast<uint32_t>(len64);
        // Exact rational rescale of each absolute tick: no cumulative drift.
        auto conv = [&](uint64_t t) { return (t * dst + src / 2) / src; };

        struct PreparedTrack {
            const uasf::TrackDefinition* track = nullptr;
            int srcTrackIdx = -1;
            uint8_t srcCh = 0;
            uint8_t kch = 0xFF;
            bool is_drum_track = false;
            quality::AllocationOutcome allocOutcome = quality::AllocationOutcome::DirectCanonicalSlot;
            quality::CasmTrackView casm;
            std::vector<quality::NoteSpan> notes;
            std::map<uint64_t, quality::NoteSpan> originalNotes;
            std::vector<Event> nonNoteEvents;
            uint64_t notes_preserved_pre_stage4 = 0;
            uint64_t notes_adapted_pre_stage4 = 0;
            uint64_t notes_merged_pre_stage4 = 0;
            uint64_t notes_suppressed_pre_stage4 = 0;
        };

        std::vector<PreparedTrack> prepared;
        prepared.reserve(sec.tracks.size());

        const size_t firstSectionElement = r.style.elements.size();
        quality::SectionFidelitySummary secFidelity{};
        secFidelity.section = sec.type;
        secFidelity.section_name = sec.name;
        secFidelity.melodic_protection_applied =
            opt.reference_mode || isMelodicIntroOrEnding(sec.type);

        // Extract per-track NoteSpan + CC streams and run Stages 2 & 3 ONCE per source track
        // (strictly before CV splitting/cloning so no track is ever double-remapped or double-sanitized).
        std::map<uint64_t, int> provenanceToSrcTrack;
        const bool isIntroOrEndingSec = isMelodicIntroOrEnding(sec.type);
        for (size_t trIdx = 0; trIdx < sec.tracks.size(); ++trIdx) {
            const auto& tr = sec.tracks[trIdx];
            const uint8_t srcCh = tr.midi_channel;
            const uint8_t routed = resolveRoutedChannel(tr, opt);
            quality::AllocationOutcome allocOutcome = quality::AllocationOutcome::DirectCanonicalSlot;
            const uint8_t kch = resolveAllocatedTrack(secIdx, tr, &allocOutcome);

            auto [rowIt, fresh] = rows.try_emplace(srcCh);
            TrackRow& tr_row = rowIt->second;
            if (fresh) {
                tr_row.src_ch = srcCh;
                tr_row.korg_ch = kch;
                tr_row.name = tr.name;
                tr_row.role = tr.role;
                tr_row.ntr = tr.articulation.ntr;
                tr_row.ntt = tr.articulation.ntt;
                tr_row.family = familyOf(tr.name, tr.role, kch);
            } else if (tr_row.korg_ch == 0xFF && kch != 0xFF) {
                tr_row.korg_ch = kch;
                if (tr_row.family == "Unidentified") {
                    tr_row.family = familyOf(tr.name, tr.role, kch);
                }
            }

            if (kch == 0xFF) {
                uint64_t tn = 0, to = 0;
                countTrackSourceEvents(tr, tn, to);
                const std::string dropReason =
                    (allocOutcome == quality::AllocationOutcome::SuppressedFxTrigger)
                        ? "megavoice_dedicated_fx_track"
                        : "channel_capacity_overflow";
                if (allocOutcome == quality::AllocationOutcome::SuppressedFxTrigger) {
                    rep.megavoice_fx_notes_stripped += static_cast<uint32_t>(tn);
                    addUniqueDiag(rep.quality_diagnostics, "STYLE_QUAL_MEGAVOICE_FX_TRACK_SUPPRESSED");
                } else {
                    rep.dropped[kDropChannel] += static_cast<uint32_t>(tr.events.size());
                }
                rep.fidelity_ledger.addSuppressedEvents(tn, dropReason, true);
                rep.fidelity_ledger.addSuppressedEvents(to, dropReason, false);
                secFidelity.source_notes += tn;
                secFidelity.notes_suppressed += tn;
                continue;
            }

            std::vector<const uasf::MidiEvent*> evs;
            evs.reserve(tr.events.size());
            for (const auto& e : tr.events) evs.push_back(&e);
            std::stable_sort(evs.begin(), evs.end(),
                             [](const uasf::MidiEvent* a, const uasf::MidiEvent* b) { return a->tick < b->tick; });

            PreparedTrack pt;
            pt.track = &tr;
            pt.srcTrackIdx = static_cast<int>(trIdx);
            pt.srcCh = srcCh;
            pt.kch = kch;
            pt.allocOutcome = allocOutcome;
            pt.casm = buildCasmTrackView(tr, routed);

            // Track section-local Bank/PC updates while preserving active style-wide voice.
            VoiceSelect secVoice = activeVoice[srcCh];
            bool sawSecMsb = false, sawSecLsb = false, sawSecPc = false;

            // Phase 7 (P1-1): Identify 0-note SInt ghost / CC-only tracks whose CCs would collide
            // with an active owner on `kch` (or belong to a suppressed FX channel).
            uint64_t trackNoteOnCount = 0, trackOtherEvCount = 0;
            countTrackSourceEvents(tr, trackNoteOnCount, trackOtherEvCount);
            const bool dropZeroNoteGhostCcs =
                (opt.enable_casm_track_allocator || opt.suppress_zero_note_sint_ghosts) && (trackNoteOnCount == 0) &&
                (opt.suppress_zero_note_sint_ghosts ||
                 suppressedFxSrcChannels.count(srcCh) > 0 ||
                 (activeOwnersBySecAndKch.count({secIdx, kch}) > 0 &&
                  activeOwnersBySecAndKch[{secIdx, kch}].count(srcCh) == 0));

            std::vector<quality::NoteSpan> rawNotes;
            std::map<uint8_t, std::deque<size_t>> open;
            for (const auto* e : evs) {
                const uint64_t t = conv(e->tick);
                const bool isOn = e->type == MidiEventType::NoteOn && e->data2 > 0;
                const bool isOff = e->type == MidiEventType::NoteOff ||
                                   (e->type == MidiEventType::NoteOn && e->data2 == 0);
                if (isOn) {
                    ++secFidelity.source_notes;
                    if (breakTruncated && t >= len) {
                        ++rep.dropped[kDropBreakTail];
                        rep.fidelity_ledger.addSuppressedEvents(1, "break_1bar_cap", true);
                        ++secFidelity.notes_suppressed;
                        ++pt.notes_suppressed_pre_stage4;
                        continue;
                    }
                    open[e->data1].push_back(rawNotes.size());
                    rawNotes.push_back({static_cast<uint32_t>(std::min<uint64_t>(t, len)),
                                        UINT32_MAX, e->data1, e->data2, false, false, sourceNoteIds.at(e),
                                        static_cast<uint8_t>(NoteProvenance::SourcePreserved)});
                    auto original = rawNotes.back();
                    original.on_tick = static_cast<uint32_t>(std::min<uint64_t>(e->tick, UINT32_MAX));
                    sourceNoteSpans.emplace(original.provenance_id, original);
                } else if (isOff) {
                    auto& q = open[e->data1];
                    if (q.empty()) {
                        if (breakTruncated && t >= len) { ++rep.dropped[kDropBreakTail]; continue; }
                        ++rep.dropped[kDropOrphanOff];
                        continue;
                    }
                    rawNotes[q.front()].off_tick = static_cast<uint32_t>(std::min<uint64_t>(t, len));
                    sourceNoteSpans.at(rawNotes[q.front()].provenance_id).off_tick =
                        static_cast<uint32_t>(std::min<uint64_t>(e->tick, UINT32_MAX));
                    q.pop_front();
                } else if (e->type == MidiEventType::ProgramChange ||
                           (e->type == MidiEventType::ControlChange && (e->data1 == 0 || e->data1 == 32))) {
                    // Yamaha voice numbers mean nothing on Pa5X: never forward them.
                    if (e->type == MidiEventType::ProgramChange) {
                        if (tr_row.pc < 0) tr_row.pc = e->data1;
                        if (!sawSecPc) { secVoice.pc = e->data1; sawSecPc = true; }
                        activeVoice[srcCh].pc = e->data1;
                    } else if (e->data1 == 0) {
                        if (tr_row.msb < 0) tr_row.msb = e->data2;
                        if (!sawSecMsb) { secVoice.msb = e->data2; sawSecMsb = true; }
                        activeVoice[srcCh].msb = e->data2;
                    } else {
                        if (tr_row.lsb < 0) tr_row.lsb = e->data2;
                        if (!sawSecLsb) { secVoice.lsb = e->data2; sawSecLsb = true; }
                        activeVoice[srcCh].lsb = e->data2;
                    }
                    ++rep.dropped[kDropVoiceSelect];
                    rep.fidelity_ledger.addVoiceRemappedEvents(1);
                } else if (t >= len) {
                    ++rep.dropped[breakTruncated ? kDropBreakTail : kDropPastEnd];
                    rep.fidelity_ledger.addSuppressedEvents(1, breakTruncated ? "break_1bar_cap" : "event_past_section_end", false);
                } else if (dropZeroNoteGhostCcs) {
                    rep.fidelity_ledger.addSuppressedEvents(1, "zero_note_ghost_track_cc", false);
                } else {
                    if (srcCh == kch && t == e->tick) {
                        rep.fidelity_ledger.addPreservedEvents(1, false);
                    } else {
                        rep.fidelity_ledger.addAdaptedEvents(
                            1, (srcCh != kch) ? "channel_remap" : "ppqn_rescale", false);
                    }
                    pt.nonNoteEvents.push_back({static_cast<uint32_t>(t),
                                                static_cast<uint8_t>(static_cast<uint8_t>(e->type) | kch),
                                                e->data1, e->data2});
                }
            }

            for (const auto& note : rawNotes) {
                pt.originalNotes.emplace(note.provenance_id, sourceNoteSpans.at(note.provenance_id));
            }

            const bool drum = (kch == kDrumCh || kch == kPercCh);
            const uint32_t barTicks = static_cast<uint32_t>(barNum / den);
            std::vector<quality::NoteSpan> boundedNotes;
            boundedNotes.reserve(rawNotes.size());
            for (auto n : rawNotes) {
                if (!drum) {
                    tr_row.velocity_zones |= n.vel <= 64 ? 1 : n.vel <= 90 ? 2 : n.vel <= 100 ? 4 : 8;
                    if (n.pitch >= 96) ++tr_row.high_notes;
                }
                if (!drum && n.pitch <= kChordEventNoteMax) {
                    // Preserve 0..11 spans briefly into Stage 3 so MegaVoice classifier sees them;
                    // Stage 3 strips all 0..11 unconditionally in every mode (including Mode 0 Reference).
                    const uint32_t safeOn = (len >= 2) ? std::min<uint32_t>(n.on_tick, len - 2) : 0u;
                    n.on_tick = safeOn;
                    n.off_tick = safeOn + 1u;
                    boundedNotes.push_back(n);
                    continue;
                }
                if (len < 2 || n.on_tick >= len) {
                    ++rep.dropped[kDropLastTick];
                    rep.fidelity_ledger.addSuppressedEvents(1, "note_at_last_tick", true);
                    ++secFidelity.notes_suppressed;
                    ++pt.notes_suppressed_pre_stage4;
                    continue;
                }
                if (n.on_tick == len - 1) {
                    if (!grooveEnabled || n.off_tick <= n.on_tick) {
                        ++rep.dropped[kDropLastTick];
                        rep.fidelity_ledger.addSuppressedEvents(1, "note_at_last_tick", true);
                        ++secFidelity.notes_suppressed;
                        ++pt.notes_suppressed_pre_stage4;
                        continue;
                    }
                    // Preserve genuine final-tick anticipation (orig_dur > 0) for Stage 6a groove_normalizer.
                    n.off_tick = (n.off_tick == UINT32_MAX)
                                     ? len
                                     : std::min<uint32_t>(n.off_tick, len + barTicks);
                    boundedNotes.push_back(n);
                    continue;
                }
                if (grooveEnabled && n.off_tick <= n.on_tick) {
                    ++rep.zero_length_notes_fixed;
                }
                // A note past the last tick makes Pa append a measure: end it inside.
                n.off_tick = std::max(std::min(n.off_tick, len - 1), n.on_tick + 1);
                boundedNotes.push_back(n);
            }

            if (drum) {
                // ── Stage 2 (Q3 drum_remap.h) — ONCE per source Drum/Perc track ──
                if (opt.enable_drum_remap) {
                    const uasf::TrackRole drumRole =
                        (kch == kPercCh) ? uasf::TrackRole::Percussion : uasf::TrackRole::Drum;
                    const auto initIt = initialVoice.find(srcCh);
                    const bool switchedVoice = (initIt != initialVoice.end()) &&
                        ((secVoice.msb >= 0 && initIt->second.msb >= 0 && secVoice.msb != initIt->second.msb) ||
                         (secVoice.lsb >= 0 && initIt->second.lsb >= 0 && secVoice.lsb != initIt->second.lsb) ||
                         (secVoice.pc  >= 0 && initIt->second.pc  >= 0 && secVoice.pc  != initIt->second.pc));
                    static const std::string kEmptyTrackName;
                    const std::string& drumCatName = switchedVoice ? kEmptyTrackName : tr.name;
                    const quality::DrumKitCategory cat = quality::classifyDrumKitCategory(
                        secVoice.msb, secVoice.lsb, secVoice.pc, drumCatName, drumRole);
                    const bool isRevo = (secVoice.msb == 62 && secVoice.lsb == 100);
                    quality::FactoryPa5xDrumKitKeyMap factoryKit(cat);
                    const quality::IDrumKitKeyMap* resolvedTargetKit = nullptr;
                    auto lookupBridgeKit = [&](uint8_t ch) -> const quality::IDrumKitKeyMap* {
                        if (!opt.target_drum_key_maps) return nullptr;
                        const SoundRef* refPtr = nullptr;
                        if (const auto elit = effectiveElementSounds.find({sec.type, ch});
                            elit != effectiveElementSounds.end()) {
                            refPtr = &elit->second;
                        } else if (const auto sit = effectiveSounds.find(ch); sit != effectiveSounds.end()) {
                            refPtr = &sit->second;
                        }
                        if (!refPtr) return nullptr;
                        const auto kitIt = opt.target_drum_key_maps->find(
                            std::make_tuple(refPtr->msb, refPtr->lsb, refPtr->pc));
                        return kitIt == opt.target_drum_key_maps->end() ? nullptr : &kitIt->second;
                    };
                    if (kch == kDrumCh) {
                        resolvedTargetKit = opt.target_drum_key_map ? opt.target_drum_key_map : lookupBridgeKit(kDrumCh);
                    } else if (kch == kPercCh) {
                        resolvedTargetKit = opt.target_perc_key_map ? opt.target_perc_key_map : lookupBridgeKit(kPercCh);
                    }
                    const quality::IDrumKitKeyMap& targetKit =
                        resolvedTargetKit ? *resolvedTargetKit
                                          : static_cast<const quality::IDrumKitKeyMap&>(factoryKit);
                    const auto dr = quality::remapDrumTrack(boundedNotes, cat, targetKit, isRevo, dst);
                    rep.drum_notes_remapped_exact += dr.stats.passthrough_notes;
                    rep.drum_notes_remapped_approx += dr.stats.remapped_notes;
                    rep.drum_notes_unsupported += dr.stats.notes_dropped;
                    for (const auto& code : dr.diagnostic_codes) addUniqueDiag(rep.quality_diagnostics, code);
                    pt.notes = dr.notes;

                    // Defer surviving drum-note ledger credit until CV bucket emission so
                    // cv_shadowed_track drops are accounted accurately (P0-1).
                    pt.is_drum_track = true;
                    const uint64_t drumDropped = dr.stats.notes_dropped;
                    const uint64_t drumRemapped = dr.stats.remapped_notes;
                    const uint64_t drumKept = (boundedNotes.size() >= drumDropped + drumRemapped)
                                                  ? (boundedNotes.size() - drumDropped - drumRemapped)
                                                  : 0ULL;
                    if (drumDropped > 0) {
                        rep.fidelity_ledger.addSuppressedEvents(drumDropped, "drum_unsupported_key", true);
                        secFidelity.notes_suppressed += drumDropped;
                    }
                    pt.notes_adapted_pre_stage4 = drumRemapped;
                    if (allocOutcome == quality::AllocationOutcome::MergedCompatible) {
                        pt.notes_merged_pre_stage4 = drumKept;
                    } else {
                        pt.notes_preserved_pre_stage4 = drumKept;
                    }
                } else {
                    pt.is_drum_track = true;
                    const uint64_t drumAll = boundedNotes.size();
                    pt.notes = std::move(boundedNotes);
                    if (allocOutcome == quality::AllocationOutcome::MergedCompatible) {
                        pt.notes_merged_pre_stage4 = drumAll;
                    } else {
                        pt.notes_preserved_pre_stage4 = drumAll;
                    }
                }
                for (auto& n : pt.notes) {
                    if (!grooveEnabled && len >= 2) {
                        n.off_tick = std::max(std::min(n.off_tick, len - 1), n.on_tick + 1);
                    }
                    if (n.pitch < 35 || n.pitch > 81) ++rep.non_gm_drum_notes[n.pitch];
                }
            } else {
                // ── Stage 3 (Phase 7 P7-M3 megavoice_translator.h) — ONCE per source chord-driven track ──
                quality::MegaVoiceTranslateOptions mvOpt{};
                mvOpt.mode = (opt.megavoice_mode == quality::MegaVoiceMode::Preserve)
                                 ? quality::MegaVoiceConversionMode::Mode0_Reference
                                 : quality::MegaVoiceConversionMode::ModeA_Faithful;
                mvOpt.preserve_authored_performance = opt.faithful_semantics && !opt.translate_megavoice_velocities;
                mvOpt.ppqn = dst;
                mvOpt.tempo_mpqn = r.style.mpqn ? r.style.mpqn : 500000u;

                quality::TrackTimbreProfile secProf = quality::profileTrackTimbre(
                    secVoice.msb, secVoice.lsb, secVoice.pc, tr.name, tr.role,
                    boundedNotes, {}, srcCh, kch);
                const auto mvRes = quality::translateMegaVoiceTrack(
                    boundedNotes, sec.type, srcCh, secProf,
                    tr.name, tr.role, pt.casm, mvOpt);

                if (mvRes.chord_band_stripped > 0) {
                    rep.dropped[kDropChordRange] += mvRes.chord_band_stripped;
                    tr_row.chord_range_dropped += mvRes.chord_band_stripped;
                }
                const uint32_t fxStripped = mvRes.fx_suppressed;
                const uint32_t velReshaped = mvRes.vel_normalized + mvRes.articulations_remapped;
                rep.megavoice_fx_notes_stripped += fxStripped;
                rep.megavoice_vel_reshaped += velReshaped;
                if (opt.megavoice_mode != quality::MegaVoiceMode::Preserve &&
                    (fxStripped > 0 || velReshaped > 0 ||
                     mvRes.guitar_voices_trimmed > 0 || mvRes.guitar_voices_choked > 0 ||
                     mvRes.guitar_span_folded > 0)) {
                    ++rep.megavoice_tracks_sanitized;
                }
                for (const auto& code : mvRes.diagnostic_codes) addUniqueDiag(rep.quality_diagnostics, code);

                // Account for suppressed MegaVoice notes cleanly in fidelity_ledger.
                uint64_t mvSuppressedTotal = 0;
                if (mvRes.chord_band_stripped > 0) {
                    rep.fidelity_ledger.addSuppressedEvents(mvRes.chord_band_stripped, "megavoice_chord_range_0_11", true);
                    mvSuppressedTotal += mvRes.chord_band_stripped;
                }
                if (mvRes.fx_suppressed > 0) {
                    rep.fidelity_ledger.addSuppressedEvents(mvRes.fx_suppressed, "megavoice_fx_key", true);
                    mvSuppressedTotal += mvRes.fx_suppressed;
                }
                if (mvRes.guitar_voices_trimmed > 0) {
                    rep.fidelity_ledger.addSuppressedEvents(mvRes.guitar_voices_trimmed, "guitar_polyphony_cap", true);
                    mvSuppressedTotal += mvRes.guitar_voices_trimmed;
                }
                if (mvRes.guitar_voices_choked > 0) {
                    // Choked ringing guitar strings are duration-shortened (off_tick = new_on_tick),
                    // NOT dropped/suppressed: record as an adaptation reason so note conservation is never inflated.
                    rep.fidelity_ledger.adaptation_reasons["guitar_polyphony_choke"] += mvRes.guitar_voices_choked;
                }
                secFidelity.notes_suppressed += mvSuppressedTotal;

                pt.notes.reserve(mvRes.notes.size());
                uint64_t postMvDropped = 0;
                for (auto n : mvRes.notes) {
                    if (n.pitch <= kChordEventNoteMax) {
                        ++rep.dropped[kDropChordRange];
                        ++tr_row.chord_range_dropped;
                        rep.fidelity_ledger.addSuppressedEvents(1, "megavoice_chord_range_0_11", true);
                        ++secFidelity.notes_suppressed;
                        ++postMvDropped;
                        continue;
                    }
                    if (len < 2 || (!grooveEnabled && n.on_tick >= len - 1) || n.on_tick >= len) {
                        rep.fidelity_ledger.addSuppressedEvents(1, "note_at_last_tick", true);
                        ++secFidelity.notes_suppressed;
                        ++postMvDropped;
                        continue;
                    }
                    if (!grooveEnabled) {
                        n.off_tick = std::max(std::min(n.off_tick, len - 1), n.on_tick + 1);
                    }
                    pt.notes.push_back(n);
                }

                // Exact surviving count vs boundedNotes.size() guarantees zero unaccounted drift!
                const uint64_t surviving = pt.notes.size();
                const uint64_t accountedSoFar = mvSuppressedTotal + postMvDropped + surviving;
                if (boundedNotes.size() > accountedSoFar) {
                    const uint64_t remDrop = boundedNotes.size() - accountedSoFar;
                    rep.fidelity_ledger.addSuppressedEvents(remDrop, "megavoice_fx_key", true);
                    secFidelity.notes_suppressed += remDrop;
                }
                if (allocOutcome == quality::AllocationOutcome::MergedCompatible) {
                    pt.notes_merged_pre_stage4 = surviving;
                } else {
                    const uint64_t adapted = std::min<uint64_t>(surviving, velReshaped);
                    pt.notes_adapted_pre_stage4 = adapted;
                    pt.notes_preserved_pre_stage4 = surviving - adapted;
                }
            }

            if (isIntroOrEndingSec && !pt.is_drum_track && isChordDriven(pt.kch)) {
                for (const auto& n : pt.notes) {
                    if (n.provenance_id != 0) provenanceToSrcTrack[n.provenance_id] = pt.srcTrackIdx;
                }
            }
            prepared.push_back(std::move(pt));
        }

        // ── Stage 1 (Q2 cv_splitter.h) — Per-Section CASM Route + Chord-Mute -> CV1..CV6 ──
        // Phase 7 (P1-1): Exclude 0-note tracks (e.g. SInt ghost CCs) from cv_splitter so
        // empty conditional tracks NEVER trigger spurious CV2 splits or channel-merge warnings!
        std::vector<quality::SectionTrackInput> splitInputs;
        splitInputs.reserve(prepared.size());
        std::vector<size_t> zeroNotePreparedIndices;
        std::map<const quality::SectionTrackInput*, size_t> inputToPreparedIdx;
        std::vector<size_t> splitPreparedIndices;
        for (size_t i = 0; i < prepared.size(); ++i) {
            if (prepared[i].notes.empty()) {
                zeroNotePreparedIndices.push_back(i);
                continue;
            }
            splitInputs.push_back({prepared[i].track, prepared[i].casm, prepared[i].kch});
            splitPreparedIndices.push_back(i);
        }
        for (size_t i = 0; i < splitInputs.size(); ++i) {
            inputToPreparedIdx[&splitInputs[i]] = splitPreparedIndices[i];
        }

        quality::CvSplitPlan splitPlan;
        if (opt.enable_cv_split) {
            splitPlan = quality::planSectionCvs(sec.type, sec.name, splitInputs);
            if (splitPlan.buckets.size() > 1) {
                rep.cv_splits_created += static_cast<uint32_t>(splitPlan.buckets.size() - 1);
            }
            rep.shadowed_tracks_dropped += splitPlan.shadowed_tracks_dropped;
            for (const auto& d : splitPlan.diagnostics) {
                addUniqueDiag(rep.quality_diagnostics, d.code);
                if (d.code == "STYLE_QUAL_CV_SLOTS_EXHAUSTED") {
                    rep.warnings.push_back(d.code + " (" + d.section + "): " + d.detail);
                }
            }
        } else if (opt.reference_translator_v1) {
            splitPlan = quality::planSingleCvMajor(sec.type, sec.name, splitInputs, baseMarker);
            rep.shadowed_tracks_dropped += splitPlan.shadowed_tracks_dropped;
            for (const auto& d : splitPlan.diagnostics) {
                addUniqueDiag(rep.quality_diagnostics, d.code);
            }
        } else {
            quality::CvBucket single;
            single.cv_index = (sec.type == SectionType::Break) ? 0 : 1;
            single.marker = baseMarker;
            single.reference_chord = arranger::ChordType::Major;
            single.tracks.reserve(splitInputs.size());
            for (const auto& inp : splitInputs) single.tracks.push_back(&inp);
            splitPlan.buckets.push_back(std::move(single));
        }

        // ── Stage 4 (Q3 source_chord_normalizer.h) + Stage 7 Element Assembly ──
        std::vector<bool> preparedCountedInLedger(prepared.size(), false);
        for (size_t bucketIdx = 0; bucketIdx < splitPlan.buckets.size(); ++bucketIdx) {
            const auto& bucket = splitPlan.buckets[bucketIdx];
            if (bucket.marker.empty()) continue;

            Element el;
            el.marker = bucket.marker;
            el.num = num;
            el.den = den;
            el.length = len;

            std::map<uint8_t, uint8_t> owner; // Korg channel -> first source channel in this CV bucket
            std::map<uint8_t, std::vector<quality::NoteSpan>> bucketNotesByKch;
            std::map<uint8_t, importers::sff1::XgPartMixParams> bucketXgParams;
            std::map<int, Report::IntroEndingTrackPitchAudit> introEndAuditBySrcTrack;
            const bool auditIntroEndBucket = isIntroOrEndingSec && bucketIdx == 0;
            if (bucketIdx == 0) {
                // Emit surviving non-note CCs of 0-note tracks into primary bucket only (never CV-split).
                for (size_t zIdx : zeroNotePreparedIndices) {
                    const auto& zpt = prepared[zIdx];
                    preparedCountedInLedger[zIdx] = true;
                    for (const auto& ev : zpt.nonNoteEvents) {
                        el.events.push_back(ev);
                    }
                }
            }
            for (const auto* inp : bucket.tracks) {
                const auto idxIt = inputToPreparedIdx.find(inp);
                if (idxIt == inputToPreparedIdx.end()) continue;
                const size_t pIdx = idxIt->second;
                const auto& pt = prepared[pIdx];

                auto [own, first] = owner.try_emplace(pt.kch, pt.srcCh);
                if (!first && own->second != pt.srcCh && mergeWarned.insert({own->second, pt.srcCh}).second) {
                    const std::string mwarn = "Genos channels " + std::to_string(own->second + 1) + " and " +
                                              std::to_string(pt.srcCh + 1) + " both play Korg " + korgTrackName(pt.kch) +
                                              " (merged; their NTR/NTT may differ)";
                    rep.warnings.push_back(mwarn);
                    if (mergedWarningByKch.find(pt.kch) == mergedWarningByKch.end()) {
                        mergedWarningByKch[pt.kch] = mwarn;
                    }
                }
                if (pt.track && pt.track->articulation.has_casm_meta &&
                    (pt.track->articulation.zone_low > 0 || pt.track->articulation.zone_high < 127) &&
                    zoneAdvisoryByKch.find(pt.kch) == zoneAdvisoryByKch.end()) {
                    const auto& a = pt.track->articulation;
                    zoneAdvisoryByKch[pt.kch] =
                        "Main zone " + std::to_string(a.zone_low) + ".." + std::to_string(a.zone_high) +
                        " (LowZone NTR=" + std::to_string(a.low_zone.ntr) + "/NTT=" + std::to_string(a.low_zone.ntt) +
                        ", HighZone NTR=" + std::to_string(a.high_zone.ntr) + "/NTT=" + std::to_string(a.high_zone.ntt) + ")";
                }
                if (mixEnabled && opt.enable_xg_sysex_mix_injection) {
                    auto xgit = style.xg_sysex.parts.find(pt.srcCh);
                    if (xgit == style.xg_sysex.parts.end() && pt.casm.has_casm && pt.casm.dest_ch <= 15) {
                        xgit = style.xg_sysex.parts.find(pt.casm.dest_ch);
                    }
                    if (xgit != style.xg_sysex.parts.end()) {
                        // Keyed by post-route, post-swap Korg channel (first source channel wins on merge).
                        bucketXgParams.try_emplace(pt.kch, toXgPartMixParams(xgit->second));
                    }
                }

                for (const auto& ev : pt.nonNoteEvents) {
                    el.events.push_back(ev);
                }

                const std::vector<quality::NoteSpan>* emitNotes = &pt.notes;
                quality::NormalizeResult normRes;
                if (auditIntroEndBucket && !pt.is_drum_track && isChordDriven(pt.kch) && !pt.notes.empty()) {
                    auto& aud = introEndAuditBySrcTrack[pt.srcTrackIdx];
                    aud.marker = el.marker;
                    aud.src_track_idx = pt.srcTrackIdx;
                    aud.target_channel = pt.kch;
                    aud.selected = true;
                    for (const auto& sn : pt.notes) {
                        const auto oit = pt.originalNotes.find(sn.provenance_id);
                        const uint8_t expPitch = (oit != pt.originalNotes.end()) ? oit->second.pitch : sn.pitch;
                        if (expPitch < 128u) ++aud.expected_pitches[expPitch];
                    }
                }
                if (opt.enable_source_chord_normalization && isChordDriven(pt.kch)) {
                    // Phase 7 (RC-04): Exempt melodic Intro 1..3, Ending 1..3, and CASM Melody/Bypass tracks
                    // from destructive per-note mid-phrase octave clamping and LIL mud lift!
                    const uint8_t nttLow = static_cast<uint8_t>(pt.casm.ntt & 0x7Fu);
                    const bool isMelodyOrBypass =
                        pt.casm.has_casm &&
                        ((pt.casm.ntr == 1 && nttLow == 0) ||
                         (pt.casm.ntr != 2 && !pt.casm.ntt_bass && (nttLow == 1 || nttLow == 3 || nttLow == 4)));
                    const bool exemptMelodicClamping = isMelodicIntroOrEnding(sec.type) || isMelodyOrBypass;
                    const bool exemptAllRewrite = opt.exempt_intro_ending_rewrite && isMelodicIntroOrEnding(sec.type);

                    // Normalized ONCE per (source_track, target_cv_chord) — never double-transposed!
                    quality::NormalizeOptions nOpt{};
                    nOpt.snap_quality = opt.enable_quality_snapping;
                    nOpt.clamp_register = opt.enable_register_clamp;
                    nOpt.exempt_all_rewrite = exemptAllRewrite;
                    normRes = quality::normalizeTrackToPa5xReference(
                        pt.notes, pt.kch, pt.track->role, pt.casm, bucket.reference_chord, exemptMelodicClamping, nOpt);
                    emitNotes = &normRes.notes;
                    if (normRes.normalized_from_non_c || normRes.notes_transposed > 0 || normRes.quality_remapped > 0) {
                        ++rep.tracks_source_chord_normalized;
                    }
                    rep.register_violations_fixed += normRes.register_violations_fixed;
                    // Record primary Pa5X Style Edit advice per Korg track (prefer Main1 cv1, else first seen).
                    if (adviceByKch.find(pt.kch) == adviceByKch.end() ||
                        (sec.type == SectionType::Main1 && bucket.cv_index == 1)) {
                        adviceByKch[pt.kch] = normRes.advice;
                    }
                    if (bucket.cv_index <= 1) {
                        rawElementAdvice.emplace_back(bucket.marker, normRes.advice);
                    }
                }

                // Account surviving source notes (BOTH drum and melodic) into fidelity_ledger ONCE
                // on first CV appearance; additional CV clones are recorded as newly_synthesized("cv_clone_bar") (P0-1).
                const bool firstAppearance = !preparedCountedInLedger[pIdx];
                if (firstAppearance) {
                    preparedCountedInLedger[pIdx] = true;
                    if (pt.is_drum_track) {
                        if (pt.notes_adapted_pre_stage4 > 0) {
                            rep.fidelity_ledger.addAdaptedEvents(pt.notes_adapted_pre_stage4, "drum_key_remap", true);
                            secFidelity.notes_adapted += pt.notes_adapted_pre_stage4;
                        }
                        if (pt.notes_merged_pre_stage4 > 0) {
                            rep.fidelity_ledger.addMergedEvents(pt.notes_merged_pre_stage4, true);
                            secFidelity.notes_merged += pt.notes_merged_pre_stage4;
                        }
                        if (pt.notes_preserved_pre_stage4 > 0) {
                            rep.fidelity_ledger.addPreservedEvents(pt.notes_preserved_pre_stage4, true);
                            secFidelity.notes_preserved += pt.notes_preserved_pre_stage4;
                        }
                    } else if (pt.notes_merged_pre_stage4 > 0) {
                        rep.fidelity_ledger.addMergedEvents(pt.notes_merged_pre_stage4, true);
                        secFidelity.notes_merged += pt.notes_merged_pre_stage4;
                    } else {
                        uint64_t normChanged =
                            opt.enable_source_chord_normalization
                                ? std::min<uint64_t>(
                                      pt.notes_preserved_pre_stage4,
                                      static_cast<uint64_t>(normRes.notes_transposed + normRes.quality_remapped +
                                                            normRes.register_violations_fixed))
                                : 0ULL;
                        const uint64_t mvAdapted = pt.notes_adapted_pre_stage4;
                        const uint64_t remainingPreserved = pt.notes_preserved_pre_stage4 - normChanged;
                        if (mvAdapted > 0) {
                            rep.fidelity_ledger.addAdaptedEvents(mvAdapted, "megavoice_vel_curve", true);
                            secFidelity.notes_adapted += mvAdapted;
                        }
                        if (normChanged > 0) {
                            rep.fidelity_ledger.addAdaptedEvents(normChanged, "source_chord_normalize", true);
                            secFidelity.notes_adapted += normChanged;
                        }
                        if (remainingPreserved > 0) {
                            if (pt.allocOutcome == quality::AllocationOutcome::ReallocatedToFreeAccSlot) {
                                rep.fidelity_ledger.addAdaptedEvents(remainingPreserved, "reallocated_free_acc_slot", true);
                                secFidelity.notes_adapted += remainingPreserved;
                            } else {
                                rep.fidelity_ledger.addPreservedEvents(remainingPreserved, true);
                                secFidelity.notes_preserved += remainingPreserved;
                            }
                        }
                    }
                    secFidelity.output_notes += emitNotes->size();
                } else if (!emitNotes->empty()) {
                    rep.fidelity_ledger.addSynthesizedEvents(emitNotes->size(), "cv_clone_bar", true);
                    secFidelity.notes_synthesized += emitNotes->size();
                    secFidelity.output_notes += emitNotes->size();
                }

                auto& dstNotes = bucketNotesByKch[pt.kch];
                for (auto note : *emitNotes) {
                    if (!firstAppearance) {
                        note.provenance_id = 0;
                        note.provenance_bucket = static_cast<uint8_t>(NoteProvenance::Synthesized);
                    } else if (pt.allocOutcome == quality::AllocationOutcome::MergedCompatible) {
                        note.provenance_bucket = static_cast<uint8_t>(NoteProvenance::SourceMerged);
                    } else {
                        const auto original = pt.originalNotes.find(note.provenance_id);
                        if (original != pt.originalNotes.end() &&
                            (note.on_tick != original->second.on_tick || note.off_tick != original->second.off_tick ||
                             note.pitch != original->second.pitch || note.vel != original->second.vel ||
                             pt.srcCh != pt.kch ||
                             pt.allocOutcome == quality::AllocationOutcome::ReallocatedToFreeAccSlot))
                            note.provenance_bucket = static_cast<uint8_t>(NoteProvenance::SourceAdapted);
                    }
                    dstNotes.push_back(note);
                }
            }

            {
                std::map<uint8_t, std::vector<uint8_t>> ownersByKch;   // target channel -> distinct source owners (bucket order)
                for (const auto* inp : bucket.tracks) {
                    const auto idxIt = inputToPreparedIdx.find(inp);
                    if (idxIt == inputToPreparedIdx.end()) continue;
                    auto& v = ownersByKch[prepared[idxIt->second].kch];
                    if (std::find(v.begin(), v.end(), prepared[idxIt->second].srcCh) == v.end()) v.push_back(prepared[idxIt->second].srcCh);
                }
                auto ownerSecLevel = [&](uint8_t srcCh, uint8_t kch, int cc) -> int {
                    if (const auto sit = secOwnerTick0Cc.find({secIdx, srcCh, cc}); sit != secOwnerTick0Cc.end()) {
                        return sit->second;
                    }
                    if (cc == 7 && mixEnabled && opt.enable_xg_sysex_mix_injection) {
                        if (const auto xit = bucketXgParams.find(kch);
                            xit != bucketXgParams.end() && xit->second.volume.has_value()) {
                            return static_cast<int>(std::min<uint8_t>(*xit->second.volume, 127u));
                        }
                    }
                    return ownerMode(srcCh, cc);
                };
                for (const auto& [kch, srcs] : ownersByKch) {
                    quality::OwnerLevel lv;
                    lv.cc7 = ownerSecLevel(srcs.front(), kch, 7);
                    lv.cc11 = ownerSecLevel(srcs.front(), kch, 11);
                    for (size_t k = 1; k < srcs.size(); ++k)
                        if (ownerSecLevel(srcs[k], kch, 7) != lv.cc7 || ownerSecLevel(srcs[k], kch, 11) != lv.cc11) lv.conflict = true;
                    controllerOwnerHints[{bucket.marker, kch}] = lv;
                }
            }

            // ── Stage 6a (Q5-Wire groove_normalizer.h) — ONCE per (CV bucket, Korg track) before NoteOn/NoteOff ──
            const uint32_t barTicks = static_cast<uint32_t>(barNum / den);
            const bool bakeThisSection =
                opt.enable_bake_rubato ||
                (opt.auto_bake_intro_ending_rubato && isMelodicIntroOrEnding(sec.type));
            quality::GrooveNormalizeOptions gopt{};
            gopt.preserve_anticipations = true;
            gopt.deoverlap_same_pitch = true;
            gopt.bake_rubato = bakeThisSection;
            gopt.is_looping_main = (sec.type >= SectionType::Main1 && sec.type <= SectionType::Main4);
            gopt.base_mpqn = r.style.mpqn ? r.style.mpqn : 500000u;
            gopt.ppqn = dst;

            std::vector<std::pair<uint32_t, uint32_t>> secTemposDst;
            if (grooveEnabled && bakeThisSection) {
                const std::vector<std::pair<uint32_t, uint32_t>>* srcTemposPtr = nullptr;
                if (const auto tit = opt.section_tempos.find(sec.type);
                    tit != opt.section_tempos.end() && !tit->second.empty()) {
                    srcTemposPtr = &tit->second;
                } else if (!sec.tempos.empty()) {
                    srcTemposPtr = &sec.tempos;
                }
                if (srcTemposPtr) {
                    secTemposDst.reserve(srcTemposPtr->size());
                    for (const auto& [srcTk, mpqn] : *srcTemposPtr) {
                        const uint64_t dstTk = conv(srcTk);
                        if (dstTk < len && mpqn > 0) {
                            secTemposDst.emplace_back(static_cast<uint32_t>(dstTk), mpqn);
                        }
                    }
                }
            }

            uint64_t expectedBucketNotes = 0;
            for (const auto& [kch, kchNotes] : bucketNotesByKch) {
                expectedBucketNotes += kchNotes.size();
            }

            bool elementRubatoBaked = false;
            uint32_t activeLen = len;
            for (auto& [kch, kchNotes] : bucketNotesByKch) {
                if (grooveEnabled) {
                    quality::GrooveNormalizeOptions chGopt = gopt;
                    chGopt.is_drum_track = (kch == kDrumCh || kch == kPercCh);
                    const auto gstats = quality::normalizeTrackGroove(kchNotes, len, barTicks, secTemposDst, chGopt);
                    rep.same_pitch_overlaps_fixed += gstats.same_pitch_overlaps_fixed;
                    rep.zero_length_notes_fixed += gstats.zero_length_notes_fixed;
                    rep.anticipations_preserved += gstats.anticipations_preserved;
                    if (gstats.rubato_baked && gstats.new_element_length_ticks >= 2u &&
                        gstats.new_element_length_ticks <= 0x0FFFFFFFu &&
                        (barTicks == 0u || gstats.new_element_length_ticks % barTicks == 0u)) {
                        elementRubatoBaked = true;
                        activeLen = gstats.new_element_length_ticks;
                    }
                }
            }
            if (elementRubatoBaked) {
                ++rep.rubato_elements_baked;
                rep.rubato_baked_markers.insert(el.marker);
                el.length = activeLen;
                // CCR-05 P1-2: Apply the exact same piecewise tempo warp to all timed non-note
                // events (CC64 sustain, CC11 expression, pitch bend, CCs) while preserving tick-0
                // init events at tick 0 and clamping strictly < activeLen.
                const auto warpMap = quality::buildRubatoWarpMap(len, barTicks, secTemposDst, gopt.base_mpqn);
                for (auto& ev : el.events) {
                    if (warpMap.active) {
                        ev.tick = warpMap.warpNonNoteTick(ev.tick);
                    }
                    if (ev.tick >= activeLen) ev.tick = activeLen - 1u;
                }
            }
            // P7.1-M2: MODE_0_REFERENCE has no groove pass; close staggered same-pitch retriggers deterministically
            // (NoteOff moves to the retrigger tick; both NoteOns kept). Equal-tick duplicates are diagnosed, never "fixed".
            if ((opt.reference_mode || opt.faithful_semantics) && !grooveEnabled) {
                for (auto& [kch, kchNotes] : bucketNotesByKch) {
                    (void)kch;
                    const auto cs = quality::closeSamePitchRetriggers(kchNotes);
                    rep.fidelity_ledger.same_pitch_retrigger_closures += cs.closed;
                    rep.fidelity_ledger.unrepresentable_same_tick_overlaps += cs.unrepresentable_same_tick;
                    if (cs.closed) {
                        rep.fidelity_ledger.adaptation_reasons["same_pitch_lifecycle_retrigger_close"] += cs.closed;
                        addUniqueDiag(rep.quality_diagnostics, "STYLE_QUAL_SAME_PITCH_LIFECYCLE_RETRIGGER_CLOSE");
                    }
                    if (cs.unrepresentable_same_tick) {
                        addUniqueDiag(rep.quality_diagnostics, "STYLE_QUAL_UNREPRESENTABLE_SAME_TICK_OVERLAP");
                        rep.warnings.push_back("unrepresentable_same_tick_overlap (" + sec.name + ", Korg ch " +
                                               std::to_string(int(kch) + 1) + "): " +
                                               std::to_string(cs.unrepresentable_same_tick) +
                                               " equal-tick same-pitch duplicate(s) left as-is (KSV-010/018 unchanged)");
                    }
                    const uint64_t mv = std::min<uint64_t>(cs.closed_preserved_to_adapted, secFidelity.notes_preserved);
                    secFidelity.notes_preserved -= mv;
                    secFidelity.notes_adapted += mv;
                }
            }
            uint64_t emittedBucketNotes = 0;
            for (auto& [kch, kchNotes] : bucketNotesByKch) {
                const uint8_t onSt = static_cast<uint8_t>(0x90 | kch);
                const uint8_t offSt = static_cast<uint8_t>(0x80 | kch);
                for (auto n : kchNotes) {
                    if (activeLen < 2 || n.on_tick >= activeLen - 1) continue;
                    n.off_tick = std::max(std::min(n.off_tick, activeLen - 1), n.on_tick + 1);
                    const auto original = sourceNoteSpans.find(n.provenance_id);
                    if (n.provenance_bucket == static_cast<uint8_t>(NoteProvenance::SourcePreserved) &&
                        original != sourceNoteSpans.end() &&
                        (n.on_tick != original->second.on_tick || n.off_tick != original->second.off_tick ||
                         n.pitch != original->second.pitch || n.vel != original->second.vel))
                        n.provenance_bucket = static_cast<uint8_t>(NoteProvenance::SourceAdapted);
                    el.events.push_back({n.on_tick, onSt, n.pitch, n.vel, n.provenance_id, n.provenance_bucket});
                    el.events.push_back({n.off_tick, offSt, n.pitch, 0, n.provenance_id, n.provenance_bucket});
                    if (auditIntroEndBucket && isChordDriven(kch) && n.pitch < 128u) {
                        if (const auto pit = provenanceToSrcTrack.find(n.provenance_id);
                            pit != provenanceToSrcTrack.end()) {
                            if (const auto ait = introEndAuditBySrcTrack.find(pit->second);
                                ait != introEndAuditBySrcTrack.end()) {
                                const uint8_t origPitch =
                                    (original != sourceNoteSpans.end() && original->second.pitch < 128u)
                                        ? original->second.pitch
                                        : n.pitch;
                                ++ait->second.emitted_pitches[n.pitch];
                                ait->second.expected_tick_pitches.emplace_back(n.on_tick, origPitch);
                                ait->second.emitted_tick_pitches.emplace_back(n.on_tick, n.pitch);
                            }
                        }
                    }
                    ++emittedBucketNotes;
                }
            }
            if (auditIntroEndBucket) {
                for (auto& [sIdx, aud] : introEndAuditBySrcTrack) {
                    (void)sIdx;
                    std::sort(aud.expected_tick_pitches.begin(), aud.expected_tick_pitches.end());
                    std::sort(aud.emitted_tick_pitches.begin(), aud.emitted_tick_pitches.end());
                    rep.intro_ending_pitch_audits.push_back(std::move(aud));
                }
            }
            if (emittedBucketNotes < expectedBucketNotes) {
                const uint64_t droppedAtEmit = expectedBucketNotes - emittedBucketNotes;
                if (bucketIdx == 0) {
                    rep.fidelity_ledger.reclassifySourceEventsToSuppressed(
                        droppedAtEmit, "note_dropped_post_groove_or_last_tick", true);
                    secFidelity.notes_suppressed += droppedAtEmit;
                } else {
                    rep.fidelity_ledger.removeSynthesizedEvents(droppedAtEmit, "cv_clone_bar", true);
                    if (secFidelity.notes_synthesized >= droppedAtEmit) secFidelity.notes_synthesized -= droppedAtEmit;
                }
                if (secFidelity.output_notes >= droppedAtEmit) secFidelity.output_notes -= droppedAtEmit;
            }

            std::map<uint8_t, SoundRef> sounds = effectiveSounds;
            for (const auto& [key, s] : effectiveElementSounds) {
                if (key.first == sec.type) {
                    sounds[key.second] = s;
                    emittedElementSwitches.insert(key);
                    const bool isUserEl = opt.element_sounds.count(key) > 0;
                    std::string line = bucket.marker + " " + korgTrackName(key.second) + ": MSB " +
                                       std::to_string(s.msb) + " LSB " + std::to_string(s.lsb) +
                                       " PC " + std::to_string(s.pc);
                    if (!isUserEl) {
                        if (const auto lit = elementSoundLabels.find(key);
                            lit != elementSoundLabels.end() && !lit->second.empty()) {
                            line += " (" + lit->second + ", auto match)";
                        } else {
                            line += " (auto match)";
                        }
                    }
                    rep.element_sounds.push_back(std::move(line));
                }
            }
            // Section-disjoint multiplexed sound switching (P2-2): record override into
            // emittedElementSwitches, effectiveElementSounds, and rep.element_sounds so
            // report.md, soundmap.txt, and SMF Bank/PC bytes stay 100% synchronized!
            if (opt.enable_sound_matching) {
                for (const auto& [kch, ownerSrcCh] : owner) {
                    if (opt.sounds.count(kch) || effectiveElementSounds.count({sec.type, kch})) continue;
                    const auto kit = matchByKorgCh.find(kch);
                    if (kit != matchByKorgCh.end() && kit->second.profile.src_ch == ownerSrcCh) continue;
                    if (const auto mit = matchBySrcCh.find(ownerSrcCh);
                        mit != matchBySrcCh.end() && mit->second.selected.has_value()) {
                        const auto defIt = sounds.find(kch);
                        const auto& srcRef = *mit->second.selected;
                        if (defIt == sounds.end() ||
                            defIt->second.msb != srcRef.msb ||
                            defIt->second.lsb != srcRef.lsb ||
                            defIt->second.pc != srcRef.pc) {
                            sounds[kch] = srcRef;
                            const auto swKey = std::make_pair(sec.type, kch);
                            effectiveElementSounds[swKey] = srcRef;
                            emittedElementSwitches.insert(swKey);
                            std::string candLabel;
                            for (const auto& c : mit->second.top_candidates) {
                                if (c.ref.msb == srcRef.msb && c.ref.lsb == srcRef.lsb && c.ref.pc == srcRef.pc) {
                                    candLabel = c.display_name;
                                    break;
                                }
                            }
                            if (!candLabel.empty()) elementSoundLabels[swKey] = candLabel;
                            std::string swLine = bucket.marker + " " + korgTrackName(kch) + ": MSB " +
                                                 std::to_string(srcRef.msb) + " LSB " + std::to_string(srcRef.lsb) +
                                                 " PC " + std::to_string(srcRef.pc) +
                                                 (candLabel.empty() ? " (auto match)" : (" (" + candLabel + ", auto match)"));
                            rep.element_sounds.push_back(std::move(swLine));
                        }
                    }
                }
            }
            if (opt.enable_sound_matching && opt.enable_gm2_family_fallback) {
                for (const auto& [kch, kchNotes] : bucketNotesByKch) {
                    if (kchNotes.empty() || sounds.count(kch)) continue;
                    if (kch == kDrumCh || kch == kPercCh) {
                        sounds[kch] = SoundRef{120, 0, 0};
                    } else {
                        uint8_t gmPc = (kch == kBassCh) ? 33u : 0u;
                        if (const auto kit = matchByKorgCh.find(kch); kit != matchByKorgCh.end()) {
                            gmPc = quality::makeGm2FamilyFallbackCandidate(kit->second.profile).ref.pc;
                        }
                        sounds[kch] = SoundRef{121, 0, gmPc};
                    }
                }
            }
            for (const auto& [kch, s] : sounds) {
                el.events.push_back({0, static_cast<uint8_t>(0xB0 | kch), 0, s.msb});
                el.events.push_back({0, static_cast<uint8_t>(0xB0 | kch), 32, s.lsb});
                el.events.push_back({0, static_cast<uint8_t>(0xC0 | kch), s.pc, 0});
                rep.fidelity_ledger.addSynthesizedEvents(3, "korg_target_bank_pc", false);
            }
            // Stable and without d2; keep exact source order for same-tick CCs/PitchBend
            // (rank == 3) on the same channel so multi-CC RPN/NRPN sequences (101->100->6->38
            // and 99->98->6->38) are NEVER scrambled before Stage 6b mix hygiene.
            std::stable_sort(el.events.begin(), el.events.end(), [](const Event& a, const Event& b) {
                const int ra = rank(a);
                const int rb = rank(b);
                return std::make_tuple(a.tick, ra, a.status, ra == 3 ? uint8_t{0} : a.d1) <
                       std::make_tuple(b.tick, rb, b.status, rb == 3 ? uint8_t{0} : b.d1);
            });

            // ── Stage 6b (Q5-Wire mix_normalizer.h) — ONCE per assembled element ──
            if (mixEnabled) {
                quality::MixNormalizeOptions mopt{};
                mopt.filter_proprietary_ccs = true;
                mopt.enforce_loop_resets = true;
                mopt.normalize_headroom = opt.enable_headroom_normalization;
                mopt.inject_xg_mix_ccs = opt.enable_xg_sysex_mix_injection;
                const auto mstats = quality::normalizeElementMix(el, bucketXgParams, mopt);
                rep.proprietary_ccs_stripped += mstats.proprietary_ccs_stripped;
                rep.sustain_resets_added += mstats.sustain_resets_added;
                rep.pitchbend_resets_added += mstats.pitchbend_resets_added;
                rep.expression_resets_added += mstats.expression_resets_added;
                rep.tracks_gain_adjusted += mstats.tracks_gain_adjusted;
                rep.xg_sysex_params_translated += mstats.xg_params_translated;
                if (bucketIdx == 0 && mstats.proprietary_ccs_stripped > 0) {
                    rep.fidelity_ledger.reclassifySourceEventsToSuppressed(
                        mstats.proprietary_ccs_stripped, "mix_proprietary_cc_stripped", false);
                }
                const uint64_t mixResets = mstats.sustain_resets_added +
                                           mstats.pitchbend_resets_added +
                                           mstats.expression_resets_added;
                if (mixResets > 0) {
                    rep.fidelity_ledger.addSynthesizedEvents(mixResets, "mix_loop_reset", false);
                }
                if (mstats.xg_params_translated > 0) {
                    rep.fidelity_ledger.addSynthesizedEvents(mstats.xg_params_translated, "xg_sysex_mix_cc", false);
                }
            }

            // ── Phase 7 Structural CC Hygiene (Mode 0 Reference + Mode A Faithful; skipped in raw()) ──
            if (opt.reference_mode || opt.faithful_semantics || mixEnabled) {
                applyStructuralCcHygiene(el, crossSectionLastCc11, rep, bucketIdx == 0);
            }

            std::set<uint64_t> postMixAdapted;
            for (const auto& ev : el.events) {
                if (!ev.provenance_id || ev.provenance_bucket != static_cast<uint8_t>(NoteProvenance::SourcePreserved)) continue;
                const auto original = sourceNoteSpans.find(ev.provenance_id);
                if (original == sourceNoteSpans.end()) continue;
                const auto type = ev.status & 0xf0u;
                if ((type == 0x90u && ev.d2 &&
                     (ev.tick != original->second.on_tick || ev.d1 != original->second.pitch || ev.d2 != original->second.vel)) ||
                    ((type == 0x80u || (type == 0x90u && !ev.d2)) && ev.tick != original->second.off_tick))
                    postMixAdapted.insert(ev.provenance_id);
            }
            for (auto& ev : el.events)
                if (postMixAdapted.count(ev.provenance_id))
                    ev.provenance_bucket = static_cast<uint8_t>(NoteProvenance::SourceAdapted);

            SectionRow cvRow = row;
            cvRow.marker = bucket.marker;
            if (elementRubatoBaked && barTicks > 0u) {
                cvRow.bars = activeLen / barTicks;
            }
            {
                ElementCvEntry cve{};
                cve.marker = bucket.marker;
                cve.source_section = sec.name;
                cve.bars = cvRow.bars;
                cve.meter_num = num;
                cve.meter_den = den;
                cve.cv_index = bucket.cv_index;
                if (sec.type == SectionType::Break) {
                    cve.target_key_chord = "N/A (Break)";
                    cve.chord_table_families = "No CV suffix";
                } else {
                    switch (bucket.cv_index) {
                        case 2:
                            cve.target_key_chord = "C Min";
                            cve.chord_table_families = "Min, Min6, Min7, Min7b5, Min(9), Min7(9), Min7(11), MinMaj7";
                            break;
                        case 3:
                            cve.target_key_chord = "C 7";
                            cve.chord_table_families = "7, 7sus4, 7b5, 7(9), 7(#11), 7(13), 7(b9), 7(b13), 7(#9), 7aug";
                            break;
                        case 4:
                            cve.target_key_chord = "C dim";
                            cve.chord_table_families = "Dim, Dim7";
                            break;
                        case 5:
                            cve.target_key_chord = "C sus4";
                            cve.chord_table_families = "Sus4, Sus2";
                            break;
                        case 6:
                            cve.target_key_chord = "C 5";
                            cve.chord_table_families = "1+5, 1+8 (Power / Alt)";
                            break;
                        default:
                            cve.target_key_chord = "C Maj";
                            cve.chord_table_families = "Maj, Maj6, Maj7, Maj7#11, Maj(9), Maj7(9), Maj6(9), Aug";
                            break;
                    }
                }
                rep.element_cv_entries.push_back(std::move(cve));
            }
            rep.sections.push_back(std::move(cvRow));
            r.style.elements.push_back(std::move(el));
        }
        // Account any prepared tracks (BOTH drum and melodic) dropped by CV shadowing
        // (never appeared in any CV bucket) so source_note_count conservation holds 100% (P0-1)!
        for (size_t pIdx = 0; pIdx < prepared.size(); ++pIdx) {
            if (!preparedCountedInLedger[pIdx]) {
                const auto& pt = prepared[pIdx];
                const uint64_t shadowedNotes =
                    pt.notes_preserved_pre_stage4 + pt.notes_adapted_pre_stage4 + pt.notes_merged_pre_stage4;
                if (shadowedNotes > 0) {
                    rep.fidelity_ledger.addSuppressedEvents(shadowedNotes, "cv_shadowed_track", true);
                    secFidelity.notes_suppressed += shadowedNotes;
                }
            }
        }
        secFidelity.output_notes = 0;
        secFidelity.notes_preserved = 0;
        secFidelity.notes_adapted = 0;
        secFidelity.notes_merged = 0;
        secFidelity.notes_synthesized = 0;
        std::set<uint64_t> sectionSurvivors;
        for (size_t i = firstSectionElement; i < r.style.elements.size(); ++i) {
            for (const auto& ev : r.style.elements[i].events) {
                if ((ev.status & 0xf0u) != 0x90u || !ev.d2) continue;
                ++secFidelity.output_notes;
                if (ev.provenance_id) sectionSurvivors.insert(ev.provenance_id);
                switch (static_cast<NoteProvenance>(ev.provenance_bucket)) {
                    case NoteProvenance::SourcePreserved: ++secFidelity.notes_preserved; break;
                    case NoteProvenance::SourceAdapted: ++secFidelity.notes_adapted; break;
                    case NoteProvenance::SourceMerged: ++secFidelity.notes_merged; break;
                    default: ++secFidelity.notes_synthesized; break;
                }
            }
        }
        secFidelity.notes_suppressed = 0;
        for (const auto& track : sec.tracks)
            for (const auto& event : track.events) {
                const auto id = sourceNoteIds.find(&event);
                if (id != sourceNoteIds.end() && !sectionSurvivors.count(id->second))
                    ++secFidelity.notes_suppressed;
            }
        rep.fidelity_ledger.sections.push_back(std::move(secFidelity));
    }
    rep.intro_ending_audit_populated = true;

    for (auto& [kch, adv] : adviceByKch) {
        if (const auto mwit = mergedWarningByKch.find(kch); mwit != mergedWarningByKch.end()) {
            adv.merged_warning = mwit->second;
        }
        rep.track_edit_advice.push_back(adv);
    }

    {
        std::set<std::pair<std::string, uint8_t>> seenElOverrides;
        for (const auto& [marker, elAdv] : rawElementAdvice) {
            const auto baseIt = adviceByKch.find(elAdv.korg_ch);
            if (baseIt == adviceByKch.end()) continue;
            const auto& base = baseIt->second;
            const bool differs =
                elAdv.pa5x_ntt_type != base.pa5x_ntt_type ||
                elAdv.pa5x_ntt_table != base.pa5x_ntt_table ||
                elAdv.bass_inversion != base.bass_inversion ||
                elAdv.wrap_around != base.wrap_around ||
                elAdv.key_range_low != base.key_range_low ||
                elAdv.key_range_high != base.key_range_high ||
                elAdv.retrigger_mode != base.retrigger_mode;
            if (differs && seenElOverrides.insert({marker, elAdv.korg_ch}).second) {
                rep.element_track_edit_advice.emplace_back(marker, elAdv);
            }
        }
    }

    rep.resolved_sounds = effectiveSounds;
    rep.resolved_element_sounds = effectiveElementSounds;
    rep.sound_match_stats.element_voice_switches = static_cast<uint32_t>(emittedElementSwitches.size());

    for (auto& [ch, row] : rows) {
        auto s = row.korg_ch == 0xFF ? opt.sounds.end() : opt.sounds.find(row.korg_ch);
        if (row.korg_ch == 0xFF) {
            row.target = "not exported";
            row.match_status = "NOT_EXPORTED";
        } else {
            const quality::TrackSoundMatch* mPtr = nullptr;
            if (const auto mit = matchBySrcCh.find(ch); mit != matchBySrcCh.end()) {
                mPtr = &mit->second;
            } else if (const auto kit = matchByKorgCh.find(row.korg_ch); kit != matchByKorgCh.end()) {
                mPtr = &kit->second;
            }
            if (mPtr) {
                row.sourceFamilyHint = quality::sourceFamilyForHint(mPtr->profile);
            } else if (opt.capture_soundmap_dump && !opt.enable_sound_matching) {
                const auto match = std::find_if(stage5StyleMatch.tracks.begin(), stage5StyleMatch.tracks.end(),
                    [ch](const auto& track) { return track.profile.src_ch == ch; });
                if (match != stage5StyleMatch.tracks.end()) {
                    row.sourceFamilyHint = quality::sourceFamilyForHint(match->profile);
                }
            }

            ++rep.sound_match_stats.tracks_evaluated;
            if (s != opt.sounds.end()) {
                row.target = "MSB " + std::to_string(s->second.msb) + " LSB " + std::to_string(s->second.lsb) +
                             " PC " + std::to_string(s->second.pc) + " (user map)";
                row.match_status = "USER_OVERRIDE";
                row.match_score = 100;
                row.target_sound_name = "User Sound Map";
                row.target_msb = s->second.msb;
                row.target_lsb = s->second.lsb;
                row.target_pc = s->second.pc;
                row.target_epistemic_tag = "USER_EXPLICIT";
                ++rep.sound_match_stats.user_overrides;
            } else if (opt.enable_sound_matching) {
                if (mPtr && row.family == "Unidentified" &&
                    mPtr->profile.inferred.family != quality::TimbreFamily::Unknown &&
                    mPtr->profile.confidence >= 40u) {
                    row.family = quality::timbreFamilyName(mPtr->profile.inferred.family);
                }

                if (mPtr && mPtr->selected.has_value()) {
                    const SoundRef& sel = *mPtr->selected;
                    const bool isDrumKch = (row.korg_ch == kDrumCh || row.korg_ch == kPercCh);
                    const bool isGm2Fallback = (mPtr->selected_epistemic_tag == quality::kEpistemicGm2FamilyFallback);
                    const bool familyOk = isGm2Fallback
                                              ? (isDrumKch ? (sel.msb == 120u) : (sel.msb == 121u))
                                              : isTargetSoundFamilyCompatible(sel, mPtr->profile, isDrumKch);
                    if (!familyOk) ++rep.sound_match_stats.cross_family_contaminations;
                    if (!isGm2Fallback && mPtr->profile.confidence < 40u) ++rep.sound_match_stats.low_confidence_auto_selects;

                    std::string candName;
                    uint8_t candScore = 0;
                    quality::MatchClass candMatchClass = mPtr->selected_match_class;
                    std::string originLabel = isGm2Fallback
                                                  ? "gm2-fallback"
                                                  : ((mPtr->selected_origin == quality::MatchOrigin::TargetKstUserSound)
                                                         ? "target-kst"
                                                         : "auto-factory");
                    for (const auto& c : mPtr->top_candidates) {
                        if (c.origin == mPtr->selected_origin &&
                            c.ref.msb == sel.msb && c.ref.lsb == sel.lsb && c.ref.pc == sel.pc) {
                            candName = c.display_name;
                            candScore = c.score;
                            candMatchClass = c.match_class;
                            if (c.target_slot.has_value()) {
                                originLabel += " " + c.target_slot->shortLabel();
                            }
                            break;
                        }
                    }

                    const std::string statusStr = isGm2Fallback
                                                      ? std::string(quality::kEpistemicGm2FamilyFallback)
                                                      : std::string(quality::matchClassStatusString(candMatchClass));
                    row.target = "MSB " + std::to_string(sel.msb) + " LSB " + std::to_string(sel.lsb) +
                                 " PC " + std::to_string(sel.pc) + " (" +
                                 (candName.empty() ? std::string("Pa5X Sound") : candName) + ", " +
                                 originLabel + ", score=" + std::to_string(candScore) + ", " +
                                 statusStr + ", " +
                                 mPtr->selected_epistemic_tag + ")";
                    row.match_class = candMatchClass;
                    row.match_status = statusStr;
                    row.match_score = candScore;
                    row.target_sound_name = candName.empty() ? std::string("Pa5X Sound") : candName;
                    row.target_msb = sel.msb;
                    row.target_lsb = sel.lsb;
                    row.target_pc = sel.pc;
                    row.target_epistemic_tag = mPtr->selected_epistemic_tag;
                    row.family_conflict = mPtr->profile.evidence.signal_conflict;

                    if (candMatchClass == quality::MatchClass::ExactCatalog) {
                        ++rep.sound_match_stats.exact_matches;
                    } else {
                        ++rep.sound_match_stats.approx_matches;
                    }
                    if (mPtr->selected_origin == quality::MatchOrigin::TargetKstUserSound) {
                        ++rep.sound_match_stats.target_kst_matches;
                    } else {
                        ++rep.sound_match_stats.factory_matches;
                    }
                } else {
                    row.target = "UNRESOLVED";
                    ++rep.sound_match_stats.unresolved;
                    if (mPtr && mPtr->profile.evidence.is_fx_only_track) {
                        row.match_class = quality::MatchClass::UnsupportedArticulation;
                        row.match_status = "UNSUPPORTED_ARTICULATION";
                        ++rep.sound_match_stats.unsupported;
                        addUniqueDiag(rep.quality_diagnostics, "STYLE_QUAL_MEGAVOICE_FX_TRACK_SUPPRESSED");
                    } else if (mPtr && mPtr->profile.evidence.signal_conflict) {
                        row.match_class = quality::MatchClass::UnknownUnverified;
                        row.match_status = "UNKNOWN_UNVERIFIED";
                        row.family_conflict = true;
                        ++rep.sound_match_stats.low_confidence_fallbacks;
                        addUniqueDiag(rep.quality_diagnostics, "STYLE_QUAL_VOICE_SIGNAL_CONFLICT");
                    } else if (row.pc >= 120 && row.pc <= 127 && (row.msb <= 0)) {
                        row.match_class = quality::MatchClass::UnsupportedArticulation;
                        row.match_status = "UNSUPPORTED";
                        ++rep.sound_match_stats.unsupported;
                        addUniqueDiag(rep.quality_diagnostics, "STYLE_QUAL_SOUND_UNSUPPORTED_SFX");
                    } else {
                        row.match_class = quality::MatchClass::UnknownUnverified;
                        row.match_status = "UNRESOLVED_LOW_CONFIDENCE";
                        ++rep.sound_match_stats.low_confidence_fallbacks;
                        addUniqueDiag(rep.quality_diagnostics, "STYLE_QUAL_SOUND_UNRESOLVED_LOW_CONFIDENCE");
                    }
                }
            } else {
                row.target = "UNRESOLVED";
                row.match_class = quality::MatchClass::UnknownUnverified;
                row.match_status = "UNRESOLVED_LOW_CONFIDENCE";
                ++rep.sound_match_stats.unresolved;
            }

            // Record calibrated voice remap provenance into fidelity_ledger.
            quality::VoiceRemapRecord vrec{};
            vrec.src_ch = row.src_ch;
            vrec.korg_ch = row.korg_ch;
            vrec.track_name = row.name;
            vrec.src_msb = row.msb;
            vrec.src_lsb = row.lsb;
            vrec.src_pc = row.pc;
            vrec.target_msb = row.target_msb;
            vrec.target_lsb = row.target_lsb;
            vrec.target_pc = row.target_pc;
            vrec.target_name = row.target_sound_name;
            vrec.match_class = (row.match_status == "USER_OVERRIDE")
                                   ? quality::MatchClass::UserVerifiedOverride
                                   : row.match_class;
            vrec.status = row.match_status;
            vrec.confidence = row.match_score;
            vrec.family_conflict = row.family_conflict;
            vrec.family = row.family;
            rep.fidelity_ledger.voice_remaps.push_back(std::move(vrec));
        }

        const bool drumTrack = row.korg_ch == kDrumCh || row.korg_ch == kPercCh;
        const bool plucked = (row.family.find("Guitar") != std::string::npos) ||
                             (row.family.find("Bass") != std::string::npos) ||
                             (row.family == "Unidentified");
        int zones = 0;
        for (uint8_t z = row.velocity_zones; z; z &= z - 1) ++zones;
        std::string why;
        auto add = [&](const std::string& x) { why += (why.empty() ? "" : "; ") + x; };
        if (!drumTrack && row.chord_range_dropped)
            add(std::to_string(row.chord_range_dropped) + " notes in C-1..B-1 (dropped)");
        if (!drumTrack && plucked && row.high_notes)
            add(std::to_string(row.high_notes) + " notes at C7 or above (" + row.family + " part)");
        row.megavoice = !why.empty();
        if (row.megavoice && zones >= 3) add("velocities span " + std::to_string(zones) + " MegaVoice zones");
        row.megavoice_why = why;
        rep.tracks.push_back(row);
    }
    for (const auto& [kch, s] : opt.sounds)
        if (std::none_of(rep.tracks.begin(), rep.tracks.end(), [&](const TrackRow& t) { return t.korg_ch == kch; }))
            rep.warnings.push_back(std::string("sound map sets Korg ") + korgTrackName(kch) +
                                   " but no Genos part plays it (bank/PC still written)");
    if (opt.capture_soundmap_dump) {
        const std::string dumpName = opt.soundmap_style_name.empty() ? style.name : opt.soundmap_style_name;
        rep.soundmap_dump = quality::formatSoundMapTemplateWithRecommendations(
            rep, stage5StyleMatch, dumpName, stage5MatchOpt);
    }
    if (opt.capture_style_edit_sheet) {
        std::map<uint8_t, uint8_t> kchToSrcCh;
        for (const auto& tr : rep.tracks) {
            if (tr.korg_ch != 0xFF) kchToSrcCh.try_emplace(tr.korg_ch, tr.src_ch);
        }
        std::vector<quality::StyleEditSheetTrackView> sheetTracks;
        sheetTracks.reserve(rep.track_edit_advice.size());
        for (const auto& adv : rep.track_edit_advice) {
            quality::StyleEditSheetTrackView tv{};
            tv.korg_ch = adv.korg_ch;
            tv.track_name = korgTrackName(adv.korg_ch);
            tv.pa5x_ntt_type = adv.pa5x_ntt_type;
            tv.pa5x_ntt_table = adv.pa5x_ntt_table;
            tv.bass_inversion = adv.bass_inversion;
            tv.wrap_around = adv.wrap_around;
            tv.key_range_low = adv.key_range_low;
            tv.key_range_high = adv.key_range_high;
            tv.retrigger_mode = adv.retrigger_mode;
            tv.octave_shift_applied = adv.octave_shift_applied;
            tv.guitar_mode_candidate = (adv.pa5x_ntt_type == "Guitar Mode");
            tv.merged_warning = adv.merged_warning;
            if (const auto zit = zoneAdvisoryByKch.find(adv.korg_ch); zit != zoneAdvisoryByKch.end()) {
                tv.zone_advisory = zit->second;
            }
            if (const auto sit = kchToSrcCh.find(adv.korg_ch); sit != kchToSrcCh.end()) {
                if (const auto xgit = style.xg_sysex.parts.find(sit->second);
                    xgit != style.xg_sysex.parts.end()) {
                    tv.eq_low_gain_db = xgit->second.eq_low_gain_db;
                    tv.eq_mid_gain_db = xgit->second.eq_mid_gain_db;
                    tv.eq_high_gain_db = xgit->second.eq_high_gain_db;
                }
            }
            sheetTracks.push_back(std::move(tv));
        }

        std::vector<quality::StyleEditSheetCvEntry> sheetCvs;
        sheetCvs.reserve(rep.element_cv_entries.size());
        for (const auto& c : rep.element_cv_entries) {
            sheetCvs.push_back({c.marker, c.source_section, c.bars, c.meter_num, c.meter_den,
                                c.cv_index, c.target_key_chord, c.chord_table_families});
        }

        std::vector<quality::StyleEditSheetElementNttOverride> sheetElOverrides;
        sheetElOverrides.reserve(rep.element_track_edit_advice.size());
        for (const auto& [marker, eadv] : rep.element_track_edit_advice) {
            sheetElOverrides.push_back({marker, eadv.korg_ch, korgTrackName(eadv.korg_ch),
                                        eadv.pa5x_ntt_type, eadv.pa5x_ntt_table, eadv.bass_inversion,
                                        eadv.wrap_around, eadv.key_range_low, eadv.key_range_high,
                                        eadv.retrigger_mode});
        }

        std::vector<quality::StyleEditSheetSoundView> sheetSounds;
        for (const auto& tr : rep.tracks) {
            if (tr.korg_ch == 0xFF) continue;
            quality::StyleEditSheetSoundView sv{};
            sv.korg_ch = tr.korg_ch;
            sv.track_name = korgTrackName(tr.korg_ch);
            sv.inferred_family = tr.family;
            if (const auto uit = opt.sounds.find(tr.korg_ch); uit != opt.sounds.end()) {
                sv.selected_name = "User Sound Map";
                sv.msb = uit->second.msb;
                sv.lsb = uit->second.lsb;
                sv.pc = uit->second.pc;
                sv.score = 100;
                sv.origin = "UserSoundMap";
                sv.epistemic_tag = "USER_EXPLICIT";
            } else if (const auto mit = matchBySrcCh.find(tr.src_ch);
                       mit != matchBySrcCh.end() && mit->second.selected.has_value()) {
                const auto& m = mit->second;
                sv.msb = m.selected->msb;
                sv.lsb = m.selected->lsb;
                sv.pc = m.selected->pc;
                sv.origin = (m.selected_origin == quality::MatchOrigin::TargetKstUserSound)
                                ? "TargetKstUserSound"
                                : "Pa5xFactoryCatalog";
                sv.epistemic_tag = m.selected_epistemic_tag;
                for (const auto& c : m.top_candidates) {
                    if (c.origin == m.selected_origin &&
                        c.ref.msb == m.selected->msb && c.ref.lsb == m.selected->lsb && c.ref.pc == m.selected->pc) {
                        sv.selected_name = c.display_name;
                        sv.score = c.score;
                        break;
                    }
                }
            }
            sheetSounds.push_back(std::move(sv));
        }
        const std::string sheetName = opt.soundmap_style_name.empty() ? style.name : opt.soundmap_style_name;
        const uint32_t bpm = r.style.mpqn ? ((60'000'000u + r.style.mpqn / 2) / r.style.mpqn) : 0u;
        quality::StyleEditSheetExtras sheetExtras;
        for (const auto& sv : sheetSounds)
            if (sv.selected_name.empty() || sv.msb < 0)
                sheetExtras.unresolved_voice_lines.push_back("Korg ch " + std::to_string(int(sv.korg_ch) + 1) + " " + sv.track_name);
        for (const auto& c : rep.allocation_compromises)
            sheetExtras.compromise_lines.push_back(
                "src ch " + std::to_string(c.src_ch + 1) + " " + c.track_name + " (" + std::to_string(c.dropped_notes) + " notes), " +
                (c.blocking_reason.empty() ? c.reason : c.blocking_reason) + ". " + c.manual_style_edit_note);
        rep.style_edit_sheet_md = quality::formatPa5xStyleEditSheetMd(
            sheetTracks, toXgSysExSummary(style.xg_sysex), sheetSounds, sheetName,
            sheetCvs, sheetElOverrides, r.style.ppqn, bpm, &sheetExtras);
    }

    if (r.style.elements.empty()) { r.error = "no section maps to a Korg style element"; return r; }
    // Phase 7 (P7-M6): section-aware controller state for sequential AND random-access playback (all modes).
    // Skipped when the caller explicitly disabled loop/mix normalization (e.g. --mix-normalize off) unless MODE_0_REFERENCE.
    if (opt.enable_mix_normalization || opt.reference_mode || opt.faithful_semantics) {
        const auto cs = quality::normalizeSectionControllerState(r.style, &controllerOwnerHints);
        if (cs.owner_conflicts) addUniqueDiag(rep.quality_diagnostics, "STYLE_QUAL_CONTROLLER_OWNER_CONFLICT");
        if (cs.owner_levels_applied) addUniqueDiag(rep.quality_diagnostics, "STYLE_QUAL_CONTROLLER_OWNER_LEVELS");
        if (rep.fidelity_ledger.raw_source_same_tick_cc_after_noteon_notes) {
            // Informational (ledger.raw_source_diagnostics): not an event-conserving adaptation count.
            addUniqueDiag(rep.quality_diagnostics, "STYLE_QUAL_SAME_TICK_CONTROLLER_BEFORE_NOTEON");
        }
        rep.section_entry_cc_inits = cs.synthesizedEvents();
        rep.same_tick_cc_conflicts_resolved += cs.same_tick_events_removed;
        auto& led = rep.fidelity_ledger;
        led.addSynthesizedEvents(cs.synthesizedEvents(), "section_entry_cc_init", false);
        led.reclassifySourceEventsToSuppressed(cs.removed_source_events, "same_tick_cc_dedup", false);
        led.newly_synthesized -= std::min<uint64_t>(led.newly_synthesized, cs.removed_synthesized_events);
    }
    // Phase 7 (P0-1): Independently scan emitted NoteOns in r.style.elements so
    // validateSourceRoundTrip() verifies actual SMF output parity (non-tautological!).
    // Keep event accounting independent while replacing aggregate note estimates
    // with the note-level provenance carried through the mapping pipeline.
    auto& ledger = rep.fidelity_ledger;
    ledger.preserved_unchanged -= ledger.notes_preserved;
    ledger.mandatory_target_adapted -= ledger.notes_adapted;
    ledger.merged_track -= ledger.notes_merged;
    ledger.suppressed_or_dropped -= ledger.notes_suppressed;
    ledger.newly_synthesized -= ledger.notes_synthesized;
    ledger.notes_preserved = ledger.notes_adapted = ledger.notes_merged = 0;
    ledger.notes_synthesized = 0;
    for (const auto& sf : ledger.sections) {
        ledger.notes_preserved += sf.notes_preserved;
        ledger.notes_adapted += sf.notes_adapted;
        ledger.notes_merged += sf.notes_merged;
        ledger.notes_synthesized += sf.notes_synthesized;
    }
    const auto surviving = ledger.notes_preserved + ledger.notes_adapted + ledger.notes_merged;
    std::set<uint64_t> survivingIds;
    for (const auto& el : r.style.elements)
        for (const auto& ev : el.events)
            if ((ev.status & 0xf0u) == 0x90u && ev.d2 && ev.provenance_id)
                survivingIds.insert(ev.provenance_id);
    ledger.notes_suppressed = 0;
    for (const auto& [source, id] : sourceNoteIds) {
        (void)source;
        if (!survivingIds.count(id)) ++ledger.notes_suppressed;
    }
    ledger.preserved_unchanged += ledger.notes_preserved;
    ledger.mandatory_target_adapted += ledger.notes_adapted;
    ledger.merged_track += ledger.notes_merged;
    ledger.suppressed_or_dropped += ledger.notes_suppressed;
    ledger.newly_synthesized += ledger.notes_synthesized;
    ledger.output_note_count = surviving + ledger.notes_synthesized;
    uint64_t reasoned = 0;
    for (const auto& [reason, count] : ledger.suppression_reasons) {
        if (!reason.empty() && reason != "unspecified_suppression") reasoned += count;
    }
    if (ledger.suppressed_or_dropped > reasoned)
        ledger.suppression_reasons["mapping_note_provenance"] += ledger.suppressed_or_dropped - reasoned;
    rep.fidelity_ledger.setActualOutputNotes(quality::countKorgStyleNoteOns(r.style));
    r.ok = true;
    return r;
}

std::string formatReport(const Report& r, const Style& s) {
    std::string o;
    auto line = [&](const std::string& x) { o += x; o += '\n'; };
    line("PPQN " + std::to_string(s.ppqn) + ", tempo " +
         (s.mpqn ? std::to_string((60'000'000u + s.mpqn / 2) / s.mpqn) + " BPM (" + std::to_string(s.mpqn) + " us/q)"
                 : std::string("none")));
    line("");
    line("Section map (Genos -> Korg marker):");
    for (const auto& x : r.sections)
        line("  " + x.source + " (" + std::to_string(x.bars) + " bars) -> " +
             (x.marker.empty() ? "NOT EXPORTED: " + x.note : x.marker));
    line("");
    line("Tracks: Genos ch | name | NTR/NTT | Yamaha voice MSB/LSB/PC | family -> Korg track | Pa5X sound");
    for (const auto& t : r.tracks)
        line("  " + std::to_string(t.src_ch + 1) + " | " + t.name + " | " + std::to_string(t.ntr) + "/" +
             std::to_string(t.ntt) + " | " + std::to_string(t.msb) + "/" + std::to_string(t.lsb) + "/" +
             std::to_string(t.pc) + " | " + t.family + " -> " + korgTrackName(t.korg_ch) + " | " + t.target);
    line("");
    if (!r.element_sounds.empty()) {
        bool anyAuto = false;
        bool anyUser = false;
        for (const auto& e : r.element_sounds) {
            if (e.find("auto match)") != std::string::npos) anyAuto = true;
            else anyUser = true;
        }
        const char* originDesc = (anyAuto && anyUser) ? "user map / auto match"
                               : anyAuto              ? "auto match"
                                                      : "user map";
        line(std::string("Element-specific Pa5X sounds (") + originDesc + ", in that element only):");
        for (const auto& e : r.element_sounds) line("  " + e);
        line("");
    }
    line("MegaVoice / articulation candidates (Yamaha articulations do not carry over; confirm by ear):");
    bool anyMega = false;
    for (const auto& t : r.tracks)
        if (t.megavoice) { anyMega = true; line("  Genos ch " + std::to_string(t.src_ch + 1) + " '" + t.name + "': " + t.megavoice_why); }
    if (!anyMega) line("  none");
    line("");
    line("Confirm on Pa5X (sound choice by ear; unresolved = no sound assigned):");
    for (const auto& t : r.tracks)
        if (t.korg_ch != 0xFF)
            line("  " + std::string(korgTrackName(t.korg_ch)) + " <- Genos ch " + std::to_string(t.src_ch + 1) + " '" +
                 t.name + "' (" + t.family + "): " + t.target);
    line("");
    line("Dropped events:");
    if (r.dropped.empty()) line("  none");
    for (const auto& [why, n] : r.dropped) line("  " + std::to_string(n) + "  " + why);
    uint32_t nonGm = 0;
    std::string notes;
    for (const auto& [n, c] : r.non_gm_drum_notes) { nonGm += c; notes += " " + std::to_string(n); }
    line("Drum/percussion notes outside GM 35..81 (kept; Pa5X kit sound unverified): " +
         std::to_string(nonGm) + (notes.empty() ? "" : " (notes" + notes + ")"));
    line("");
    line("Quality pipeline (Stages 1-6; offline software-verified only, hardwareVerified=false):");
    line("  CV splits created: " + std::to_string(r.cv_splits_created) +
         ", shadowed tracks dropped: " + std::to_string(r.shadowed_tracks_dropped));
    line("  MegaVoice/S.Art: " + std::to_string(r.megavoice_tracks_sanitized) + " section-tracks sanitized, " +
         std::to_string(r.megavoice_fx_notes_stripped) + " FX/noise notes stripped, " +
         std::to_string(r.megavoice_vel_reshaped) + " velocities reshaped");
    line("  Drum remap: exact=" + std::to_string(r.drum_notes_remapped_exact) +
         ", approx=" + std::to_string(r.drum_notes_remapped_approx) +
         ", unsupported=" + std::to_string(r.drum_notes_unsupported) +
         ", Rhythm1/2 swapped=" + (r.rhythm_tracks_swapped ? "yes" : "no"));
    line("  Source-chord normalization: " + std::to_string(r.tracks_source_chord_normalized) +
         " track patterns normalized, " + std::to_string(r.register_violations_fixed) +
         " register/LIL violations fixed");
    line("  Sound matching (Stage 5, L3=" + r.sound_match_stats.l3_status + "): evaluated=" +
         std::to_string(r.sound_match_stats.tracks_evaluated) +
         ", user=" + std::to_string(r.sound_match_stats.user_overrides) +
         ", exact=" + std::to_string(r.sound_match_stats.exact_matches) +
         ", approx=" + std::to_string(r.sound_match_stats.approx_matches) +
         ", target_kst=" + std::to_string(r.sound_match_stats.target_kst_matches) +
         ", factory=" + std::to_string(r.sound_match_stats.factory_matches) +
         ", elem_switches=" + std::to_string(r.sound_match_stats.element_voice_switches) +
         ", low_conf_fallback=" + std::to_string(r.sound_match_stats.low_confidence_fallbacks) +
         ", unresolved=" + std::to_string(r.sound_match_stats.unresolved) +
         ", unsupported=" + std::to_string(r.sound_match_stats.unsupported));
    line("  Groove & timing (Stage 6a): overlaps_fixed=" + std::to_string(r.same_pitch_overlaps_fixed) +
         ", zero_len_fixed=" + std::to_string(r.zero_length_notes_fixed) +
         ", anticipations_preserved=" + std::to_string(r.anticipations_preserved));
    line("  Mix, loop-boundary & XG SysEx (Stage 6b): proprietary_ccs_stripped=" +
         std::to_string(r.proprietary_ccs_stripped) +
         ", sustain_resets=" + std::to_string(r.sustain_resets_added) +
         ", pitchbend_resets=" + std::to_string(r.pitchbend_resets_added) +
         ", cc11_fade_resets=" + std::to_string(r.expression_resets_added) +
         ", gain_adjusted=" + std::to_string(r.tracks_gain_adjusted) +
         ", xg_params_translated=" + std::to_string(r.xg_sysex_params_translated) +
         ", xg_sysex(seen=" + std::to_string(r.xg_sysex_seen) +
         ", recognized=" + std::to_string(r.xg_sysex_recognized) +
         ", malformed=" + std::to_string(r.xg_sysex_malformed) + ")");
    line("  Track allocation & fidelity (Phase 7): reallocated_free_slot=" +
         std::to_string(r.tracks_reallocated_free_slot) +
         ", section_multiplexed=" + std::to_string(r.tracks_section_multiplexed) +
         ", incompatible_merges_prevented=" + std::to_string(r.incompatible_merges_prevented) +
         ", fx_tracks_suppressed=" + std::to_string(r.dedicated_fx_tracks_suppressed) +
         ", compromises=" + std::to_string(r.allocation_compromises.size()) +
         ", same_tick_cc_fixed=" + std::to_string(r.same_tick_cc_conflicts_resolved) +
         ", cc11_boundary_inits=" + std::to_string(r.section_boundary_cc11_inits) +
         ", section_entry_cc_inits=" + std::to_string(r.section_entry_cc_inits) +
         ", ledger_roundtrip=" + (quality::validateSourceRoundTrip(r.fidelity_ledger).conservation_ok ? "PASS" : "FAIL"));
    for (const auto& c : r.allocation_compromises) {
        // P7.1-M5: every compromise names why no partner was accepted and what to do by hand (decision required).
        line("  Allocation compromise: src ch " + std::to_string(c.src_ch + 1) + " (" + c.track_name + "), notes not exported=" +
             std::to_string(c.dropped_notes) + ", blocking_reason=" + (c.blocking_reason.empty() ? "n/a" : c.blocking_reason) +
             ", review_decision_required=" + (c.review_decision_required ? "true" : "false"));
        if (!c.blocking_detail.empty()) line("    " + c.blocking_detail);
        if (!c.manual_style_edit_note.empty()) line("    Manual Pa5X Style Edit: " + c.manual_style_edit_note);
    }
    if (!r.track_edit_advice.empty()) {
        line("Pa5X Style Edit advice (per Korg track):");
        for (const auto& a : r.track_edit_advice) {
            line("  " + std::string(korgTrackName(a.korg_ch)) + ": NTT=" + a.pa5x_ntt_type + "/" +
                 a.pa5x_ntt_table + ", Wrap=" + std::to_string(a.wrap_around) +
                 ", KeyRange=" + std::to_string(a.key_range_low) + ".." + std::to_string(a.key_range_high) +
                 ", Retrigger=" + a.retrigger_mode);
        }
    }
    line("");
    line("Warnings:");
    if (r.warnings.empty()) line("  none");
    for (const auto& w : r.warnings) line("  " + w);
    return o;
}

} // namespace ai_arranger::exporters::korg
