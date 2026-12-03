#include "ingest/groove_extractor.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <map>

#include "exporters/korg/korg_style_smf.h"

namespace ai_arranger::aimt::ingest {
namespace {

namespace korg = ai_arranger::exporters::korg;

struct Window { double stability = 0, downbeat = 0, wrap = 0; double total() const { return stability + downbeat + wrap; } };

// Score of bars [s, s+n) over every included track of the section; each term is in [0,1].
Window scoreWindow(const std::vector<const AimtTrack*>& tracks, uint32_t s, uint32_t n, uint64_t bar_ticks, uint64_t beat_ticks) {
    std::vector<double> dens(n, 0.0);
    bool down = false;
    struct Edge { bool have = false; uint32_t first_tick = 0, last_tick = 0; int first_pitch = 0, last_pitch = 0; };
    double wrap_sum = 0; int wrap_cnt = 0;
    for (const auto* t : tracks) {
        Edge e;
        for (const auto& note : t->notes) {
            const uint64_t b = note.tick / bar_ticks;
            if (b < s || b >= uint64_t{s} + n) continue;
            dens[size_t(b - s)] += 1.0;
            if (b == s && note.tick % bar_ticks <= beat_ticks / 4) down = true;
            if (!e.have || note.tick < e.first_tick) { e.first_tick = note.tick; e.first_pitch = note.pitch; }
            if (!e.have || note.tick >= e.last_tick) { e.last_tick = note.tick; e.last_pitch = note.pitch; }
            e.have = true;
        }
        if (e.have && korg::isChordDriven(t->korg_channel)) { wrap_sum += 1.0 / (1.0 + std::abs(e.last_pitch - e.first_pitch) / 12.0); ++wrap_cnt; }
    }
    Window w;
    double mean = 0;
    for (double d : dens) mean += d / n;
    if (mean > 0) {
        double var = 0;
        for (double d : dens) var += (d - mean) * (d - mean) / n;
        w.stability = 1.0 / (1.0 + std::sqrt(var) / mean);
    }
    w.downbeat = down ? 1.0 : 0.0;
    w.wrap = mean > 0 ? (wrap_cnt ? wrap_sum / wrap_cnt : 1.0) : 0.0;
    return w;
}

}  // namespace

std::size_t filterOctaveGhosts(std::vector<AimtNote>& notes, uint32_t ppqn, double tempo_bpm, const GhostFilterOptions& o) {
    if (!o.enabled || !(o.window_ms > 0 && o.window_ms <= 100) || !(o.vel_ratio > 0 && o.vel_ratio <= 1) ||
        !std::isfinite(tempo_bpm) || tempo_bpm <= 0 || ppqn == 0)
        return 0;
    const uint64_t win = uint64_t(std::llround(o.window_ms / 1000.0 * tempo_bpm / 60.0 * ppqn));
    // Onset order (the parser guarantees it; sort indices only for direct callers that don't).
    std::vector<size_t> order(notes.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    if (!std::is_sorted(notes.begin(), notes.end(), [](const AimtNote& a, const AimtNote& b) { return a.tick < b.tick; }))
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return notes[a].tick < notes[b].tick; });
    // Per pitch: its notes in onset order, plus a sliding window [tick-win, tick+win] holding a monotonic max-velocity deque.
    // Upper notes of pitch q+12 arrive in nondecreasing tick order, so each lower pitch q's window only moves forward: O(N).
    struct Lane { std::vector<size_t> idx; size_t L = 0, R = 0; std::deque<size_t> mx; };   // idx positions; mx holds positions
    std::vector<Lane> lane(128);
    for (size_t i : order) if (notes[i].pitch < 128) lane[notes[i].pitch].idx.push_back(i);
    std::vector<bool> ghost(notes.size(), false);
    size_t removed = 0;
    for (size_t i : order) {
        const auto& u = notes[i];
        if (u.pitch < 12 || u.pitch > 127) continue;
        Lane& q = lane[u.pitch - 12];
        while (q.R < q.idx.size() && uint64_t{notes[q.idx[q.R]].tick} <= uint64_t{u.tick} + win) {
            while (!q.mx.empty() && notes[q.idx[q.mx.back()]].vel <= notes[q.idx[q.R]].vel) q.mx.pop_back();
            q.mx.push_back(q.R++);
        }
        while (q.L < q.R && uint64_t{notes[q.idx[q.L]].tick} + win < u.tick) ++q.L;
        while (!q.mx.empty() && q.mx.front() < q.L) q.mx.pop_front();
        if (!q.mx.empty() && double(u.vel) <= double(notes[q.idx[q.mx.front()]].vel) * o.vel_ratio) { ghost[i] = true; ++removed; }
    }
    size_t k = 0;
    for (size_t i = 0; i < notes.size(); ++i) if (!ghost[i]) notes[k++] = notes[i];
    notes.resize(k);
    return removed;
}

GrooveExtractResult extractGroove(const AimtTranscription& tr, const GrooveOptions& opt) {
    GrooveExtractResult res;
    auto fail = [&](std::string m) { res.ok = false; res.error = std::move(m); return std::move(res); };
    if (opt.target_bars != 1 && opt.target_bars != 2 && opt.target_bars != 4 && opt.target_bars != 8) return fail("target_bars must be 1, 2, 4 or 8");
    if (!(std::isfinite(opt.min_reliability) && opt.min_reliability >= 0.0 && opt.min_reliability <= 1.0)) return fail("min_reliability must be in [0,1]");
    if (const std::string bad = validateTranscription(tr); !bad.empty()) return fail("invalid transcription: " + bad);
    if (tr.sections.empty()) return fail("no sections");

    res.extracted = tr;
    res.extracted.tracks.clear();
    double pj_sum = 0, vd_sum = 0; int pj_n = 0, vd_n = 0;
    const uint64_t bar_ticks = sectionLengthTicks(1, tr.ppqn, tr.num, tr.den);
    const uint64_t beat_ticks = bar_ticks / tr.num;

    for (auto& sec : res.extracted.sections) {
        // Fail closed: gated-out tracks are recorded and removed, never repaired.
        std::vector<AimtTrack> kept;
        for (const auto& t : tr.tracks) {
            if (t.section_id != sec.id) continue;
            if (t.excluded || !(t.reliability >= opt.min_reliability)) {
                res.excluded_tracks.push_back({t.role, t.section_id, t.excluded ? (t.exclude_reason.empty() ? "excluded by producer" : t.exclude_reason)
                                                                                : "reliability below threshold"});
                continue;
            }
            kept.push_back(t);
            if (opt.apply_guitar_ghost_filter && std::find(opt.guitar_roles.begin(), opt.guitar_roles.end(), t.role) != opt.guitar_roles.end()) {
                GhostFilterOptions g{true, opt.ghost_window_ms, opt.ghost_vel_ratio};
                res.ghosts_removed += filterOctaveGhosts(kept.back().notes, tr.ppqn, tr.tempo_bpm, g);
            }
        }
        const uint32_t n = std::min(sec.bars, opt.target_bars);
        uint32_t best = 0;
        double best_score = -1;
        std::vector<const AimtTrack*> ptrs;
        for (const auto& t : kept) ptrs.push_back(&t);
        for (uint32_t s = 0; s + n <= sec.bars; ++s) {       // deterministic: strictly greater wins, so ties keep the earliest bar
            const double sc = scoreWindow(ptrs, s, n, bar_ticks, beat_ticks).total();
            if (sc > best_score + 1e-12) { best_score = sc; best = s; }
        }
        res.windows.push_back({sec.id, sec.bars, best, n, best_score});
        const uint64_t origin = uint64_t{best} * bar_ticks, len = uint64_t{n} * bar_ticks;
        for (auto& t : kept) {
            std::vector<AimtNote> out;
            for (const auto& note : t.notes) {
                if (note.tick < origin || note.tick >= origin + len) continue;
                AimtNote m = note;
                m.tick = uint32_t(note.tick - origin);
                if (uint64_t{m.tick} + 2 > len) { ++res.dropped_boundary_notes; continue; }   // needs dur>=1 and note-off<=len-1: start <= len-2
                const uint64_t room = len - 1 - m.tick;                                      // >= 1
                if (m.dur > room) { m.dur = uint32_t(room); ++res.wrap_clamped_notes; }
                out.push_back(m);
            }
            if (!out.empty()) {
                const auto first = std::min_element(out.begin(), out.end(), [](auto& a, auto& b) { return a.tick < b.tick; });
                const auto last = std::max_element(out.begin(), out.end(), [](auto& a, auto& b) { return a.tick < b.tick; });
                vd_sum += std::abs(int(last->vel) - int(first->vel)); ++vd_n;
                if (korg::isChordDriven(t.korg_channel)) { pj_sum += std::abs(int(last->pitch) - int(first->pitch)); ++pj_n; }
            }
            t.notes = std::move(out);
            res.extracted.tracks.push_back(std::move(t));
        }
        sec.bars = n;
    }
    res.wrap_pitch_jump_mean = pj_n ? pj_sum / pj_n : 0.0;
    res.wrap_velocity_delta_mean = vd_n ? vd_sum / vd_n : 0.0;
    res.ingest = ingest(res.extracted, opt.min_reliability);
    res.ok = res.ingest.ok;
    res.error = res.ingest.error;
    return res;
}

}  // namespace ai_arranger::aimt::ingest
