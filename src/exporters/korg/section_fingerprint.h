#ifndef AI_ARRANGER_EXPORTERS_KORG_SECTION_FINGERPRINT_H
#define AI_ARRANGER_EXPORTERS_KORG_SECTION_FINGERPRINT_H

// P7-M5: musical fingerprints per section (note density, rhythmic onset histogram, active track mask,
// register span, dynamic energy, pitch-class content) for the PARSED SOURCE and for the converted Korg
// style, and an anti-collapse comparison: distinct source sections must stay distinct after conversion.
// Channel-agnostic features on purpose (the allocator may move/merge tracks), so a legitimate re-allocation
// is not reported as collapse. Deterministic, offline, header-only.

#include "engine/uasf/types.h"
#include "exporters/korg/cv_splitter.h"
#include "exporters/korg/korg_style_smf.h"
#include "exporters/korg/source_chord_normalizer.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <vector>

namespace ai_arranger::exporters::korg::quality {

struct SectionFingerprint {
    std::string base;                       // "i1","v2","f3","e1","br"
    std::string marker;                     // converted marker used (cv1) or source section name
    uint32_t note_count = 0;
    double notes_per_bar = 0.0;
    std::array<double, 16> onset_all{};     // normalized onset histogram over one bar (16 slots)
    std::array<double, 16> onset_low{};     // same, notes below C3 (48): bass/foundation pulse
    std::array<double, 12> pitch_class{};   // normalized
    uint16_t channel_mask = 0;              // channels 8..15 -> bits 0..7 (Korg), source: dest or own channel
    uint8_t pitch_lo = 127, pitch_hi = 0;
    double mean_velocity = 0.0;
    // P7.1-M1: condition this fingerprint was measured under (0 = unconditioned / all tracks) and what the
    // conditioning kept or set aside, so nothing is silently discarded from a baseline.
    uint8_t cv_index = 0;
    uint32_t tracks_total = 0;            // source tracks carrying notes in the section
    uint32_t tracks_selected = 0;         // active under this CV's chord family
    uint32_t tracks_excluded_by_mask = 0; // set aside because their chord mask excludes this CV's family
    uint32_t tracks_excluded_by_conflict = 0; // set aside because a mutually exclusive active track already occupies dest_ch
    uint32_t tracks_mask_absent = 0;      // no CASM metadata: mask unknown, treated as all-chords (explicit)
    uint32_t channel_mask_conflicts = 0;  // destination channels holding chord-disjoint alternatives (kept apart)
    // Additive common-reference explanatory counters (populated by fingerprintSourceCommonReference).
    uint32_t tracks_common_ref_normalized = 0; // selected source tracks normalized to the CV reference chord
    uint32_t notes_common_ref_transposed = 0;  // selected source notes shifted/snapped to the CV reference chord
};

inline std::string fingerprintBaseOfMarker(const std::string& m) {
    return m == "br" ? std::string("br") : (m.size() >= 2 ? m.substr(0, 2) : m);
}

inline std::string fingerprintBaseOfSection(uasf::SectionType t) {
    using ST = uasf::SectionType;
    switch (t) {
        case ST::Intro1: return "i1"; case ST::Intro2: return "i2"; case ST::Intro3: return "i3";
        case ST::Main1: return "v1";  case ST::Main2: return "v2";  case ST::Main3: return "v3"; case ST::Main4: return "v4";
        case ST::Fill1: return "f1";  case ST::Fill2: return "f2";  case ST::Fill3: return "f3"; case ST::Fill4: return "f4";
        case ST::Ending1: return "e1"; case ST::Ending2: return "e2"; case ST::Ending3: return "e3";
        case ST::Break: return "br";
    }
    return "";
}

namespace fingerprint_detail {
struct Acc {
    SectionFingerprint f;
    uint64_t vel_sum = 0;
    void note(uint64_t tickInBar, uint64_t barTicks, uint8_t pitch, uint8_t vel, int ch) {
        ++f.note_count;
        const size_t slot = barTicks ? static_cast<size_t>((tickInBar % barTicks) * 16u / barTicks) : 0u;
        f.onset_all[std::min<size_t>(slot, 15)] += 1.0;
        if (pitch < 48) f.onset_low[std::min<size_t>(slot, 15)] += 1.0;
        f.pitch_class[pitch % 12] += 1.0;
        if (ch >= 8 && ch <= 15) f.channel_mask = static_cast<uint16_t>(f.channel_mask | (1u << (ch - 8)));
        f.pitch_lo = std::min(f.pitch_lo, pitch);
        f.pitch_hi = std::max(f.pitch_hi, pitch);
        vel_sum += vel;
    }
    SectionFingerprint finish(uint32_t bars) {
        auto norm = [](auto& a) {
            double s = 0;
            for (double v : a) s += v;
            if (s > 0) for (double& v : a) v /= s;
        };
        norm(f.onset_all); norm(f.onset_low); norm(f.pitch_class);
        f.notes_per_bar = bars ? double(f.note_count) / double(bars) : 0.0;
        f.mean_velocity = f.note_count ? double(vel_sum) / double(f.note_count) : 0.0;
        if (f.note_count == 0) { f.pitch_lo = 0; f.pitch_hi = 0; }
        return f;
    }
};
inline int popcount16(uint16_t v) { int c = 0; while (v) { c += v & 1u; v >>= 1u; } return c; }
inline double cosine(const double* a, const double* b, size_t n) {
    double dot = 0, na = 0, nb = 0;
    for (size_t i = 0; i < n; ++i) { dot += a[i] * b[i]; na += a[i] * a[i]; nb += b[i] * b[i]; }
    return (na > 0 && nb > 0) ? dot / std::sqrt(na * nb) : (na == nb ? 1.0 : 0.0);
}
inline bool isMelodicIntroOrEndingSection(uasf::SectionType t) noexcept {
    using ST = uasf::SectionType;
    return t == ST::Intro1 || t == ST::Intro2 || t == ST::Intro3 ||
           t == ST::Ending1 || t == ST::Ending2 || t == ST::Ending3;
}
inline uint8_t inferKorgChForCommonRef(const uasf::TrackDefinition& t, int ch) noexcept {
    if (t.is_drum || t.role == uasf::TrackRole::Drum) return kDrumCh;
    if (t.role == uasf::TrackRole::Percussion) return kPercCh;
    if (t.role == uasf::TrackRole::Bass || ch == 10) return kBassCh;
    if (ch == 9) return kDrumCh;
    if (ch == 8) {
        return (t.role == uasf::TrackRole::Chord || t.role == uasf::TrackRole::Pad ||
                t.role == uasf::TrackRole::Phrase1 || t.role == uasf::TrackRole::Phrase2)
                   ? kAcc1Ch
                   : kPercCh;
    }
    if (ch >= 11 && ch <= 15) return static_cast<uint8_t>(ch);
    return kAcc1Ch;
}
inline CasmTrackView casmViewFromUasfTrack(const uasf::TrackDefinition& t) noexcept {
    CasmTrackView c{};
    c.has_casm = t.articulation.has_casm_meta;
    c.ntr = t.articulation.ntr;
    c.ntt = t.articulation.ntt;
    c.ntt_bass = t.articulation.ntt_bass;
    c.source_chord_root = t.articulation.source_chord_root;
    c.source_chord_type = t.articulation.source_chord_type;
    c.chord_mute_mask = t.articulation.chord_mute_mask;
    c.note_mute_mask = t.articulation.note_mute_mask;
    c.high_key = t.articulation.high_key;
    c.note_low = t.articulation.note_low;
    c.note_high = t.articulation.note_high;
    c.rtr = t.articulation.rtr;
    return c;
}
// 1-to-1 NoteOn extraction preserving exact original uint64_t ticks while pairing NoteOffs for
// non-colliding chord-quality normalization. Never drops or splits any NoteOn (data2 > 0).
inline std::vector<NoteSpan> extractTrackSpansForCommonRef(const std::vector<uasf::MidiEvent>& events,
                                                           std::vector<uint64_t>& origTicksOut) {
    origTicksOut.clear();
    std::vector<const uasf::MidiEvent*> ordered;
    ordered.reserve(events.size());
    for (const auto& e : events) ordered.push_back(&e);
    std::stable_sort(ordered.begin(), ordered.end(), [](const uasf::MidiEvent* a, const uasf::MidiEvent* b) {
        return a->tick < b->tick;
    });

    std::vector<NoteSpan> spans;
    std::map<uint8_t, std::deque<size_t>> open;
    uint32_t maxTick32 = 0;
    for (const auto* e : ordered) {
        const uint32_t t32 = static_cast<uint32_t>(std::min<uint64_t>(e->tick, 0x0FFFFFFFu));
        if (t32 > maxTick32) maxTick32 = t32;
        const bool isOn = (e->type == uasf::MidiEventType::NoteOn && e->data2 > 0);
        const bool isOff = (e->type == uasf::MidiEventType::NoteOff) ||
                           (e->type == uasf::MidiEventType::NoteOn && e->data2 == 0);
        if (isOn) {
            open[e->data1].push_back(spans.size());
            NoteSpan ns{};
            ns.on_tick = t32;
            ns.off_tick = 0;
            ns.pitch = std::min<uint8_t>(e->data1, 127u);
            ns.vel = std::clamp<uint8_t>(e->data2, 1u, 127u);
            spans.push_back(ns);
            origTicksOut.push_back(e->tick);
        } else if (isOff) {
            auto it = open.find(e->data1);
            if (it != open.end() && !it->second.empty()) {
                const size_t idx = it->second.front();
                it->second.pop_front();
                spans[idx].off_tick = (t32 > spans[idx].on_tick) ? t32 : (spans[idx].on_tick + 1u);
            }
        }
    }
    const uint32_t fallbackEnd = maxTick32 + 1u;
    for (auto& ns : spans) {
        if (ns.off_tick <= ns.on_tick) {
            ns.off_tick = std::max<uint32_t>(fallbackEnd, ns.on_tick + 1u);
        }
    }
    return spans;
}

struct ConditionedTrackCandidate {
    size_t index = 0;
    int dest_ch = 0;
    uint8_t src_ch = 0;
    uint64_t chord_mask = 0;
    uint16_t note_mask = 0;
    uint32_t note_count = 0;
};

struct ConditionedTrackSelection {
    std::vector<size_t> selected_indices;
    uint32_t tracks_total = 0;
    uint32_t tracks_selected = 0;
    uint32_t tracks_excluded_by_mask = 0;
    uint32_t tracks_excluded_by_conflict = 0;
    uint32_t tracks_mask_absent = 0;
    uint32_t channel_mask_conflicts = 0;
};

// Selects source tracks active under (want, maxCv) with per-destination-channel CASM exclusivity,
// aligning 2-CV folding with Yamaha hardware chord-mute exclusivity and cv_splitter.h:500-541.
// Major/family-active tracks are placed first; non-Major/Minor 2-CV fold candidates only fold onto
// want when pairwise compatible (chord_mute_mask & note_mute_mask) with all tracks already active
// on the same destination channel.
inline ConditionedTrackSelection selectConditionedSourceTracks(const uasf::SectionDefinition& sec,
                                                               uint8_t want,
                                                               uint8_t maxCv) {
    ConditionedTrackSelection sel;
    std::map<int, std::vector<ConditionedTrackCandidate>> byDest;
    for (size_t i = 0; i < sec.tracks.size(); ++i) {
        const auto& t = sec.tracks[i];
        uint32_t noteCount = 0;
        for (const auto& e : t.events) {
            if (e.type == uasf::MidiEventType::NoteOn && e.data2 > 0) ++noteCount;
        }
        if (noteCount == 0) continue;
        ++sel.tracks_total;
        if (!t.articulation.has_casm_meta) ++sel.tracks_mask_absent;
        const int ch = t.articulation.dest_channel <= 15 ? t.articulation.dest_channel : t.midi_channel;
        const uint64_t cm = (t.articulation.has_casm_meta ? t.articulation.chord_mute_mask : kMaskAllChords) & kMaskAllChords;
        const uint16_t nm = static_cast<uint16_t>(
            (t.articulation.has_casm_meta ? t.articulation.note_mute_mask : kMaskAllNotes) & kMaskAllNotes);
        byDest[ch].push_back({i, ch, t.midi_channel, cm, nm, noteCount});
    }

    for (const auto& [ch, group] : byDest) {
        (void)ch;
        bool disjoint = false;
        for (size_t i = 0; i < group.size() && !disjoint; ++i) {
            for (size_t j = i + 1; j < group.size(); ++j) {
                if ((group[i].chord_mask & group[j].chord_mask) == 0) {
                    disjoint = true;
                    break;
                }
            }
        }
        if (disjoint) ++sel.channel_mask_conflicts;
    }

    if (want == 0) {
        sel.selected_indices.reserve(sel.tracks_total);
        for (const auto& [ch, group] : byDest) {
            (void)ch;
            for (const auto& c : group) sel.selected_indices.push_back(c.index);
        }
        std::sort(sel.selected_indices.begin(), sel.selected_indices.end());
        sel.tracks_selected = static_cast<uint32_t>(sel.selected_indices.size());
        return sel;
    }

    if ((maxCv == 0 && want != 1) || (maxCv > 0 && want > maxCv)) {
        sel.tracks_excluded_by_mask = sel.tracks_total;
        return sel;
    }

    const uint64_t familyMask = (maxCv == 0) ? kMaskMajor : cv_detail::kCvSlots[want - 1].family_mask;
    auto compatibleWithAll = [](const ConditionedTrackCandidate& cand,
                                const std::vector<ConditionedTrackCandidate>& kept) noexcept {
        for (const auto& ex : kept) {
            if ((cand.chord_mask & ex.chord_mask) == 0 || (cand.note_mask & ex.note_mask) == 0) {
                return false;
            }
        }
        return true;
    };
    auto betterDirect = [familyMask](const ConditionedTrackCandidate& a,
                                     const ConditionedTrackCandidate& b) noexcept {
        const int famA = std::popcount(a.chord_mask & familyMask);
        const int famB = std::popcount(b.chord_mask & familyMask);
        if (famA != famB) return famA > famB;
        const int nmA = std::popcount(static_cast<unsigned>(a.note_mask));
        const int nmB = std::popcount(static_cast<unsigned>(b.note_mask));
        if (nmA != nmB) return nmA > nmB;
        if (a.note_count != b.note_count) return a.note_count > b.note_count;
        if (a.src_ch != b.src_ch) return a.src_ch < b.src_ch;
        return a.index < b.index;
    };
    auto betterFold = [](const ConditionedTrackCandidate& a,
                         const ConditionedTrackCandidate& b) noexcept {
        const int cmA = std::popcount(a.chord_mask);
        const int cmB = std::popcount(b.chord_mask);
        if (cmA != cmB) return cmA > cmB;
        const int nmA = std::popcount(static_cast<unsigned>(a.note_mask));
        const int nmB = std::popcount(static_cast<unsigned>(b.note_mask));
        if (nmA != nmB) return nmA > nmB;
        if (a.note_count != b.note_count) return a.note_count > b.note_count;
        if (a.src_ch != b.src_ch) return a.src_ch < b.src_ch;
        return a.index < b.index;
    };

    for (const auto& [ch, group] : byDest) {
        (void)ch;
        std::vector<ConditionedTrackCandidate> direct;
        std::vector<ConditionedTrackCandidate> fold;
        for (const auto& cand : group) {
            if (cand.chord_mask == 0 || cand.note_mask == 0) {
                ++sel.tracks_excluded_by_mask;
                continue;
            }
            if ((cand.chord_mask & familyMask) != 0) {
                direct.push_back(cand);
            } else if (maxCv == 2) {
                if ((cand.chord_mask & (kMaskMajor | kMaskMinor)) != 0) {
                    ++sel.tracks_excluded_by_mask;
                } else {
                    const bool dimOnly = (cand.chord_mask & kMaskDim) != 0 &&
                                         (cand.chord_mask & (kMaskDom7 | kMaskSus | kMaskOther)) == 0;
                    if ((dimOnly ? uint8_t{2} : uint8_t{1}) == want) {
                        fold.push_back(cand);
                    } else {
                        ++sel.tracks_excluded_by_mask;
                    }
                }
            } else if (maxCv == 0 && want == 1) {
                fold.push_back(cand);
            } else {
                ++sel.tracks_excluded_by_mask;
            }
        }

        std::stable_sort(direct.begin(), direct.end(), betterDirect);
        std::stable_sort(fold.begin(), fold.end(), betterFold);

        std::vector<ConditionedTrackCandidate> kept;
        kept.reserve(direct.size() + fold.size());
        for (const auto& c : direct) {
            if (compatibleWithAll(c, kept)) {
                kept.push_back(c);
            } else {
                ++sel.tracks_excluded_by_conflict;
            }
        }
        for (const auto& c : fold) {
            if (compatibleWithAll(c, kept)) {
                kept.push_back(c);
            } else {
                ++sel.tracks_excluded_by_conflict;
            }
        }
        for (const auto& c : kept) {
            sel.selected_indices.push_back(c.index);
        }
    }

    std::sort(sel.selected_indices.begin(), sel.selected_indices.end());
    sel.tracks_selected = static_cast<uint32_t>(sel.selected_indices.size());
    return sel;
}
}  // namespace fingerprint_detail

// Converted style: one fingerprint per base section, taken from its cv1 element (or `br`).
inline std::vector<SectionFingerprint> fingerprintKorgStyle(const Style& s) {
    std::vector<SectionFingerprint> out;
    for (const auto& el : s.elements) {
        const std::string base = fingerprintBaseOfMarker(el.marker);
        if (el.marker != "br" && el.marker.substr(2) != "cv1") continue;
        const uint64_t bar = s.ppqn ? uint64_t{s.ppqn} * 4u * el.num / std::max<uint8_t>(el.den, 1) : 0;
        fingerprint_detail::Acc a;
        for (const auto& e : el.events)
            if ((e.status & 0xF0u) == 0x90u && e.d2 > 0) a.note(e.tick, bar, e.d1, e.d2, e.status & 0x0F);
        auto f = a.finish(bar ? static_cast<uint32_t>(el.length / bar) : 0);
        f.base = base;
        f.marker = el.marker;
        out.push_back(f);
    }
    return out;
}

// Parsed source style (UASF): one fingerprint per section type.
inline std::vector<SectionFingerprint> fingerprintSource(const uasf::StyleDefinition& st) {
    std::vector<SectionFingerprint> out;
    for (const auto& sec : st.sections) {
        const uint32_t res = sec.resolution ? sec.resolution : (st.resolution ? st.resolution : 480);
        const uint64_t bar = uint64_t{res} * 4u * std::max<uint32_t>(sec.beats_per_bar, 1) / std::max<uint32_t>(sec.beat_note, 1);
        fingerprint_detail::Acc a;
        for (const auto& t : sec.tracks) {
            const int ch = t.articulation.dest_channel <= 15 ? t.articulation.dest_channel : t.midi_channel;
            for (const auto& e : t.events)
                if (e.type == uasf::MidiEventType::NoteOn && e.data2 > 0) a.note(e.tick, bar, e.data1, e.data2, ch);
        }
        auto f = a.finish(sec.bars);
        f.base = fingerprintBaseOfSection(sec.type);
        f.marker = sec.name;
        out.push_back(f);
    }
    return out;
}

// P7.1-M1: CV-condition-matched SOURCE fingerprint. The emitted CV `cv_index` of a section only plays the tracks whose
// CASM chord-mute mask is active under that CV's chord family (CV1 Major, CV2 Minor, ...; on 2-CV sections non-Major/Minor
// families fold into CV1 and Dim-only into CV2, exactly as planSectionCvs does). Comparing that against an unconditioned
// all-track source mixes Major and Minor alternatives with a CV1-only output. Tracks are never altered; the ones set
// aside are counted in the fingerprint so the baseline stays honest. cv_index 0 = unconditioned (all tracks).
inline bool sourceTrackActiveInCv(uint64_t chord_mask, uint8_t cv_index, uint8_t max_cv) {
    chord_mask &= kMaskAllChords;
    if (cv_index == 0) return true;
    if (max_cv == 0) return cv_index == 1 ? true : false;           // Break: single "br" element, Major-preferred
    if (cv_index > max_cv) return false;
    const auto& slot = cv_detail::kCvSlots[cv_index - 1];
    if ((chord_mask & slot.family_mask) != 0) return true;
    if (max_cv == 2) {
        // 2-CV sections: tracks with no Major/Minor bit fold (Dim-only -> cv2, everything else -> cv1)
        if ((chord_mask & (kMaskMajor | kMaskMinor)) != 0) return false;
        const bool dim_only = (chord_mask & kMaskDim) != 0 && (chord_mask & (kMaskDom7 | kMaskSus | kMaskOther)) == 0;
        return chord_mask != 0 && ((dim_only ? 2 : 1) == cv_index);
    }
    return false;
}

inline std::vector<SectionFingerprint> fingerprintSourceConditioned(const uasf::StyleDefinition& st, uint8_t cv_index = 1) {
    std::vector<SectionFingerprint> out;
    for (const auto& sec : st.sections) {
        const uint32_t res = sec.resolution ? sec.resolution : (st.resolution ? st.resolution : 480);
        const uint64_t bar = uint64_t{res} * 4u * std::max<uint32_t>(sec.beats_per_bar, 1) / std::max<uint32_t>(sec.beat_note, 1);
        const uint8_t maxCv = maxCvCountFor(sec.type);
        const uint8_t want = sec.type == uasf::SectionType::Break ? uint8_t{1} : cv_index;
        const auto sel = fingerprint_detail::selectConditionedSourceTracks(sec, want, maxCv);
        fingerprint_detail::Acc a;
        for (const size_t idx : sel.selected_indices) {
            const auto& t = sec.tracks[idx];
            const int ch = t.articulation.dest_channel <= 15 ? t.articulation.dest_channel : t.midi_channel;
            for (const auto& e : t.events)
                if (e.type == uasf::MidiEventType::NoteOn && e.data2 > 0) a.note(e.tick, bar, e.data1, e.data2, ch);
        }
        auto f = a.finish(sec.bars);
        f.base = fingerprintBaseOfSection(sec.type);
        f.marker = sec.name;
        f.cv_index = want;
        f.tracks_total = sel.tracks_total;
        f.tracks_selected = sel.tracks_selected;
        f.tracks_excluded_by_mask = sel.tracks_excluded_by_mask;
        f.tracks_excluded_by_conflict = sel.tracks_excluded_by_conflict;
        f.tracks_mask_absent = sel.tracks_mask_absent;
        f.channel_mask_conflicts = sel.channel_mask_conflicts;
        out.push_back(f);
    }
    return out;
}

// Additive explanatory baseline: exact same CV-conditioned source tracks as fingerprintSourceConditioned(),
// with chord-driven tracks deterministically normalized to the CV's common reference chord (C Major for CV1)
// via normalizeTrackToPa5xReference() (quality snap enabled, register clamping disabled, Intro/Ending exempt
// by default). Never alters authoritative gate verdicts; isolates expected common-reference transposition
// from genuine rhythmic/density loss.
inline std::vector<SectionFingerprint> fingerprintSourceCommonReference(
    const uasf::StyleDefinition& st,
    uint8_t cv_index = 1,
    bool exempt_intro_ending_rewrite = true) {
    std::vector<SectionFingerprint> out;
    for (const auto& sec : st.sections) {
        const uint32_t res = sec.resolution ? sec.resolution : (st.resolution ? st.resolution : 480);
        const uint64_t bar = uint64_t{res} * 4u * std::max<uint32_t>(sec.beats_per_bar, 1) / std::max<uint32_t>(sec.beat_note, 1);
        const uint8_t maxCv = maxCvCountFor(sec.type);
        const uint8_t want = sec.type == uasf::SectionType::Break ? uint8_t{1} : cv_index;
        const arranger::ChordType targetChord =
            (want >= 1 && want <= 6) ? cv_detail::kCvSlots[want - 1].reference_chord : arranger::ChordType::Major;
        const bool exemptSection =
            exempt_intro_ending_rewrite && fingerprint_detail::isMelodicIntroOrEndingSection(sec.type);
        const auto sel = fingerprint_detail::selectConditionedSourceTracks(sec, want, maxCv);

        fingerprint_detail::Acc a;
        uint32_t normTracks = 0, normNotes = 0;
        std::vector<uint64_t> origTicks;
        for (const size_t idx : sel.selected_indices) {
            const auto& t = sec.tracks[idx];
            const int ch = t.articulation.dest_channel <= 15 ? t.articulation.dest_channel : t.midi_channel;
            const auto spans = fingerprint_detail::extractTrackSpansForCommonRef(t.events, origTicks);
            const uint8_t kch = fingerprint_detail::inferKorgChForCommonRef(t, ch);
            const CasmTrackView casm = fingerprint_detail::casmViewFromUasfTrack(t);
            NormalizeOptions nopt{};
            nopt.snap_quality = true;
            nopt.clamp_register = false;
            nopt.exempt_all_rewrite = exemptSection;
            const auto normRes = normalizeTrackToPa5xReference(
                spans, kch, t.role, casm, targetChord, /*exempt_melodic_clamping=*/true, nopt);
            if (normRes.normalized_from_non_c || normRes.notes_transposed > 0 || normRes.quality_remapped > 0) {
                ++normTracks;
                normNotes += normRes.notes_transposed + normRes.quality_remapped;
            }
            for (size_t i = 0; i < normRes.notes.size() && i < origTicks.size(); ++i) {
                a.note(origTicks[i], bar, normRes.notes[i].pitch, normRes.notes[i].vel, ch);
            }
        }
        auto f = a.finish(sec.bars);
        f.base = fingerprintBaseOfSection(sec.type);
        f.marker = sec.name;
        f.cv_index = want;
        f.tracks_total = sel.tracks_total;
        f.tracks_selected = sel.tracks_selected;
        f.tracks_excluded_by_mask = sel.tracks_excluded_by_mask;
        f.tracks_excluded_by_conflict = sel.tracks_excluded_by_conflict;
        f.tracks_mask_absent = sel.tracks_mask_absent;
        f.channel_mask_conflicts = sel.channel_mask_conflicts;
        f.tracks_common_ref_normalized = normTracks;
        f.notes_common_ref_transposed = normNotes;
        out.push_back(f);
    }
    return out;
}

// Weighted components (each already multiplied by its weight; they sum to the total).
struct FingerprintComponents {
    double onset = 0, low_onset = 0, pitch_class = 0, density = 0, channel_count = 0, total = 0;
};

inline FingerprintComponents fingerprintComponents(const SectionFingerprint& a, const SectionFingerprint& b) {
    using namespace fingerprint_detail;
    FingerprintComponents c;
    if (a.note_count == 0 || b.note_count == 0) { c.total = a.note_count == b.note_count ? 1.0 : 0.0; return c; }
    c.onset = 0.30 * cosine(a.onset_all.data(), b.onset_all.data(), 16);
    c.low_onset = 0.15 * cosine(a.onset_low.data(), b.onset_low.data(), 16);
    c.pitch_class = 0.25 * cosine(a.pitch_class.data(), b.pitch_class.data(), 12);
    c.density = 0.20 * (1.0 - std::min(1.0, std::fabs(a.notes_per_bar - b.notes_per_bar) / std::max(1.0, std::max(a.notes_per_bar, b.notes_per_bar))));
    c.channel_count = 0.10 * (1.0 - std::fabs(popcount16(a.channel_mask) - popcount16(b.channel_mask)) / 8.0);
    c.total = c.onset + c.low_onset + c.pitch_class + c.density + c.channel_count;
    return c;
}

// Similarity in [0,1]: rhythm (all + low onsets), harmony (pitch classes), density and voice-count agreement.
inline double fingerprintSimilarity(const SectionFingerprint& a, const SectionFingerprint& b) {
    return fingerprintComponents(a, b).total;
}

// Detects the degenerate both-empty sentinel returned by fingerprintComponents() when both sections
// have note_count == 0 (total == 1.0 with all five weighted component scores equal to 0.0).
inline bool isBothEmptySentinel(const FingerprintComponents& c) noexcept {
    const double sum = c.onset + c.low_onset + c.pitch_class + c.density + c.channel_count;
    return c.total > 0.5 && std::fabs(c.total - sum) > 1e-6;
}

// Additive explanatory driver classification for Dim #7 collapsed pairs.
enum class CollapseDriverClass : uint8_t {
    None = 0,
    PitchOnlyConvergence,
    RhythmicOrDensityLoss,
    Mixed,
    EmptyOutputCollapse
};

inline const char* collapseDriverClassName(CollapseDriverClass c) noexcept {
    switch (c) {
        case CollapseDriverClass::None: return "NONE";
        case CollapseDriverClass::PitchOnlyConvergence: return "PITCH_ONLY_CONVERGENCE";
        case CollapseDriverClass::RhythmicOrDensityLoss: return "RHYTHMIC_OR_DENSITY_LOSS";
        case CollapseDriverClass::Mixed: return "MIXED";
        case CollapseDriverClass::EmptyOutputCollapse: return "EMPTY_OUTPUT_COLLAPSE";
    }
    return "NONE";
}

// Additive weighted component deltas (output minus source).
// When decomposition_applicable == true, the 5 component deltas sum to total_delta exactly.
// When either the source or output pair hits the both-empty sentinel (note_count == 0 on both
// sections, where fingerprintComponents assigns total = 1.0 with 0.0 components),
// decomposition_applicable is false and the 5 component deltas are zeroed rather than falsely
// claiming to sum to total_delta.
struct FingerprintComponentDeltas {
    double onset_delta = 0.0;
    double low_onset_delta = 0.0;
    double pitch_class_delta = 0.0;
    double density_delta = 0.0;
    double channel_count_delta = 0.0;
    double total_delta = 0.0;
    bool decomposition_applicable = true;
    bool both_outputs_empty = false;
    bool both_sources_empty = false;
};

inline FingerprintComponentDeltas fingerprintComponentDeltas(const FingerprintComponents& src,
                                                             const FingerprintComponents& out,
                                                             bool src_both_empty = false,
                                                             bool out_both_empty = false) noexcept {
    FingerprintComponentDeltas d;
    d.total_delta = out.total - src.total;
    d.both_sources_empty = src_both_empty || isBothEmptySentinel(src);
    d.both_outputs_empty = out_both_empty || isBothEmptySentinel(out);
    if (d.both_sources_empty || d.both_outputs_empty) {
        d.decomposition_applicable = false;
        return d;
    }
    d.decomposition_applicable = true;
    d.onset_delta = out.onset - src.onset;
    d.low_onset_delta = out.low_onset - src.low_onset;
    d.pitch_class_delta = out.pitch_class - src.pitch_class;
    d.density_delta = out.density - src.density;
    d.channel_count_delta = out.channel_count - src.channel_count;
    return d;
}

// Classifies what drove a collapsed pair's similarity increase without altering collapse detection.
// - EMPTY_OUTPUT_COLLAPSE: both output sections were wiped empty (note_count == 0) while source had notes,
//   causing the both-empty sentinel (total = 1.0) without component-level convergence.
// - PITCH_ONLY_CONVERGENCE: pitch-class convergence accounts for >= 80% of positive convergence while
//   onset+density remain stable (<= 0.01) and total rhythm/density + channel shifts remain negligible.
// - RHYTHMIC_OR_DENSITY_LOSS: onset + low_onset + density convergence drives the collapse (>= 70% share,
//   or >= 60% share with negligible pitch-class convergence <= 0.015).
// - MIXED: both pitch-class and rhythmic/density (or channel-count) convergence contribute materially.
inline CollapseDriverClass classifyCollapseDriver(const FingerprintComponentDeltas& d,
                                                  bool collapsed) noexcept {
    if (!collapsed) return CollapseDriverClass::None;
    if (d.both_outputs_empty && !d.both_sources_empty) return CollapseDriverClass::EmptyOutputCollapse;
    if (!d.decomposition_applicable) return CollapseDriverClass::Mixed;
    constexpr double kEps = 1e-6;
    const double posOnset = std::max(0.0, d.onset_delta);
    const double posLowOnset = std::max(0.0, d.low_onset_delta);
    const double posPitch = std::max(0.0, d.pitch_class_delta);
    const double posDensity = std::max(0.0, d.density_delta);
    const double posChan = std::max(0.0, d.channel_count_delta);
    const double posRhythmDensity = posOnset + posLowOnset + posDensity;
    const double posSum = posPitch + posRhythmDensity + posChan;
    if (posSum <= kEps) return CollapseDriverClass::Mixed;

    const double pitchShare = posPitch / posSum;
    const double rhythmDensityShare = posRhythmDensity / posSum;

    if (posPitch > kEps &&
        pitchShare >= 0.80 &&
        (posOnset + posDensity) <= 0.01 &&
        posRhythmDensity <= 0.015 &&
        posChan <= 0.01) {
        return CollapseDriverClass::PitchOnlyConvergence;
    }
    if (posRhythmDensity > kEps &&
        (rhythmDensityShare >= 0.70 || (rhythmDensityShare >= 0.60 && posPitch <= 0.015))) {
        return CollapseDriverClass::RhythmicOrDensityLoss;
    }
    return CollapseDriverClass::Mixed;
}

struct SectionCollapseFinding {
    std::string a, b;               // base sections, e.g. "v3","v4"
    double source_similarity = 0.0;
    double output_similarity = 0.0;
    bool collapsed = false;
    // Additive Dim #7 explanatory decomposition (output minus source weighted component deltas).
    FingerprintComponentDeltas component_deltas;
    CollapseDriverClass driver = CollapseDriverClass::None;
};

struct SectionCollapseReport {
    std::vector<SectionCollapseFinding> pairs;
    uint32_t collapsed_pairs = 0;
    uint32_t compared_pairs = 0;
    std::vector<std::string> missing_in_output;     // source sections with notes that have no converted element
    double max_delta = 0.0;
    // Additive driver-classification totals across collapsed pairs.
    uint32_t pitch_only_collapsed_pairs = 0;
    uint32_t rhythmic_or_density_collapsed_pairs = 0;
    uint32_t mixed_collapsed_pairs = 0;
    uint32_t empty_output_collapsed_pairs = 0;
};

struct CollapseOptions {
    double min_output_similarity = 0.93;   // collapse requires the output pair to be this alike ...
    double min_delta = 0.04;               // ... AND this much more alike than the same pair in the source
};

// Same-family pairs only (Main/Main, Intro/Intro, Fill/Fill, Ending/Ending), plus Intro/Main and Fill/Main which
// are the owner-reported collapse cases ("Variation, Intro and Fill sound excessively similar").
inline SectionCollapseReport compareSectionDistinction(const std::vector<SectionFingerprint>& src,
                                                       const std::vector<SectionFingerprint>& out,
                                                       const CollapseOptions& opt = {}) {
    SectionCollapseReport r;
    std::map<std::string, const SectionFingerprint*> S, O;
    for (const auto& f : src) if (!S.count(f.base)) S[f.base] = &f;
    for (const auto& f : out) if (!O.count(f.base)) O[f.base] = &f;
    for (const auto& [base, f] : S)
        if (f->note_count > 0 && !O.count(base)) r.missing_in_output.push_back(base);
    auto family = [](const std::string& b) { return b.empty() ? '?' : b[0]; };
    for (auto ia = S.begin(); ia != S.end(); ++ia) {
        for (auto ib = std::next(ia); ib != S.end(); ++ib) {
            const char fa = family(ia->first), fb = family(ib->first);
            const bool related = fa == fb || (fa == 'f' && fb == 'v') || (fa == 'i' && fb == 'v') || (fa == 'v' && fb == 'f') || (fa == 'v' && fb == 'i');
            if (!related || ia->second->note_count == 0 || ib->second->note_count == 0) continue;
            const auto oa = O.find(ia->first), ob = O.find(ib->first);
            if (oa == O.end() || ob == O.end()) continue;
            SectionCollapseFinding c;
            c.a = ia->first; c.b = ib->first;
            const auto srcComp = fingerprintComponents(*ia->second, *ib->second);
            const auto outComp = fingerprintComponents(*oa->second, *ob->second);
            const bool srcBothEmpty = (ia->second->note_count == 0 && ib->second->note_count == 0);
            const bool outBothEmpty = (oa->second->note_count == 0 && ob->second->note_count == 0);
            c.source_similarity = srcComp.total;
            c.output_similarity = outComp.total;
            c.collapsed = c.output_similarity >= opt.min_output_similarity && (c.output_similarity - c.source_similarity) >= opt.min_delta;
            c.component_deltas = fingerprintComponentDeltas(srcComp, outComp, srcBothEmpty, outBothEmpty);
            c.driver = classifyCollapseDriver(c.component_deltas, c.collapsed);
            r.max_delta = std::max(r.max_delta, c.output_similarity - c.source_similarity);
            ++r.compared_pairs;
            if (c.collapsed) {
                ++r.collapsed_pairs;
                if (c.driver == CollapseDriverClass::PitchOnlyConvergence) ++r.pitch_only_collapsed_pairs;
                else if (c.driver == CollapseDriverClass::RhythmicOrDensityLoss) ++r.rhythmic_or_density_collapsed_pairs;
                else if (c.driver == CollapseDriverClass::EmptyOutputCollapse) ++r.empty_output_collapsed_pairs;
                else if (c.driver == CollapseDriverClass::Mixed) ++r.mixed_collapsed_pairs;
            }
            r.pairs.push_back(std::move(c));
        }
    }
    return r;
}

}  // namespace ai_arranger::exporters::korg::quality

#endif  // AI_ARRANGER_EXPORTERS_KORG_SECTION_FINGERPRINT_H
