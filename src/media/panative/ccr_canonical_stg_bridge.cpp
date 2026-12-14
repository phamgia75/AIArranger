#include "media/panative/ccr_canonical_stg_bridge.h"
#include "media/panative/root_tree.h"
#include "media/panative/stg_pipeline_internal.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace ai_arranger::media::panative {

static_assert(!std::is_default_constructible_v<detail::ValidatedTemplateAudit>,
              "ValidatedTemplateAudit must not be constructible outside validateAndAuditStgTemplate");
static_assert(!std::is_copy_constructible_v<detail::ValidatedTemplateAudit>,
              "ValidatedTemplateAudit must not be copyable");
static_assert(!std::is_copy_assignable_v<detail::ValidatedTemplateAudit>,
              "ValidatedTemplateAudit must not be copy-assignable");

namespace {

constexpr int kCanonicalPpqn = 384;
constexpr int64_t kMaxStgTicks = 0x0FFFFFFF;

bool isMidiByte(int v) noexcept {
    return v >= 0 && v <= 127;
}

bool isPowerOfTwoMeterDen(int d) noexcept {
    return d > 0 && d <= 128 && (d & (d - 1)) == 0;
}

bool isUserBankAddress(int msb, int lsb) noexcept {
    return (msb == 120 || msb == 121) && lsb >= 64 && lsb <= 75;
}

bool isDrumOrPercRole(int role) noexcept {
    return role == 2 || role == 3; // Role 2 = Drum (ch10), Role 3 = Perc (ch11)
}

bool isBankRoleCrossContaminated(int role, int msb) noexcept {
    if (isDrumOrPercRole(role)) return msb == 121;
    if (role == 1 || (role >= 4 && role <= 8)) return msb == 120;
    return false;
}

bool scaleTickExact(uint64_t tick, uint16_t srcPpqn, int64_t& scaledOut) noexcept {
    if (srcPpqn == 0) return false;
    if (srcPpqn == static_cast<uint16_t>(kCanonicalPpqn)) {
        if (tick > static_cast<uint64_t>(kMaxStgTicks)) return false;
        scaledOut = static_cast<int64_t>(tick);
        return true;
    }
    if (tick > (std::numeric_limits<uint64_t>::max() / static_cast<uint64_t>(kCanonicalPpqn))) {
        return false;
    }
    const uint64_t prod = tick * static_cast<uint64_t>(kCanonicalPpqn);
    if ((prod % srcPpqn) != 0) {
        return false;
    }
    const uint64_t scaled = prod / srcPpqn;
    if (scaled > static_cast<uint64_t>(kMaxStgTicks)) {
        return false;
    }
    scaledOut = static_cast<int64_t>(scaled);
    return true;
}

bool parseKorgMarker(const std::string& marker, int& elementIndex, int& cvIndex) noexcept {
    if (!exporters::korg::isValidMarker(marker)) return false;
    if (marker == "br") {
        elementIndex = 11; // kElementMappings[11] = Break
        cvIndex = 1;
        return true;
    }
    if (marker.size() != 5) return false;
    const int number = marker[1] - '1';
    cvIndex = marker[4] - '0';
    switch (marker[0]) {
        case 'i': elementIndex = number; break;       // i1..i3 -> 0..2 (Intro1, Intro2, CountIn)
        case 'v': elementIndex = 3 + number; break;   // v1..v4 -> 3..6 (Var1..Var4)
        case 'f': elementIndex = 7 + number; break;   // f1..f4 -> 7..10 (Fill1..Fill4)
        case 'e': elementIndex = 12 + number; break;  // e1..e3 -> 12..14 (End1..End3)
        default: return false;
    }
    return elementIndex >= 0 && elementIndex < 15 && cvIndex >= 1 && cvIndex <= 6;
}

EventKind classifyControlChange(int controller) noexcept {
    if (controller == 64) return EventKind::Sustain;
    if (controller == 11) return EventKind::Expression;
    if (controller == 7 || controller == 10 || controller == 91 || controller == 93) return EventKind::Mix;
    return EventKind::ControlChange;
}

std::vector<std::string> defaultUnresolvedBlockers() {
    return {
        "CHORD_TABLE",
        "CV2..CV6",
        "NTT/Wrap/BassInv/GuitarMode",
        "Korg SysEx F0 42 7F/3F",
        "NF-12 hardware verification"
    };
}

std::vector<UnresolvedParam> defaultUnresolvedParams() {
    return {
        {"CHORD_TABLE", "style", "Native Pa5X CHORD_TABLE binary encoding is unresolved; left Unknown"},
        {"CV2..CV6", "style", "Native Pa5X multi-CV (CV2..CV6) placement and encoding are unresolved; only CV1 supported"},
        {"NTT", "style", "Native Pa5X NTT encoding in .stg is unresolved; left Unknown"},
        {"Wrap", "style", "Native Pa5X Wrap/HighKey encoding in .stg is unresolved; left Unknown"},
        {"BassInv", "style", "Native Pa5X Bass Inversion encoding in .stg is unresolved; left Unknown"},
        {"GuitarMode", "style", "Native Pa5X Guitar Mode encoding in .stg is unresolved; left Unknown"},
        {"KorgSysExSubtypes", "style", "Korg SysEx F0 42 7F/3F subtype semantics are unresolved; preserved opaque in template mode only"}
    };
}

void appendUniqueString(std::vector<std::string>& dst, const std::string& item) {
    if (item.empty()) return;
    if (std::find(dst.begin(), dst.end(), item) == dst.end()) {
        dst.push_back(item);
    }
}

void appendUniqueUnresolvedParam(std::vector<UnresolvedParam>& dst, const UnresolvedParam& item) {
    for (const auto& existing : dst) {
        if (existing.name == item.name && existing.scope == item.scope && existing.reason == item.reason) {
            return;
        }
    }
    dst.push_back(item);
}

std::string embedTemplateCompatibilityInManifestJson(
    const std::string& baseManifestJson,
    const std::string& templateCompatJson) {
    if (templateCompatJson.empty() || baseManifestJson.empty() || baseManifestJson.back() != '}') {
        return baseManifestJson;
    }
    return baseManifestJson.substr(0u, baseManifestJson.size() - 1u) +
           ",\"templateCompatibility\":" + templateCompatJson + "}";
}

BridgeError classifyTemplateAuditBridgeError(
    const StgTemplateCompatibilityReport& compat,
    StgValidationCode& valCodeOut) noexcept {
    valCodeOut = StgValidationCode::Ok;
    for (const auto& f : compat.findings) {
        if (f.verdict == StgCompatibilityVerdict::Compatible) {
            continue;
        }
        if (f.family == StgAssumptionFamily::EmbeddedResourcesAndHold &&
            f.reason.find("forbidden native sound artifact") != std::string::npos) {
            valCodeOut = StgValidationCode::UserBankRejected;
            return BridgeError::ForbiddenSoundArtifactDetected;
        }
    }
    for (const auto& f : compat.findings) {
        if (f.verdict == StgCompatibilityVerdict::Compatible) {
            continue;
        }
        if (f.family == StgAssumptionFamily::EmbeddedResourcesAndHold &&
            f.reason.find("NATIVE_SOUND_WRITE_HOLD") != std::string::npos) {
            valCodeOut = StgValidationCode::UserBankRejected;
            return BridgeError::UserBankRejected;
        }
    }
    for (const auto& f : compat.findings) {
        if (f.verdict == StgCompatibilityVerdict::Compatible) {
            continue;
        }
        if (f.family == StgAssumptionFamily::StageTempoSignature &&
            f.reason.find("TimeSignature") != std::string::npos) {
            return BridgeError::TemplateMeterMismatch;
        }
    }
    for (const auto& f : compat.findings) {
        if (f.verdict == StgCompatibilityVerdict::Compatible) {
            continue;
        }
        if (f.reason.find("missing required target track role") != std::string::npos ||
            f.reason.find("unpatched idle track") != std::string::npos ||
            f.reason.find("unpatched absent style element scene") != std::string::npos) {
            return BridgeError::TemplateCoverageMismatch;
        }
    }
    return BridgeError::TemplateCompatibilityBlocked;
}

void populateSummaryStats(const CanonicalStyle& style, BridgeSummary& summary) {
    summary.ppqn = style.ppqn;
    summary.tempoBpm = style.tempoBpm;
    summary.activeElementCount = 0;
    summary.activeTrackCount = 0;
    summary.totalNoteCount = 0;
    summary.totalControlEventCount = 0;
    summary.activeElementNames.clear();

    for (size_t i = 0; i < style.elements.size(); ++i) {
        const auto& el = style.elements[i];
        if (!el.present) continue;
        ++summary.activeElementCount;
        summary.activeElementNames.emplace_back(kElementMappings[i].name);
        for (const auto& cv : el.cvs) {
            summary.activeTrackCount += cv.tracks.size();
            for (const auto& track : cv.tracks) {
                for (const auto& ev : track.events) {
                    if (ev.kind == EventKind::Note) {
                        ++summary.totalNoteCount;
                    } else if (ev.kind == EventKind::ControlChange ||
                               ev.kind == EventKind::Sustain ||
                               ev.kind == EventKind::Expression ||
                               ev.kind == EventKind::Mix ||
                               ev.kind == EventKind::PitchBend) {
                        ++summary.totalControlEventCount;
                    }
                }
            }
        }
    }
}

void stampHonestEpistemicSummary(BridgeSummary& summary) {
    summary.epistemicLabel = kBridgeEpistemicLabel;
    summary.hardwareVerified = false;
    summary.l3Status = kBridgeL3Status;
    summary.nativeSoundWriteHoldActive = kBridgeNativeSoundWriteHoldActive;
    for (const auto& blocker : defaultUnresolvedBlockers()) {
        appendUniqueString(summary.unresolvedBlockers, blocker);
    }
    for (const auto& param : defaultUnresolvedParams()) {
        appendUniqueUnresolvedParam(summary.unresolvedParams, param);
    }
}

BridgeError mapStgBuildError(StgBuildError err) noexcept {
    switch (err) {
        case StgBuildError::None: return BridgeError::None;
        case StgBuildError::InvalidCanonicalStyle: return BridgeError::CanonicalValidationFailed;
        case StgBuildError::UnresolvedMultiCvNativeEncoding: return BridgeError::MultiCvUnresolved;
        case StgBuildError::UserBankRejected: return BridgeError::UserBankRejected;
        case StgBuildError::UnresolvedSoundSelection: return BridgeError::UnresolvedSoundSelection;
        case StgBuildError::UnsupportedEvent: return BridgeError::UnsupportedEvent;
        case StgBuildError::MissingTarget: return BridgeError::TemplateCoverageMismatch;
        case StgBuildError::InvalidTemplate: return BridgeError::StgBuildFailed;
        case StgBuildError::IncompatibleTemplate: return BridgeError::TemplateCompatibilityBlocked;
        case StgBuildError::ValidationFailed: return BridgeError::StgValidationFailed;
        case StgBuildError::StrictStructureRejected: return BridgeError::CanonicalValidationFailed;
    }
    return BridgeError::StgBuildFailed;
}

} // namespace

const char* bridgeErrorName(BridgeError error) noexcept {
    switch (error) {
        case BridgeError::None: return "None";
        case BridgeError::InvalidKorgStyle: return "InvalidKorgStyle";
        case BridgeError::InvalidMarker: return "InvalidMarker";
        case BridgeError::UnsupportedChannel: return "UnsupportedChannel";
        case BridgeError::NonIntegralBarLength: return "NonIntegralBarLength";
        case BridgeError::NonIntegralPpqnScaling: return "NonIntegralPpqnScaling";
        case BridgeError::MultiCvUnresolved: return "MultiCvUnresolved";
        case BridgeError::UserBankRejected: return "UserBankRejected";
        case BridgeError::UnresolvedSoundSelection: return "UnresolvedSoundSelection";
        case BridgeError::BankRoleCrossContamination: return "BankRoleCrossContamination";
        case BridgeError::MidClipBankSwitchRejected: return "MidClipBankSwitchRejected";
        case BridgeError::UnsupportedEvent: return "UnsupportedEvent";
        case BridgeError::CanonicalValidationFailed: return "CanonicalValidationFailed";
        case BridgeError::TemplateCoverageMismatch: return "TemplateCoverageMismatch";
        case BridgeError::TemplateMeterMismatch: return "TemplateMeterMismatch";
        case BridgeError::TemplateCompatibilityBlocked: return "TemplateCompatibilityBlocked";
        case BridgeError::StgBuildFailed: return "StgBuildFailed";
        case BridgeError::StgValidationFailed: return "StgValidationFailed";
        case BridgeError::ForbiddenSoundArtifactDetected: return "ForbiddenSoundArtifactDetected";
    }
    return "Unknown";
}

StgValidationResult validateStgBytes(const std::string& bytes) {
    // NATIVE_SOUND_WRITE_HOLD (User-bank rejection + forbidden artifact scan) is unconditionally
    // enforced inside validateNativeStg() and cannot be disabled.
    StgValidationResult base = validateNativeStg(bytes, /*enforceNativeSoundWriteHold=*/true);
    if (!base.ok()) {
        base.error = sanitizeDiagnosticText(base.error, 320u);
        return base;
    }
    return base;
}

CanonicalBridgeResult buildCanonicalStyleFromKorgStyle(
    const KorgStyle& korgStyle,
    const MapReport& report,
    const CanonicalBridgeOptions& options) {
    CanonicalBridgeResult out;
    out.unresolvedParams = defaultUnresolvedParams();

    auto fail = [&](BridgeError err, std::string msg) {
        out.error = err;
        out.message = std::move(msg);
        out.canonicalStyle = CanonicalStyle{};
        return out;
    };

    if (korgStyle.ppqn == 0 || korgStyle.ppqn > 0x7FFF) {
        return fail(BridgeError::InvalidKorgStyle,
                    "invalid KorgStyle PPQN: " + std::to_string(korgStyle.ppqn));
    }
    if (options.require384Ppqn && korgStyle.ppqn != kCanonicalPpqn) {
        return fail(BridgeError::InvalidKorgStyle,
                    "expected 384 PPQN for CCR-06 canonical bridge, got " + std::to_string(korgStyle.ppqn));
    }
    if (korgStyle.mpqn == 0 || korgStyle.mpqn > 0xFFFFFF) {
        return fail(BridgeError::InvalidKorgStyle, "missing or out-of-range KorgStyle tempo (mpqn)");
    }
    const double tempoBpm = 60000000.0 / static_cast<double>(korgStyle.mpqn);
    if (!std::isfinite(tempoBpm) || tempoBpm < 4.0 || tempoBpm > 1000.0) {
        return fail(BridgeError::InvalidKorgStyle, "tempo BPM outside canonical range [4, 1000]");
    }
    if (korgStyle.elements.empty()) {
        return fail(BridgeError::InvalidKorgStyle, "KorgStyle contains no elements");
    }

    CanonicalStyle canonical;
    canonical.schemaVersion = 1;
    canonical.identity = options.identity.empty() ? "CCR-06 Translated Style" : options.identity;
    canonical.provenance = options.provenance.empty() ? "REFERENCE_TRANSLATOR_V1" : options.provenance;
    canonical.source = options.source;
    canonical.tempoBpm = tempoBpm;
    canonical.ppqn = kCanonicalPpqn;
    canonical.hardwareVerified = false;
    canonical.l3Status = kBridgeL3Status;
    canonical.epistemicLabel = "STRUCTURALLY_VALID_UNVERIFIED_ON_PA5X";

    // Build quick lookup tables from MapReport for non-authoritative metadata enrichment.
    std::map<uint8_t, const exporters::korg::TrackRow*> reportTrackByKorgCh;
    for (const auto& row : report.tracks) {
        if (row.korg_ch >= exporters::korg::kBassCh && row.korg_ch <= 15) {
            reportTrackByKorgCh.emplace(row.korg_ch, &row);
        }
    }
    std::map<std::string, const exporters::korg::ElementCvEntry*> reportCvByMarker;
    for (const auto& entry : report.element_cv_entries) {
        if (!entry.marker.empty()) {
            reportCvByMarker.emplace(entry.marker, &entry);
        }
    }

    std::set<std::string> seenMarkers;
    bool hasDefaultMeter = false;
    bool defaultMeterFromVar1 = false;
    size_t totalActiveTracks = 0;

    for (const auto& src : korgStyle.elements) {
        int elementIndex = -1;
        int cvIndex = 1;
        if (!parseKorgMarker(src.marker, elementIndex, cvIndex)) {
            return fail(BridgeError::InvalidMarker, "invalid Korg element marker: '" + src.marker + "'");
        }
        if (!seenMarkers.insert(src.marker).second) {
            return fail(BridgeError::InvalidMarker, "duplicate Korg element marker: '" + src.marker + "'");
        }
        if (cvIndex != 1) {
            appendUniqueUnresolvedParam(
                out.unresolvedParams,
                {"CV2..CV6", src.marker,
                 "multi-CV element '" + src.marker + "' cannot be flattened or silently dropped; native encoding unresolved"});
            if (options.rejectMultiCv) {
                return fail(BridgeError::MultiCvUnresolved,
                            "multi-CV marker '" + src.marker + "' rejected fail-closed (native CV2..CV6 encoding unresolved)");
            }
        }

        if (src.num == 0 || !isPowerOfTwoMeterDen(src.den)) {
            return fail(BridgeError::InvalidKorgStyle,
                        "element '" + src.marker + "' has invalid time signature");
        }

        // P2-1: Enforce exact lossless integer scaling to 384 PPQN (never floor fractional lengths).
        int64_t scaledLengthSigned = 0;
        if (!scaleTickExact(src.length, korgStyle.ppqn, scaledLengthSigned)) {
            return fail(BridgeError::NonIntegralPpqnScaling,
                        "element '" + src.marker + "' length " + std::to_string(src.length) +
                            " at " + std::to_string(korgStyle.ppqn) +
                            " PPQN is not losslessly representable at 384 PPQN");
        }
        const uint64_t scaledLength = static_cast<uint64_t>(scaledLengthSigned);
        const uint64_t barNumerator = static_cast<uint64_t>(src.num) * 4ull * static_cast<uint64_t>(kCanonicalPpqn);
        if (scaledLength == 0 || scaledLength > static_cast<uint64_t>(kMaxStgTicks) ||
            (barNumerator % src.den) != 0) {
            return fail(BridgeError::NonIntegralBarLength,
                        "element '" + src.marker + "' has invalid or out-of-range length");
        }
        const uint64_t barTicks = barNumerator / src.den;
        if (barTicks == 0 || (scaledLength % barTicks) != 0) {
            return fail(BridgeError::NonIntegralBarLength,
                        "element '" + src.marker + "' length is not an integral number of bars at 384 PPQN");
        }

        auto& el = canonical.elements[static_cast<size_t>(elementIndex)];
        if (el.present) {
            if (el.loopEnd != scaledLengthSigned ||
                el.meter.numerator != src.num ||
                el.meter.denominator != src.den) {
                return fail(BridgeError::InvalidKorgStyle,
                            "element '" + src.marker + "' conflicts with existing element meter/length");
            }
        } else {
            el.present = true;
            el.meter = {src.num, src.den};
            el.bars = static_cast<int>(scaledLength / barTicks);
            el.loopStart = 0;
            el.loopEnd = scaledLengthSigned;
            el.loop = (elementIndex >= 3 && elementIndex <= 6); // Var1..Var4 loop; others one-shot
            el.oneShot = !el.loop;
        }

        if (!hasDefaultMeter || (elementIndex == 3 && !defaultMeterFromVar1)) {
            canonical.defaultMeter = el.meter;
            hasDefaultMeter = true;
            if (elementIndex == 3) defaultMeterFromVar1 = true;
        }

        CanonicalCv cv;
        cv.cvIndex = cvIndex;
        cv.referenceRoot = 0;
        cv.referenceChord = "Major7";
        cv.applicabilityState = Knowledge::Unknown;
        cv.applicabilityMask = 0;
        cv.chordTableState = Knowledge::Unknown;
        if (const auto cvIt = reportCvByMarker.find(src.marker);
            cvIt != reportCvByMarker.end() && !cvIt->second->target_key_chord.empty() &&
            cvIt->second->target_key_chord.size() <= 4096) {
            cv.referenceChord = cvIt->second->target_key_chord;
        }

        struct ChannelState {
            CanonicalTrack track;
            unsigned selectMask = 0; // bit0=CC0, bit1=CC32, bit2=PC
            int runningMsb = -1;
            int runningLsb = -1;
            bool hasMusicalEvents = false;
        };
        std::map<int, ChannelState> channels; // key: 1-based MIDI channel 9..16
        std::map<std::pair<int, int>, std::pair<int64_t, int>> activeNotes;

        uint32_t prevTick = 0;
        bool hasPrevTick = false;

        for (const auto& ev : src.events) {
            const uint8_t kind = ev.status & 0xF0u;
            const uint8_t ch0 = ev.status & 0x0Fu;
            const int ch1 = static_cast<int>(ch0) + 1;

            if (kind < 0x80u || kind == 0xF0u) {
                return fail(BridgeError::UnsupportedEvent,
                            "element '" + src.marker + "' contains non-channel-voice status");
            }
            if (ch1 < 9 || ch1 > 16) {
                return fail(BridgeError::UnsupportedChannel,
                            "element '" + src.marker + "' uses MIDI channel " + std::to_string(ch1) +
                                " outside Pa5X style channels 9..16");
            }
            if (hasPrevTick && ev.tick < prevTick) {
                return fail(BridgeError::InvalidKorgStyle,
                            "element '" + src.marker + "' events are not sorted by tick");
            }
            hasPrevTick = true;
            prevTick = ev.tick;

            if (ev.tick >= src.length) {
                return fail(BridgeError::InvalidKorgStyle,
                            "element '" + src.marker + "' has event at or after element end");
            }

            // P2-1: Every event tick MUST scale losslessly to an exact integer tick at 384 PPQN.
            int64_t scaledTick = 0;
            if (!scaleTickExact(ev.tick, korgStyle.ppqn, scaledTick)) {
                return fail(BridgeError::NonIntegralPpqnScaling,
                            "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                " event tick " + std::to_string(ev.tick) + " at " +
                                std::to_string(korgStyle.ppqn) +
                                " PPQN is not losslessly representable at 384 PPQN");
            }

            auto& chState = channels[ch1];
            chState.track.role = ch1 - 8; // ch9..16 -> role 1..8 (Bass, Drum, Perc, Acc1..Acc5)

            if (kind == 0xB0u) {
                if (ev.d1 == 0u || ev.d1 == 32u) {
                    if (ev.d2 > 127u) {
                        return fail(BridgeError::UnresolvedSoundSelection,
                                    "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                        " has out-of-range bank select byte");
                    }
                    if (ev.d1 == 0u) chState.runningMsb = static_cast<int>(ev.d2);
                    else chState.runningLsb = static_cast<int>(ev.d2);

                    if (ev.tick != 0u) {
                        const bool userBankMidClip = isUserBankAddress(chState.runningMsb, chState.runningLsb);
                        return fail(BridgeError::MidClipBankSwitchRejected,
                                    "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                        (userBankMidClip
                                             ? " rejected: mid-clip User-bank CC0/CC32 switch violates NATIVE_SOUND_WRITE_HOLD"
                                             : " rejected: mid-clip CC0/CC32 bank switch is unsupported"));
                    }
                    if ((chState.selectMask & 4u) != 0u) {
                        return fail(BridgeError::MidClipBankSwitchRejected,
                                    "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                        " rejected: CC0/CC32 bank select after Program Change");
                    }
                    if (ev.d1 == 0u) {
                        if ((chState.selectMask & 1u) != 0u && chState.track.sound.bankMsb != static_cast<int>(ev.d2)) {
                            return fail(BridgeError::MidClipBankSwitchRejected,
                                        "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                            " rejected: conflicting tick-0 CC0 bank MSB");
                        }
                        chState.track.sound.bankMsb = static_cast<int>(ev.d2);
                        chState.selectMask |= 1u;
                    } else {
                        if ((chState.selectMask & 2u) != 0u && chState.track.sound.bankLsb != static_cast<int>(ev.d2)) {
                            return fail(BridgeError::MidClipBankSwitchRejected,
                                        "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                            " rejected: conflicting tick-0 CC32 bank LSB");
                        }
                        chState.track.sound.bankLsb = static_cast<int>(ev.d2);
                        chState.selectMask |= 2u;
                    }
                } else {
                    if (ev.d1 > 127u || ev.d2 > 127u) {
                        return fail(BridgeError::UnsupportedEvent,
                                    "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                        " has CC byte > 127");
                    }
                    CanonicalEvent ccEv;
                    ccEv.kind = classifyControlChange(static_cast<int>(ev.d1));
                    ccEv.tick = scaledTick;
                    ccEv.channel = ch1;
                    ccEv.controller = static_cast<int>(ev.d1);
                    ccEv.value = static_cast<int>(ev.d2);
                    chState.track.events.push_back(std::move(ccEv));
                    chState.hasMusicalEvents = true;
                }
            } else if (kind == 0xC0u) {
                if (ev.d1 > 127u) {
                    return fail(BridgeError::UnresolvedSoundSelection,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " has out-of-range Program Change > 127");
                }
                if (ev.tick != 0u) {
                    return fail(BridgeError::MidClipBankSwitchRejected,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " rejected: mid-clip Program Change is unsupported");
                }
                if ((chState.selectMask & 4u) != 0u) {
                    return fail(BridgeError::MidClipBankSwitchRejected,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " rejected: duplicate tick-0 Program Change");
                }
                if ((chState.selectMask & 3u) != 3u) {
                    return fail(BridgeError::UnresolvedSoundSelection,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " rejected: Program Change without complete tick-0 CC0/CC32 bank select");
                }
                chState.track.sound.program = static_cast<int>(ev.d1);
                chState.selectMask |= 4u;
            } else if (kind == 0x90u && ev.d2 > 0u) {
                if (ev.d1 > 127u || ev.d2 > 127u) {
                    return fail(BridgeError::UnsupportedEvent,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " has NoteOn byte > 127");
                }
                if (exporters::korg::isChordDriven(ch0) && ev.d1 <= exporters::korg::kChordEventNoteMax) {
                    return fail(BridgeError::InvalidKorgStyle,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " contains chord-event note pitch 0..11 on chord-driven track");
                }
                const auto key = std::make_pair(ch1, static_cast<int>(ev.d1));
                if (!activeNotes.emplace(key, std::make_pair(scaledTick, static_cast<int>(ev.d2))).second) {
                    return fail(BridgeError::UnsupportedEvent,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " contains overlapping same-pitch note");
                }
            } else if (kind == 0x80u || (kind == 0x90u && ev.d2 == 0u)) {
                if (ev.d1 > 127u) {
                    return fail(BridgeError::UnsupportedEvent,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " has NoteOff pitch > 127");
                }
                const auto key = std::make_pair(ch1, static_cast<int>(ev.d1));
                const auto it = activeNotes.find(key);
                if (it == activeNotes.end()) {
                    return fail(BridgeError::UnsupportedEvent,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " contains unmatched NoteOff");
                }
                const int64_t duration = scaledTick - it->second.first;
                if (duration <= 0) {
                    return fail(BridgeError::UnsupportedEvent,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " contains non-positive note duration");
                }
                CanonicalEvent noteEv;
                noteEv.kind = EventKind::Note;
                noteEv.tick = it->second.first;
                noteEv.duration = duration;
                noteEv.channel = ch1;
                noteEv.pitch = static_cast<int>(ev.d1);
                noteEv.velocity = it->second.second;
                chState.track.events.push_back(std::move(noteEv));
                chState.hasMusicalEvents = true;
                activeNotes.erase(it);
            } else if (kind == 0xE0u) {
                if (ev.d1 > 127u || ev.d2 > 127u) {
                    return fail(BridgeError::UnsupportedEvent,
                                "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                    " has PitchBend byte > 127");
                }
                CanonicalEvent bendEv;
                bendEv.kind = EventKind::PitchBend;
                bendEv.tick = scaledTick;
                bendEv.channel = ch1;
                bendEv.value = static_cast<int>(ev.d1) | (static_cast<int>(ev.d2) << 7);
                chState.track.events.push_back(std::move(bendEv));
                chState.hasMusicalEvents = true;
            } else {
                return fail(BridgeError::UnsupportedEvent,
                            "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                " contains unsupported MIDI status " + std::to_string(kind));
            }
        }

        if (!activeNotes.empty()) {
            return fail(BridgeError::UnsupportedEvent,
                        "element '" + src.marker + "' contains unclosed note(s)");
        }

        bool anyMusicalTrack = false;
        for (const auto& [ch1, st] : channels) {
            (void)ch1;
            if (st.hasMusicalEvents) {
                anyMusicalTrack = true;
                break;
            }
        }

        for (auto& [ch1, st] : channels) {
            auto& snd = st.track.sound;

            // Unconditionally enforce NATIVE_SOUND_WRITE_HOLD (even if Program Change was omitted).
            if (isUserBankAddress(st.runningMsb, st.runningLsb)) {
                return fail(BridgeError::UserBankRejected,
                            "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                " rejected under NATIVE_SOUND_WRITE_HOLD (User bank MSB=" +
                                std::to_string(st.runningMsb) + " LSB=" + std::to_string(st.runningLsb) + ")");
            }

            if (st.selectMask != 7u || !isMidiByte(snd.bankMsb) || !isMidiByte(snd.bankLsb) || !isMidiByte(snd.program)) {
                return fail(BridgeError::UnresolvedSoundSelection,
                            "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                " rejected: incomplete or out-of-range tick-0 bank/program selection");
            }

            const bool userBank = isUserBankAddress(snd.bankMsb, snd.bankLsb);
            if (userBank) {
                return fail(BridgeError::UserBankRejected,
                            "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                " rejected under NATIVE_SOUND_WRITE_HOLD (User bank MSB=" +
                                std::to_string(snd.bankMsb) + " LSB=" + std::to_string(snd.bankLsb) + ")");
            }

            if (options.rejectBankRoleMismatch && isBankRoleCrossContaminated(st.track.role, snd.bankMsb)) {
                return fail(BridgeError::BankRoleCrossContamination,
                            "element '" + src.marker + "' ch" + std::to_string(ch1) +
                                " (role " + std::to_string(st.track.role) +
                                ") rejected: Drum/Melodic bank cross-contamination (MSB=" +
                                std::to_string(snd.bankMsb) + ")");
            }

            snd.selectionKnown = true;
            snd.isUserBank = false;

            const uint8_t ch0 = static_cast<uint8_t>(ch1 - 1);
            if (const auto rit = reportTrackByKorgCh.find(ch0); rit != reportTrackByKorgCh.end()) {
                const auto* row = rit->second;
                if (row->target_msb == snd.bankMsb && row->target_lsb == snd.bankLsb && row->target_pc == snd.program) {
                    if (!row->target_sound_name.empty() && row->target_sound_name.size() <= 4096) {
                        snd.soundLabel = row->target_sound_name;
                    }
                    if (!row->target_epistemic_tag.empty() && row->target_epistemic_tag.size() <= 4096) {
                        snd.mappingConfidence = row->target_epistemic_tag;
                    } else if (!row->match_status.empty() && row->match_status.size() <= 4096) {
                        snd.mappingConfidence = row->match_status;
                    }
                }
            }
            if (snd.soundLabel.empty()) {
                snd.soundLabel = "MSB=" + std::to_string(snd.bankMsb) +
                                 ",LSB=" + std::to_string(snd.bankLsb) +
                                 ",PC=" + std::to_string(snd.program);
            }
            if (snd.mappingConfidence.empty()) {
                snd.mappingConfidence = "tick0_korg_smf_select";
            }

            std::stable_sort(st.track.events.begin(), st.track.events.end(),
                             [](const CanonicalEvent& a, const CanonicalEvent& b) {
                                 return a.tick < b.tick;
                             });

            if (options.includeSilentTracks || st.hasMusicalEvents || !anyMusicalTrack) {
                cv.tracks.push_back(std::move(st.track));
                ++totalActiveTracks;
            }
        }

        el.cvs.push_back(std::move(cv));
    }

    // Independent structural validation of KorgStyle.
    const auto korgIssues = exporters::korg::validate(korgStyle);
    if (!korgIssues.empty()) {
        return fail(BridgeError::InvalidKorgStyle, korgIssues.front());
    }

    if (totalActiveTracks == 0) {
        return fail(BridgeError::InvalidKorgStyle, "KorgStyle contains no active style tracks");
    }

    canonical.diagnostics = {
        options.source == SourceKind::AimtInferred
            ? "CCR-06 bridge: AIMT_BEAT_GRID_INFERRED KorgStyle -> CanonicalStyle at 384 PPQN"
            : "CCR-06 bridge: REFERENCE_TRANSLATOR_V1 KorgStyle -> CanonicalStyle at 384 PPQN",
        "Unresolved native fields retained as Unknown: CHORD_TABLE, CV2..CV6, NTT, Wrap, BassInv, GuitarMode, KorgSysExSubtypes",
        "Epistemic status: STRUCTURALLY VALID - NOT VERIFIED ON A PA5X (hardwareVerified=false, l3Status=NOT_TESTED)",
        "NATIVE_SOUND_WRITE_HOLD=ACTIVE (User-bank MSB 120/121 LSB 64..75 rejected fail-closed)"
    };
    if (report.sound_match_stats.unresolved > 0) {
        canonical.diagnostics.push_back(
            "MapReport reported " + std::to_string(report.sound_match_stats.unresolved) + " unresolved track match(es)");
    }

    const auto canonErrors = validateCanonicalStyle(canonical);
    if (!canonErrors.empty()) {
        return fail(BridgeError::CanonicalValidationFailed, canonErrors.front());
    }

    out.diagnostics = canonical.diagnostics;
    out.canonicalStyle = std::move(canonical);
    out.error = BridgeError::None;
    out.message.clear();
    return out;
}

NativeStgBridgeResult exportCanonicalStyleToNativeStg(
    const CanonicalStyle& canonicalStyle,
    const NativeStgBridgeOptions& options) {
    NativeStgBridgeResult out;
    out.summary.emitMode = options.templateBytes.empty()
                               ? NativeStgEmitMode::StructuralBuilder
                               : NativeStgEmitMode::TemplatePatcher;
    stampHonestEpistemicSummary(out.summary);
    out.canonicalStyle = canonicalStyle;
    out.resourceManifest = resolveResourceDependencies(canonicalStyle, options.readOnlyInventory);
    out.resourceManifestJson = formatManifestJson(out.resourceManifest);
    out.resourceManifestText = formatManifestText(out.resourceManifest);

    auto fail = [&](BridgeError err, std::string msg, StgValidationCode valCode = StgValidationCode::Ok) {
        out.error = err;
        out.message = sanitizeDiagnosticText(msg, 512u);
        out.validationCode = valCode;
        out.stgBytes.clear();
        out.diagnosticSmfBytes.clear();
        return out;
    };

    // Fail-closed preflight checks on CanonicalStyle before emitting any .stg bytes.
    size_t activeElements = 0;
    size_t activeTracks = 0;
    for (size_t i = 0; i < canonicalStyle.elements.size(); ++i) {
        const auto& el = canonicalStyle.elements[i];
        if (!el.present) continue;
        ++activeElements;

        const std::string elName = kElementMappings[i].name;
        if (el.cvs.size() > 1 || (!el.cvs.empty() && el.cvs[0].cvIndex != 1)) {
            appendUniqueUnresolvedParam(
                out.summary.unresolvedParams,
                {"CV2..CV6", elName,
                 "multi-CV element '" + elName + "' rejected fail-closed; native CV2..CV6 encoding unresolved"});
            return fail(BridgeError::MultiCvUnresolved,
                        "element '" + elName + "' contains unsupported CV2..CV6 (native multi-CV encoding unresolved)");
        }
        if (el.cvs.empty()) {
            return fail(BridgeError::CanonicalValidationFailed,
                        "present element '" + elName + "' has no CVs");
        }

        for (const auto& track : el.cvs[0].tracks) {
            ++activeTracks;
            const auto& snd = track.sound;
            const bool userBank = snd.isUserBank || isUserBankAddress(snd.bankMsb, snd.bankLsb);
            // NATIVE_SOUND_WRITE_HOLD is strictly mandatory and non-disableable.
            if (userBank) {
                return fail(BridgeError::UserBankRejected,
                            "element '" + elName + "' role " + std::to_string(track.role) +
                                " rejected under NATIVE_SOUND_WRITE_HOLD (User bank or isUserBank=true)");
            }
            if (!snd.selectionKnown || !isMidiByte(snd.bankMsb) || !isMidiByte(snd.bankLsb) || !isMidiByte(snd.program)) {
                return fail(BridgeError::UnresolvedSoundSelection,
                            "element '" + elName + "' role " + std::to_string(track.role) +
                                " rejected: unknown or out-of-range bank/program selection");
            }
            if (options.canonical.rejectBankRoleMismatch && isBankRoleCrossContaminated(track.role, snd.bankMsb)) {
                return fail(BridgeError::BankRoleCrossContamination,
                            "element '" + elName + "' role " + std::to_string(track.role) +
                                " rejected: Drum/Melodic bank cross-contamination (MSB=" +
                                std::to_string(snd.bankMsb) + ")");
            }
            for (const auto& ev : track.events) {
                const bool isCcKind =
                    ev.kind == EventKind::ControlChange ||
                    ev.kind == EventKind::Sustain ||
                    ev.kind == EventKind::Expression ||
                    ev.kind == EventKind::Mix;
                if (isCcKind && (ev.controller == 0 || ev.controller == 32)) {
                    return fail(BridgeError::MidClipBankSwitchRejected,
                                "element '" + elName + "' role " + std::to_string(track.role) +
                                    " rejected: in-clip CC0/CC32 bank switch event");
                }
            }
        }
    }

    if (activeElements == 0 || activeTracks == 0) {
        return fail(BridgeError::CanonicalValidationFailed,
                    "CanonicalStyle has no active elements or tracks to emit");
    }

    const auto canonErrors = validateCanonicalStyle(canonicalStyle);
    if (!canonErrors.empty()) {
        return fail(BridgeError::CanonicalValidationFailed, canonErrors.front());
    }

    // NF-09 unified preflight: enforce NF-06 resource dependency resolution and normalize
    // valid factory/GM2 sounds BEFORE template compatibility checks and native .stg emission.
    if (!out.resourceManifest.canEmitNativeStg) {
        if (out.resourceManifest.blockedUserBankCount > 0) {
            return fail(BridgeError::UserBankRejected,
                        "NF-06 resource resolution rejected under NATIVE_SOUND_WRITE_HOLD (" +
                            std::to_string(out.resourceManifest.blockedUserBankCount) + " User-bank track(s))");
        }
        return fail(BridgeError::UnresolvedSoundSelection,
                    "NF-06 resource resolution rejected invalid or unsupported sound selection (" +
                        std::to_string(out.resourceManifest.invalidCount) + " invalid track(s))");
    }

    CanonicalStyle resolvedStyle = canonicalStyle;
    if (!applyResolvedFactorySounds(resolvedStyle, out.resourceManifest)) {
        if (out.resourceManifest.blockedUserBankCount > 0) {
            return fail(BridgeError::UserBankRejected,
                        "NF-06 applyResolvedFactorySounds rejected User-bank track under NATIVE_SOUND_WRITE_HOLD");
        }
        return fail(BridgeError::UnresolvedSoundSelection,
                    "NF-06 applyResolvedFactorySounds failed to normalize factory/GM2 sound selections");
    }

    const auto resolvedCanonErrors = validateCanonicalStyle(resolvedStyle);
    if (!resolvedCanonErrors.empty()) {
        return fail(BridgeError::CanonicalValidationFailed, resolvedCanonErrors.front());
    }
    out.canonicalStyle = resolvedStyle;

    StgBuildResult buildRes;
    StgValidationResult validation;
    bool postEmitValidated = false;

    if (!options.templateBytes.empty()) {
        auto audited = detail::validateAndAuditStgTemplate(options.templateBytes, resolvedStyle);
        out.templateCompatibility = audited.compatibility();
        out.templateCompatibilityJson = formatTemplateCompatibilityJson(out.templateCompatibility);
        out.templateCompatibilityText = formatTemplateCompatibilityText(out.templateCompatibility);
        out.resourceManifestJson =
            embedTemplateCompatibilityInManifestJson(out.resourceManifestJson, out.templateCompatibilityJson);
        out.resourceManifestText = out.resourceManifestJson + "\n";

        if (!audited.baseValidation().ok()) {
            const StgValidationResult& preVal = audited.baseValidation();
            BridgeError tmplErr = BridgeError::StgBuildFailed;
            if (preVal.code == StgValidationCode::UserBankRejected) {
                tmplErr = (preVal.error.find("forbidden native sound artifact") != std::string::npos)
                              ? BridgeError::ForbiddenSoundArtifactDetected
                              : BridgeError::UserBankRejected;
            }
            return fail(tmplErr, "template failed HOLD/structural validation: " + preVal.error, preVal.code);
        }

        if (!out.templateCompatibility.compatible) {
            StgValidationCode tmplValCode = StgValidationCode::Ok;
            const BridgeError tmplErr = classifyTemplateAuditBridgeError(out.templateCompatibility, tmplValCode);
            std::string tmplMsg =
                "template failed NF-12A compatibility audit: " +
                formatTemplateCompatibilityOneLineSummary(out.templateCompatibility);
            if (!out.templateCompatibility.blockingReasons.empty()) {
                tmplMsg += " — " + out.templateCompatibility.blockingReasons.front();
            }
            return fail(tmplErr, std::move(tmplMsg), tmplValCode);
        }

        // Reuse the single validated+audited RootTree with strict fail-closed patching and
        // unconditional post-emission validation (eliminates redundant re-parse/re-scan passes).
        buildRes = detail::patchAuditedStgTemplate(
            options.templateBytes, std::move(audited), resolvedStyle, validation, postEmitValidated);
    } else {
        buildRes = detail::buildStructuralStgValidated(resolvedStyle, validation, postEmitValidated);
    }

    if (postEmitValidated && !validation.ok()) {
        BridgeError err = BridgeError::StgValidationFailed;
        if (validation.code == StgValidationCode::UserBankRejected) {
            err = (validation.error.find("forbidden native sound artifact") != std::string::npos)
                      ? BridgeError::ForbiddenSoundArtifactDetected
                      : BridgeError::UserBankRejected;
        }
        return fail(err, validation.error, validation.code);
    }

    if (!buildRes.ok()) {
        return fail(mapStgBuildError(buildRes.error),
                    buildRes.message.empty() ? "native .stg emission failed" : buildRes.message);
    }

    // Mandatory independent post-emission NF-07 + unconditional HOLD validation before returning ok=true.
    if (!postEmitValidated) {
        validation = validateStgBytes(buildRes.bytes);
        if (!validation.ok()) {
            BridgeError err = BridgeError::StgValidationFailed;
            if (validation.code == StgValidationCode::UserBankRejected) {
                err = (validation.error.find("forbidden native sound artifact") != std::string::npos)
                          ? BridgeError::ForbiddenSoundArtifactDetected
                          : BridgeError::UserBankRejected;
            }
            return fail(err, validation.error, validation.code);
        }
    }

    out.error = BridgeError::None;
    out.message.clear();
    out.validationCode = validation.code;
    out.stgBytes = std::move(buildRes.bytes);
    populateSummaryStats(resolvedStyle, out.summary);
    for (const auto& blocker : buildRes.unresolvedBlockers) {
        appendUniqueString(out.summary.unresolvedBlockers, blocker);
    }
    out.diagnostics = resolvedStyle.diagnostics;
    appendUniqueString(
        out.diagnostics,
        "NF-06 resource resolution: totalActiveTracks=" + std::to_string(out.resourceManifest.totalActiveTracks) +
            " factoryCatalog=" + std::to_string(out.resourceManifest.factoryCatalogCount) +
            " gm2Fallback=" + std::to_string(out.resourceManifest.gm2FallbackCount) +
            " blockedUserBank=" + std::to_string(out.resourceManifest.blockedUserBankCount) +
            " invalid=" + std::to_string(out.resourceManifest.invalidCount));
    if (out.templateCompatibility.audited) {
        appendUniqueString(
            out.diagnostics,
            "NF-12A template compatibility: " + formatTemplateCompatibilityOneLineSummary(out.templateCompatibility));
    }
    for (auto& d : out.diagnostics) {
        d = sanitizeDiagnosticText(d, 512u);
    }
    return out;
}

NativeStgBridgeResult exportKorgStyleToNativeStg(
    const KorgStyle& korgStyle,
    const MapReport& report,
    const NativeStgBridgeOptions& options) {
    CanonicalBridgeResult canonRes = buildCanonicalStyleFromKorgStyle(korgStyle, report, options.canonical);
    if (!canonRes.ok()) {
        NativeStgBridgeResult failed;
        failed.error = canonRes.error;
        failed.message = canonRes.message;
        failed.summary.emitMode = options.templateBytes.empty()
                                      ? NativeStgEmitMode::StructuralBuilder
                                      : NativeStgEmitMode::TemplatePatcher;
        stampHonestEpistemicSummary(failed.summary);
        for (const auto& up : canonRes.unresolvedParams) {
            appendUniqueUnresolvedParam(failed.summary.unresolvedParams, up);
        }
        failed.diagnostics = canonRes.diagnostics;
        failed.resourceManifestJson = formatManifestJson(failed.resourceManifest);
        failed.resourceManifestText = formatManifestText(failed.resourceManifest);
        failed.stgBytes.clear();
        return failed;
    }

    NativeStgBridgeResult out = exportCanonicalStyleToNativeStg(canonRes.canonicalStyle, options);
    for (const auto& up : canonRes.unresolvedParams) {
        appendUniqueUnresolvedParam(out.summary.unresolvedParams, up);
    }
    for (const auto& diag : canonRes.diagnostics) {
        appendUniqueString(out.diagnostics, diag);
    }

    if (out.ok() && options.emitDiagnosticSmf) {
        auto smfRes = exporters::korg::write(korgStyle);
        if (smfRes.ok) {
            out.diagnosticSmfBytes = std::move(smfRes.bytes);
        } else {
            appendUniqueString(out.diagnostics, "Diagnostic SMF serialization skipped: " + smfRes.error);
        }
    }

    return out;
}

} // namespace ai_arranger::media::panative
