// AIMT-M4 tests: LOSO reliability calibrator, octave-ghost filter ablation, 1/2/4/8-bar groove extraction.
// All inputs are SYNTHETIC_AUDIO-derived numeric tables / hand-built transcriptions generated in memory.
// PUBLIC_LICENSED_AUDIO and OWNER_REAL_AUDIO: NOT_MEASURED.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <chrono>
#include <set>
#include <string>
#include <vector>

#include "exporters/korg/korg_style_smf.h"
#include "ingest/groove_extractor.h"
#include "ingest/reliability_calibrator.h"

using namespace ai_arranger::aimt::ingest;
namespace korg = ai_arranger::exporters::korg;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

struct Rng {
    uint64_t s = 0x9E3779B97F4A7C15ull;
    double next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return double(s >> 11) / double(1ull << 53); }   // [0,1)
};

// ── LOSO ────────────────────────────────────────────────────────────────
static std::vector<CalibSample> synthTable() {
    Rng r;
    std::vector<CalibSample> v;
    for (int s = 0; s < 8; ++s)
        for (const char* role : {"DRUM", "BASS", "ACC1", "ACC2"}) {
            CalibSample c;
            c.song_id = "song" + std::to_string(s);
            c.role = role;
            auto& f = c.features;
            f.mean_note_conf = 0.3 + 0.6 * r.next();
            f.note_density_per_bar = 4 + 20 * r.next();
            f.pitch_span_semitones = 5 + 30 * r.next();
            f.velocity_std = 2 + 15 * r.next();
            f.bleed_ratio = 0.5 * r.next();
            f.snr_db = 5 + 30 * r.next();
            c.actual_f1 = std::min(1.0, std::max(0.0, 0.1 + 0.7 * f.mean_note_conf - 0.3 * f.bleed_ratio + 0.004 * f.snr_db + 0.01 * (r.next() - 0.5)));
            v.push_back(c);
        }
    return v;
}

static void testLoso() {
    const auto t = synthTable();
    const auto rep = evaluateLoso(t, 0.1, 0.5);
    CHECK(rep.ok);
    CHECK(rep.overall.n == t.size() && rep.folds.size() == 8);
    CHECK(rep.overall.mae >= 0 && rep.overall.mae < 0.08);
    CHECK(rep.per_role.size() == 4 && rep.per_role.at("DRUM").n == 8);
    std::size_t tested = 0;
    for (const auto& f : rep.folds) {                                   // zero song leakage
        CHECK(std::find(f.train_songs.begin(), f.train_songs.end(), f.test_song) == f.train_songs.end());
        CHECK(f.train_songs.size() == 7 && f.train_samples + f.test_samples == t.size());
        tested += f.test_samples;
    }
    CHECK(tested == t.size());
    const auto again = evaluateLoso(t, 0.1, 0.5);                       // determinism
    CHECK(again.overall.mae == rep.overall.mae && again.overall.overclaim_rate == rep.overall.overclaim_rate && again.overall.excluded_count == rep.overall.excluded_count);

    // Leak-sensitive closed form: constant features => prediction is the mean label of the OTHER songs.
    std::vector<CalibSample> k;
    for (const char* song : {"A", "B"})
        for (const char* role : {"DRUM", "BASS"}) {
            CalibSample c; c.song_id = song; c.role = role; c.features = {0.5, 10, 20, 8, 0.1, 20};
            c.actual_f1 = song[0] == 'A' ? 0.2 : 0.8;
            k.push_back(c);
        }
    const auto kr = evaluateLoso(k, 1.0, 0.5);
    CHECK(kr.ok && std::fabs(kr.overall.mae - 0.6) < 1e-12);            // a leaking fold would give 0.5
    CHECK(std::fabs(kr.overall.overclaim_rate - 0.5) < 1e-12 && kr.overall.excluded_count == 2);

    // fit/predict
    ReliabilityCalibrator cal;
    double p = -1;
    CHECK(!cal.fitted() && !cal.predict("DRUM", t[0].features, p) && p == -1);
    CHECK(cal.fit(t, 0.1).empty() && cal.fitted());
    CHECK(cal.predict("BASS", t[1].features, p) && p >= 0 && p <= 1);
    CHECK(!cal.predict("GUITAR", t[1].features, p));
    TrackFeatures bad = t[1].features; bad.snr_db = std::nan("");
    CHECK(!cal.predict("BASS", bad, p));

    // rejections
    auto rejects = [&](auto mut) { auto c = t; mut(c); return !evaluateLoso(c, 0.1, 0.5).ok; };
    CHECK(rejects([](auto& c) { c[3].features.mean_note_conf = std::nan(""); }));
    CHECK(rejects([](auto& c) { c[3].features.snr_db = std::numeric_limits<double>::infinity(); }));
    CHECK(rejects([](auto& c) { c[3].features.bleed_ratio = 1.5; }));
    CHECK(rejects([](auto& c) { c[3].features.velocity_std = -1; }));
    CHECK(rejects([](auto& c) { c[3].actual_f1 = 1.01; }));
    CHECK(rejects([](auto& c) { c[3].role = "LEAD"; }));
    CHECK(rejects([](auto& c) { c[3].song_id.clear(); }));
    CHECK(rejects([](auto& c) { c.clear(); }));
    CHECK(rejects([](auto& c) { for (auto& s : c) s.song_id = "same"; }));   // one song: no held-out fold
    CHECK(!evaluateLoso(t, 0.0, 0.5).ok && !evaluateLoso(t, std::nan(""), 0.5).ok);   // lambda must be > 0
    CHECK(!evaluateLoso(t, 0.1, 1.5).ok && !evaluateLoso(t, 0.1, std::nan("")).ok);
    CHECK(!cal.fit({}, 1.0).empty() && cal.fitted());                    // failed fit leaves the model intact
}

// ── ghost filter ────────────────────────────────────────────────────────
static void testGhost() {
    const uint32_t ppqn = 480; const double bpm = 120;   // 25 ms = 24 ticks
    auto chordNotes = [] { return std::vector<AimtNote>{{0, 480, 48, 90, 1.f}, {0, 480, 60, 40, 1.f}, {0, 480, 55, 90, 1.f}, {480, 480, 50, 90, 1.f}, {480, 480, 62, 35, 1.f}}; };
    {   // piano/keys: filter OFF => genuine octave-doubled voicings survive (0 dropped)
        auto n = chordNotes(); GhostFilterOptions o; o.enabled = false;
        CHECK(filterOctaveGhosts(n, ppqn, bpm, o) == 0 && n.size() == 5);
    }
    {   // guitar: ON removes quiet +12 notes inside the window and nothing else
        auto n = chordNotes(); GhostFilterOptions o; o.enabled = true;
        CHECK(filterOctaveGhosts(n, ppqn, bpm, o) == 2 && n.size() == 3);
        for (const auto& x : n) CHECK(x.pitch == 48 || x.pitch == 55 || x.pitch == 50);
    }
    {   // loud octave (not a ghost), late octave (outside 25 ms), non-octave, and an exactly-on-window note
        std::vector<AimtNote> n{{0, 100, 48, 90, 1.f}, {0, 100, 60, 80, 1.f}, {960, 100, 48, 90, 1.f}, {960 + 25, 100, 60, 30, 1.f},
                                {1920, 100, 48, 90, 1.f}, {1920 + 24, 100, 60, 30, 1.f}, {2880, 100, 48, 90, 1.f}, {2880, 100, 61, 30, 1.f}};
        GhostFilterOptions o; o.enabled = true;
        CHECK(filterOctaveGhosts(n, ppqn, bpm, o) == 1 && n.size() == 7);
    }
    std::vector<AimtNote> n = chordNotes();
    GhostFilterOptions bad; bad.enabled = true; bad.vel_ratio = 0;
    CHECK(filterOctaveGhosts(n, ppqn, bpm, bad) == 0 && n.size() == 5);
    bad.vel_ratio = 0.7; bad.window_ms = std::nan("");
    CHECK(filterOctaveGhosts(n, ppqn, bpm, bad) == 0);
    std::vector<AimtNote> none;
    GhostFilterOptions on; on.enabled = true;
    CHECK(filterOctaveGhosts(none, ppqn, bpm, on) == 0);
}

// ── groove ──────────────────────────────────────────────────────────────
constexpr uint32_t kPpqn = 480, kBar = 1920;

static AimtTrack mk(const char* role, uint8_t ch, const char* sec, double rel) {
    AimtTrack t; t.role = role; t.korg_channel = ch; t.section_id = sec; t.reliability = rel; return t;
}

// `bars`-bar section. Bars < good_from: off-beat only, alternating 1/5 notes. Bars >= good_from: four steady on-beat notes.
static AimtTranscription makeInput(uint32_t bars, uint32_t good_from, double bass_rel = 0.9) {
    AimtTranscription t;
    t.ppqn = kPpqn; t.tempo_bpm = 120; t.num = 4; t.den = 4;
    t.sections.push_back({"s", 0, bars, 0, "main"});
    auto drum = mk("DRUM", korg::kDrumCh, "s", 0.9), perc = mk("PERC", korg::kPercCh, "s", 0.9), bass = mk("BASS", korg::kBassCh, "s", bass_rel),
         acc1 = mk("ACC1", korg::kAcc1Ch, "s", 0.9), acc2 = mk("ACC2", korg::kAcc1Ch + 1, "s", 0.2);
    for (uint32_t b = 0; b < bars; ++b) {
        const uint32_t o = b * kBar;
        if (b < good_from) {
            const int cnt = b % 2 ? 5 : 1;
            for (int k = 0; k < cnt; ++k) { drum.notes.push_back({o + 240 + 60u * k, 60, 42, 80, 1.f}); bass.notes.push_back({o + 240 + 60u * k, 60, uint8_t(30 + b), 80, 1.f}); }
        } else {
            for (uint32_t k = 0; k < 4; ++k) {
                drum.notes.push_back({o + k * kPpqn, 100, uint8_t(k % 2 ? 38 : 36), 100, 1.f});
                bass.notes.push_back({o + k * kPpqn, 400, uint8_t(k == 1 ? 5 : 36 + k), 90, 1.f});   // pitch 5 is a Chord-event pitch: ingest must fold it
                perc.notes.push_back({o + k * kPpqn + 240, 50, 54, 70, 1.f});
            }
            acc1.notes.push_back({o, kBar, 60, 80, 1.f});                         // whole-bar note: clamped at the loop end
            acc1.notes.push_back({o, kBar, 72, 40, 1.f});                         // quiet octave above (genuine doubling for keys)
            acc2.notes.push_back({o, 100, 64, 70, 1.f});
        }
    }
    for (auto* x : {&drum, &perc, &bass, &acc1, &acc2}) {
        std::stable_sort(x->notes.begin(), x->notes.end(), [](auto& a, auto& b) { return a.tick < b.tick; });
        if (!x->notes.empty()) t.tracks.push_back(*x);
    }
    return t;
}

static void checkInvariants(const GrooveExtractResult& r, uint32_t bars) {
    CHECK(r.ok && r.ingest.ok && r.ingest.validate_errors.empty());
    CHECK(korg::validate(r.ingest.korg_style).empty());
    CHECK(r.ingest.korg_style.elements.size() == 1);
    for (const auto& el : r.ingest.korg_style.elements) {
        CHECK(el.length == bars * kBar);
        std::map<std::pair<int, int>, int> on;                                  // (ch,pitch) -> sounding count
        uint32_t last = 0;
        for (const auto& ev : el.events) {
            CHECK(ev.tick <= el.length - 1 && ev.tick >= last);
            last = ev.tick;
            const int hi = ev.status & 0xF0, ch = ev.status & 0x0F;
            CHECK(hi == 0x90 || hi == 0x80);                                    // notes only: zero chord/CC/PC events
            CHECK(ev.provenance_bucket == uint8_t(korg::NoteProvenance::Synthesized));
            if (korg::isChordDriven(uint8_t(ch))) CHECK(ev.d1 > korg::kChordEventNoteMax);
            int& c = on[{ch, ev.d1}];
            if (hi == 0x90) { CHECK(c == 0); ++c; } else { CHECK(c == 1); --c; }
        }
        for (const auto& [k, c] : on) CHECK(c == 0);                            // every note-off present, no overlap
    }
}

static void testGroove() {
    for (uint32_t total : {8u, 16u})
        for (uint32_t target : {1u, 2u, 4u, 8u}) {
            const uint32_t good_from = total / 2;
            GrooveOptions o; o.target_bars = target; o.min_reliability = 0.5;
            const auto r = extractGroove(makeInput(total, good_from), o);
            checkInvariants(r, std::min(total, target));
            CHECK(r.windows.size() == 1 && r.windows[0].bars == std::min(total, target));
            const uint32_t expect = target >= total ? 0 : (target == 8 ? good_from : good_from);   // steady + downbeat half starts at good_from
            if (target < total || total == 16) CHECK(r.windows[0].start_bar == expect);
            CHECK(r.ghosts_removed == 0);                                       // filter off by default
            // ACC2 (reliability 0.2) fails closed and is accounted for
            CHECK(r.excluded_tracks.size() == 1 && r.excluded_tracks[0].role == "ACC2" && r.excluded_tracks[0].reason == "reliability below threshold");
            CHECK(r.ingest.included_tracks == 4);
            CHECK(std::isfinite(r.wrap_pitch_jump_mean) && std::isfinite(r.wrap_velocity_delta_mean));
            CHECK(r.wrap_clamped_notes > 0);                                    // the whole-bar ACC1 note ends at the loop end
            // DRUM/PERC untouched by the chord-driven rules: kick pitch 36 stays 36, perc 54 stays 54
            bool kick = false, perc = false;
            for (const auto& ev : r.ingest.korg_style.elements[0].events) {
                if ((ev.status & 0xF0) == 0x90 && (ev.status & 0x0F) == korg::kDrumCh && ev.d1 == 36) kick = true;
                if ((ev.status & 0xF0) == 0x90 && (ev.status & 0x0F) == korg::kPercCh && ev.d1 == 54) perc = true;
            }
            CHECK(kick && perc);
        }
    {   // keys: ghost filter OFF keeps octave doublings; guitar ON removes them, only on the listed role
        auto in = makeInput(8, 4);
        GrooveOptions keys; keys.target_bars = 4; keys.apply_guitar_ghost_filter = true;      // flag set but no guitar role listed
        const auto rk = extractGroove(in, keys);
        CHECK(rk.ok && rk.ghosts_removed == 0);
        GrooveOptions gtr = keys; gtr.guitar_roles = {"ACC1"};
        const auto rg = extractGroove(in, gtr);
        CHECK(rg.ok && rg.ghosts_removed == 4 + 0 && rg.ingest.emitted_notes + rg.ghosts_removed == rk.ingest.emitted_notes);   // 4 quiet octaves in the 4-bar window
        checkInvariants(rg, 4);
        GrooveOptions off = gtr; off.apply_guitar_ghost_filter = false;
        CHECK(extractGroove(in, off).ghosts_removed == 0);
    }
    {   // deterministic
        GrooveOptions o; o.target_bars = 2;
        const auto a = extractGroove(makeInput(16, 8), o), b = extractGroove(makeInput(16, 8), o);
        CHECK(a.windows[0].start_bar == b.windows[0].start_bar && a.windows[0].score == b.windows[0].score && a.ingest.emitted_notes == b.ingest.emitted_notes);
    }
    {   // fail closed: everything below threshold / producer-excluded
        auto in = makeInput(8, 4);
        for (auto& t : in.tracks) t.reliability = 0.1;
        GrooveOptions o;
        const auto r = extractGroove(in, o);
        CHECK(!r.ok && r.excluded_tracks.size() == in.tracks.size());
        auto pe = makeInput(8, 4);
        pe.tracks[0].excluded = true; pe.tracks[0].exclude_reason = "bleed";
        const auto rp = extractGroove(pe, o);
        CHECK(rp.ok && rp.excluded_tracks.size() == 2 && rp.excluded_tracks[0].reason == "bleed");
        CHECK(extractGroove(makeInput(8, 4), [] { GrooveOptions x; x.min_reliability = 0.95; return x; }()).ok == false);
    }
    {   // adversarial input rejections
        GrooveOptions o;
        for (uint32_t b : {0u, 3u, 5u, 6u, 7u, 9u, 16u, 0xFFFFFFFFu}) { o.target_bars = b; CHECK(!extractGroove(makeInput(8, 4), o).ok); }
        o.target_bars = 4;
        for (double m : {-0.1, 1.1, std::nan(""), std::numeric_limits<double>::infinity()}) { o.min_reliability = m; CHECK(!extractGroove(makeInput(8, 4), o).ok); }
        o.min_reliability = 0.5;
        auto bad = makeInput(8, 4); bad.ppqn = 0; CHECK(!extractGroove(bad, o).ok);
        bad = makeInput(8, 4); bad.tempo_bpm = std::nan(""); CHECK(!extractGroove(bad, o).ok);
        bad = makeInput(8, 4); bad.num = 0; CHECK(!extractGroove(bad, o).ok);
        bad = makeInput(8, 4); bad.den = 3; CHECK(!extractGroove(bad, o).ok);
        bad = makeInput(8, 4); bad.sections.clear(); CHECK(!extractGroove(bad, o).ok);
        bad = makeInput(8, 4); bad.tracks[0].notes[0].vel = 0; CHECK(!extractGroove(bad, o).ok);
        bad = makeInput(8, 4); bad.tracks[0].notes.back().tick = 99999999; CHECK(!extractGroove(bad, o).ok);
        bad = makeInput(8, 4); bad.tracks[0].reliability = std::nan(""); CHECK(!extractGroove(bad, o).ok);
        AimtTranscription empty; CHECK(!extractGroove(empty, o).ok);
    }
    {   // 3/4 and 6/8 time, plus a section shorter than target keeps its own length
        auto in = makeInput(4, 0); in.num = 3;
        for (auto& t : in.tracks) t.notes.erase(std::remove_if(t.notes.begin(), t.notes.end(), [](auto& n) { return n.tick + n.dur > 3 * kPpqn; }), t.notes.end());
        in.sections[0].bars = 1;
        GrooveOptions o; o.target_bars = 8;
        const auto r = extractGroove(in, o);
        CHECK(r.ok && r.windows[0].bars == 1 && r.ingest.korg_style.elements[0].length == 1 * 3 * kPpqn);
    }
}

static void testRound2() {
    // P2-1: a note starting on the last tick of the loop cannot hold dur>=1 and note_off<=len-1: dropped + counted BEFORE wrap stats.
    auto bt = [](uint32_t last_tick) {
        AimtTranscription t;
        t.ppqn = kPpqn; t.tempo_bpm = 120; t.num = 4; t.den = 4;
        t.sections.push_back({"s", 0, 1, 0, "main"});
        auto b = mk("BASS", korg::kBassCh, "s", 0.9);
        b.notes = {{0, 100, 40, 100, 1.f}, {last_tick, 1, 50, 10, 1.f}};
        t.tracks.push_back(b);
        return t;
    };
    GrooveOptions o; o.target_bars = 1;
    const auto r = extractGroove(bt(kBar - 1), o);
    CHECK(r.ok && r.ingest.emitted_notes == 1);
    CHECK(r.wrap_velocity_delta_mean == 0 && r.wrap_pitch_jump_mean == 0);       // the dropped note must not feed the wrap stats
    CHECK(r.dropped_boundary_notes == 1 && r.ingest.dropped_notes == 0);        // NEWAPI
    const auto k = extractGroove(bt(kBar - 2), o);                               // len-2 with dur 1 is the last legal start
    CHECK(k.ok && k.ingest.emitted_notes == 2 && k.wrap_velocity_delta_mean == 90 && k.wrap_pitch_jump_mean == 10);
    CHECK(k.dropped_boundary_notes == 0);                                        // NEWAPI

    // P2-5: 65,536-note track, 32,768 low + 32,768 octave-higher notes all OUTSIDE the 25 ms window: nothing removed, and fast.
    std::vector<AimtNote> n;
    for (uint32_t i = 0; i < 32768; ++i) { n.push_back({i * 100, 10, 48, 90, 1.f}); n.push_back({i * 100 + 50, 10, 60, 30, 1.f}); }
    GhostFilterOptions on; on.enabled = true;
    const auto t0 = std::chrono::steady_clock::now();
    const std::size_t removed = filterOctaveGhosts(n, 480, 120, on);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    CHECK(removed == 0 && n.size() == 65536);
    std::printf("ghost filter 65536 notes: %.4f s\n", secs);
    CHECK(secs < 0.25);
    // ... and a dense case still removes exactly the ghosts (upper note inside the window of a stronger lower note)
    std::vector<AimtNote> m;
    for (uint32_t i = 0; i < 1000; ++i) { m.push_back({i * 100, 10, 48, 90, 1.f}); m.push_back({i * 100 + 10, 10, 60, uint8_t(i % 2 ? 30 : 80), 1.f}); }
    CHECK(filterOctaveGhosts(m, 480, 120, on) == 500 && m.size() == 1500);
    std::vector<AimtNote> uns{{500, 10, 60, 30, 1.f}, {490, 10, 48, 90, 1.f}, {0, 10, 61, 30, 1.f}};   // unsorted input still decided on onset distance
    CHECK(filterOctaveGhosts(uns, 480, 120, on) == 1 && uns.size() == 2);
}

int main() {
    testLoso();
    testGhost();
    testGroove();
    testRound2();
    std::printf(g_fail ? "test_aimt_m4: FAILED (%d)\n" : "test_aimt_m4: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
