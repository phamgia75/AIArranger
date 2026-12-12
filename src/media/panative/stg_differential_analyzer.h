#pragma once

#include "media/panative/stg_validator.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ai_arranger::media::panative {

inline constexpr const char* kStgDiffSchemaVersion = "aiarranger-nf12a-stg-diff/1";
inline constexpr const char* kStgDiffEvidenceEncoding = "bijective-percent-v1";
inline constexpr const char* kStgDiffEpistemicLabel = "NF-12A DIFFERENTIAL EVIDENCE ONLY";
inline constexpr const char* kStgDiffL3Status = "NOT_TESTED";
inline constexpr bool kStgDiffHardwareVerified = false;
inline constexpr bool kStgDiffNativeSoundWriteHoldActive = true;

// Explicit adversarial bounds (fail closed through MIDI_PARSE_FAILED or bounded reporting).
inline constexpr size_t kMaxChannelEventsPerLeaf = 500000;
inline constexpr size_t kMaxMetaEventsPerLeaf = 250000;
inline constexpr size_t kMaxSysexEventsPerLeaf = 65536;
inline constexpr size_t kMaxSelectEventsPerLeaf = 4096;
inline constexpr size_t kMaxTotalChannelEventsPerSide = 2000000;
inline constexpr size_t kMaxTotalMetaEventsPerSide = 500000;
inline constexpr size_t kMaxTotalSysexEventsPerSide = 131072;
inline constexpr size_t kMaxTotalSelectEventsPerSide = 250000;
inline constexpr size_t kMaxResourceRefDeltas = 4096;
inline constexpr size_t kMaxHygieneViolationsStored = 256;

struct StgDiffOptions {
    std::string pairLabel = "unnamed-pair";
    std::string changedProperty;
    std::string baselineLabel = "baseline.stg";
    std::string variantLabel = "variant.stg";
    // Caller-supplied hypotheses only; the analyzer NEVER infers or auto-populates hypotheses.
    std::vector<std::string> engineeringHypotheses;
};

// Dimension 1: RootTree structural diff
struct RootTreeNodeDelta {
    std::string path;
    std::string changeKind; // "added", "removed", "reordered", "kind_changed", "bytes_changed", "bytes_and_order_changed"
    std::string baselineKind;
    std::string variantKind;
    int baselineSiblingIndex = -1;
    int variantSiblingIndex = -1;
    size_t baselineByteSize = 0;
    size_t variantByteSize = 0;
    std::string baselineSha256;
    std::string variantSha256;
};

struct RootTreeDiff {
    size_t baselineNodeCount = 0;
    size_t variantNodeCount = 0;
    size_t baselineByteSize = 0;
    size_t variantByteSize = 0;
    std::string baselineSha256;
    std::string variantSha256;
    std::vector<RootTreeNodeDelta> deltas;
};

// Dimension 2: Semantic XML diff + honest opaque binary reporting
struct XmlChange {
    std::string leafPath;
    std::string elementPath; // Canonical path e.g. /SCENE/PARAMS/TimeSignature/@numerator or /PARAMS/CHORD_TABLE/#text
    std::string changeKind;  // "element_added", "element_removed", "element_reordered", "mixed_content_reordered", "attr_added", "attr_removed", "attr_changed", "text_added", "text_removed", "text_changed"
    std::string baselineValue;
    std::string variantValue;
};

struct UnparseableXmlLeaf {
    std::string side; // "baseline" or "variant"
    std::string leafPath;
    std::string reason;
};

struct OpaqueBinaryDiff {
    std::string leafPath;
    std::string changeKind; // "added", "removed", "bytes_changed"
    std::string reason;
    size_t baselineByteSize = 0;
    size_t variantByteSize = 0;
    std::string baselineSha256;
    std::string variantSha256;
};

struct XmlDiff {
    size_t parsedBaselineLeafCount = 0;
    size_t parsedVariantLeafCount = 0;
    std::vector<XmlChange> changes;
    std::vector<UnparseableXmlLeaf> unparseableXmlLeaves;
    std::vector<OpaqueBinaryDiff> opaqueBinaryDiffs;
};

// Dimension 3: Permitted native parameter diff (<PARAMS>)
struct ParameterDelta {
    std::string leafPath;
    std::string elementPath;
    std::string paramName;
    std::string attributeName; // "@attr", "#text", or "" for element presence
    bool isTrackedNativeParam = false;
    std::string changeKind; // "added", "removed", "changed"
    std::string baselineValue;
    std::string variantValue;
};

struct ParameterDiff {
    std::vector<ParameterDelta> deltas;
};

// Dimension 4: Style Elements diff (15 observed elements)
struct ElementSnapshot {
    bool present = false;
    bool sessionLinked = false;
    int sessionRole = -1;
    int sessionSceneNum = -1;
    std::string meter; // e.g. "4/4" or ""
    int beatSubdivisions = -1;
    std::vector<std::string> clipLinks; // sorted "<track>:<name>:<type>"
    size_t trackCount = 0;
    size_t cvCount = 0;
};

struct ElementSnapshotPair {
    std::string name;
    int expectedRole = 0;
    int expectedSceneNum = 0;
    bool changed = false;
    ElementSnapshot baseline;
    ElementSnapshot variant;
    std::vector<std::string> changedFields;
};

struct ExtraSceneDelta {
    std::string sceneName;
    std::string changeKind; // "added", "removed", "modified"
    std::string baselinePath;
    std::string variantPath;
};

struct ElementDiff {
    std::string baselineStyleSessionPath;
    std::string variantStyleSessionPath;
    size_t changedElementCount = 0;
    std::vector<ElementSnapshotPair> elements;
    std::vector<ExtraSceneDelta> extraScenes;
};

// Dimension 5: CV topology diff (CV1..CV6)
struct CvNodeObservation {
    std::string elementName;
    int cvIndex = 1;
    std::string nodePath;
    std::string nodeKind;
    std::string source; // "node_name", "xml_element", "xml_attr", "chord_table_ref", "smf_track", "implicit_cv1"
    size_t byteSize = 0;
    std::string sha256;
    bool emptyPlaceholder = false; // True for "smf_track" tracks with no channel/SysEx events (e.g. sparse CV6 gap)
    bool isReferenceOnly = false;  // True for "chord_table_ref" (CHORD_TABLE/*@cv reference, not a recorded CV)
};

struct ElementCvSummaryDelta {
    std::string elementName;
    std::vector<int> baselineCvIndices;
    std::vector<int> variantCvIndices;
    bool changed = false;
};

struct CvNodeDelta {
    std::string elementName;
    int cvIndex = 1;
    std::string nodePath;
    std::string changeKind; // "added", "removed", "modified"
    size_t baselineByteSize = 0;
    size_t variantByteSize = 0;
    std::string baselineSha256;
    std::string variantSha256;
    std::string source; // "node_name", "xml_element", "xml_attr", "chord_table_ref", "smf_track", "implicit_cv1"
    bool baselineEmptyPlaceholder = false;
    bool variantEmptyPlaceholder = false;
    bool isReferenceOnly = false;
};

struct CvDiff {
    std::vector<CvNodeObservation> baselineObservations;
    std::vector<CvNodeObservation> variantObservations;
    std::vector<ElementCvSummaryDelta> perElement;
    std::vector<CvNodeDelta> deltas;
};

// Dimension 6: Timing diff across .mid leaves
struct MidiTimeSignatureEvent {
    size_t trackIdx = 0;
    uint64_t absTick = 0;
    int numerator = 0;
    int denominator = 0;
    int clocksPerClick = 0;
    int thirtySecondsPerQuarter = 0;
    bool operator==(const MidiTimeSignatureEvent&) const = default;
};

struct MidiTempoEvent {
    size_t trackIdx = 0;
    uint64_t absTick = 0;
    uint32_t microsecondsPerQuarter = 0;
    double bpm = 0.0;
    bool operator==(const MidiTempoEvent&) const = default;
};

struct MidiTrackTimingSpan {
    size_t trackIdx = 0;
    bool hasChannelEvents = false;
    uint64_t minChannelTick = 0;
    uint64_t maxChannelTick = 0;
    uint64_t minAnyTick = 0;
    uint64_t maxAnyTick = 0;
    uint64_t endOfTrackTick = 0;
    size_t eventCount = 0;
    bool operator==(const MidiTrackTimingSpan&) const = default;
};

struct MidiTimingSnapshot {
    bool present = false;
    bool parseOk = false;
    std::string parseError;
    uint16_t format = 0;
    uint16_t trackCount = 0;
    uint16_t ppqn = 0;
    bool isSmpteDivision = false;
    std::vector<MidiTimeSignatureEvent> timeSignatures;
    std::vector<MidiTempoEvent> tempos;
    std::vector<MidiTrackTimingSpan> trackSpans;
};

struct MidiTimingLeafDiff {
    std::string leafPath;
    std::string changeKind; // "added", "removed", "changed"
    MidiTimingSnapshot baseline;
    MidiTimingSnapshot variant;
    std::vector<std::string> changedFields;
};

struct TimingDiff {
    size_t inspectedMidiLeafCount = 0;
    std::vector<MidiTimingLeafDiff> leafDiffs;
};

// Dimension 7: Resource-reference diff + NATIVE_SOUND_WRITE_HOLD fixture hygiene
struct ResourceSelectDelta {
    std::string leafPath;
    std::string scope;      // "tick0", "in_clip", "dangling_bank"
    std::string changeKind; // "added", "removed", "changed"
    size_t trackIdx = 0;
    uint64_t absTick = 0;
    int channel = 0; // 1..16
    int baselineMsb = -1;
    int baselineLsb = -1;
    int baselineProgram = -1;
    int variantMsb = -1;
    int variantLsb = -1;
    int variantProgram = -1;
    bool baselineIsUserBank = false;
    bool variantIsUserBank = false;
};

struct ResourceRefDiff {
    std::vector<ResourceSelectDelta> deltas;
    size_t totalDeltaCount = 0;
    bool deltasTruncated = false;
};

struct HygieneViolation {
    std::string side;     // "baseline" or "variant"
    std::string category; // "USER_BANK", "FORBIDDEN_ARTIFACT", or "MIDI_PARSE_FAILED"
    std::string path;
    std::string detail;
};

struct HygieneReport {
    bool nativeSoundWriteHoldActive = kStgDiffNativeSoundWriteHoldActive;
    bool clean = true;
    std::vector<HygieneViolation> violations;
    size_t totalViolationCount = 0;
    bool violationsTruncated = false;
};

// Dimension 8: MIDI & Korg SysEx (F0 42 7F / F0 42 3F) leaf diff
// Never dumps full raw private SysEx payload bytes: reports structural header metadata,
// lengths, SHA-256 hashes, packetization metadata, and changed byte offsets/counts only.
struct SysexEventDelta {
    std::string leafPath;
    std::string changeKind; // "added", "removed", "modified", "packetization_changed"
    size_t trackIdx = 0;
    uint64_t absTick = 0;
    size_t occurrenceAtTick = 0;
    std::string korgClass;       // "KORG_SYSEX_F0_42_7F", "KORG_SYSEX_F0_42_3F", "KORG_SYSEX_F0_42_OTHER", "OTHER_SYSEX"
    std::string manufacturerId;  // Structural header manufacturer ID (e.g. "0x42"), never payload dump
    std::string modelOrFormatId; // Structural header format/channel/model byte (e.g. "0x7F" / "0x3F")
    std::string subtypeId;          // Structural header sub-ID byte when present (e.g. "0x01" / "0x78")
    std::string korgHeader;         // Structural Korg header prefix only (e.g. "42 7F 78 06 01"), never payload dump
    std::string baselineKorgHeader; // Baseline structural Korg header prefix (populated on removed/modified/packetization_changed)
    std::string variantKorgHeader;  // Variant structural Korg header prefix (populated on added/modified/packetization_changed)
    std::string baselineSha256;
    std::string variantSha256;
    size_t baselineByteSize = 0;
    size_t variantByteSize = 0;
    size_t baselinePacketCount = 0;
    size_t variantPacketCount = 0;
    std::vector<uint64_t> baselinePacketTicks;
    std::vector<uint64_t> variantPacketTicks;
    std::vector<size_t> baselinePacketLengths;
    std::vector<size_t> variantPacketLengths;
    size_t changedByteCount = 0;
    std::vector<size_t> changedByteOffsets;
    bool changedByteOffsetsTruncated = false;
    std::string changedByteOffsetBase = "F0"; // Offset 0 = leading 0xF0 byte of logical SysEx message
};

struct MidiChannelEventDelta {
    std::string kind;       // "note_on", "note_off", "poly_aftertouch", "cc", "pc", "channel_pressure", "pitch_bend"
    std::string changeKind; // "added", "removed"
    size_t trackIdx = 0;
    uint64_t absTick = 0;
    int channel = 0; // 1..16
    int data1 = 0;
    int data2 = 0;
};

struct MidiPairedControllerDelta {
    std::string changeKind; // "cc_changed" or "pc_changed"
    size_t trackIdx = 0;
    uint64_t absTick = 0;
    int channel = 0;       // 1..16
    int controller = -1;   // CC number (0..127) for "cc_changed", -1 for "pc_changed"
    int baselineValue = 0; // Old CC value (data2) or old Program number (data1)
    int variantValue = 0;  // New CC value (data2) or new Program number (data1)
};

// Structural diff for non-tempo/non-timesig/non-EOT SMF meta events (ZERO raw meta text leakage).
struct MidiMetaEventDelta {
    std::string changeKind; // "added", "removed"
    size_t trackIdx = 0;
    uint64_t absTick = 0;
    uint8_t metaType = 0;
    std::string metaTypeHex;         // Structural hex byte label (e.g. "0x59")
    size_t payloadLength = 0;        // Payload byte length only
    std::string payloadSha256Prefix; // First 16 hex chars of SHA-256 of meta payload bytes
};

struct MidiLeafEventDiff {
    std::string leafPath;
    bool parseOkBaseline = false;
    bool parseOkVariant = false;
    std::string parseError;
    std::vector<SysexEventDelta> sysexDeltas;
    size_t notesAdded = 0;
    size_t notesRemoved = 0;
    size_t noteOffsAdded = 0;
    size_t noteOffsRemoved = 0;
    size_t polyAftertouchAdded = 0;
    size_t polyAftertouchRemoved = 0;
    size_t ccAdded = 0;
    size_t ccRemoved = 0;
    size_t pcAdded = 0;
    size_t pcRemoved = 0;
    size_t channelPressureAdded = 0;
    size_t channelPressureRemoved = 0;
    size_t pitchBendAdded = 0;
    size_t pitchBendRemoved = 0;
    std::vector<MidiChannelEventDelta> channelEventDeltas;
    bool channelEventDeltasTruncated = false;
    std::vector<MidiPairedControllerDelta> pairedControllerDeltas;
    bool pairedControllerDeltasTruncated = false;
    size_t metaEventsAdded = 0;
    size_t metaEventsRemoved = 0;
    std::vector<MidiMetaEventDelta> metaEventDeltas;
    bool metaEventDeltasTruncated = false;
};

struct MidiSysexDiff {
    size_t totalSysexDeltas = 0;
    size_t totalChannelEventDeltas = 0;
    size_t totalMetaEventDeltas = 0;
    std::vector<MidiLeafEventDiff> leafDiffs;
};

// Dimension 9: Independent validation & RootTree round-trip verification
struct SingleStgValidationReport {
    bool rootTreeParseOk = false;
    std::string rootTreeParseError;
    bool rootTreeReserializeOk = false;
    std::string rootTreeReserializeError;
    bool roundTripByteExact = false;
    bool validateStgOk = false;
    StgValidationCode validationCode = StgValidationCode::Ok;
    std::string validationCodeName = "Ok";
    std::string validationError;
};

struct ValidationAndRoundTripReport {
    SingleStgValidationReport baseline;
    SingleStgValidationReport variant;
};

// Summary counts
struct StgDiffSummary {
    bool identicalBytes = false;
    size_t totalDiffCount = 0;
    size_t rootTreeDiffCount = 0;
    size_t xmlDiffCount = 0;
    size_t opaqueBinaryDiffCount = 0;
    size_t parameterDiffCount = 0;
    size_t elementDiffCount = 0;
    size_t cvDiffCount = 0;
    size_t timingDiffCount = 0;
    size_t resourceRefDiffCount = 0;
    size_t sysexDiffCount = 0;
    size_t midiEventDiffCount = 0;
    size_t metaEventDiffCount = 0;
};

struct StgDiffReport {
    std::string schemaVersion = kStgDiffSchemaVersion;
    std::string evidenceValueEncoding = kStgDiffEvidenceEncoding;
    std::string epistemicLabel = kStgDiffEpistemicLabel;
    bool hardwareVerified = kStgDiffHardwareVerified;
    std::string l3Status = kStgDiffL3Status;
    bool nativeSoundWriteHoldActive = kStgDiffNativeSoundWriteHoldActive;

    // Sanitized caller labels (never raw absolute local paths)
    std::string pairLabel;
    std::string changedProperty;
    std::string baselineLabel;
    std::string variantLabel;

    // Fail-closed caller hypothesis validation status
    bool hypothesisValidationOk = true;
    std::string hypothesisValidationError;

    // CONFIRMED_OBSERVATION payload (all 9 dimensions)
    StgDiffSummary summary;
    RootTreeDiff rootTreeDiff;
    XmlDiff xmlDiff;
    ParameterDiff parameterDiff;
    ElementDiff elementDiff;
    CvDiff cvDiff;
    TimingDiff timingDiff;
    ResourceRefDiff resourceRefDiff;
    HygieneReport hygiene;
    MidiSysexDiff midiSysexDiff;
    ValidationAndRoundTripReport validation;

    // ENGINEERING_HYPOTHESIS payload (strictly separate; empty unless caller supplied hypotheses)
    std::vector<std::string> engineeringHypotheses;
};

// Sanitizes a file path or label for safe inclusion in evidence reports (basename only, zero local path leaks).
std::string sanitizeReportLabel(const std::string& raw, const std::string& fallback);

// Fail-closed validation for caller-supplied engineering hypotheses.
// Rejects any hypothesis containing a path separator ('/' or '\\'), tilde home prefix ("~/"),
// "file:" URI, or Windows drive prefix ([A-Za-z]:) without echoing the rejected string.
bool validateEngineeringHypothesis(const std::string& hypothesis, std::string& outError);

// Non-heuristic sensitive OS host-path redactor for untrusted evidence strings.
// Replaces ONLY indisputable sensitive OS user/temp/URI/Windows-drive/UNC leaks (users, home,
// tmp, private-tmp, private-var, var-folders, var-tmp, ~/, file://, [A-Za-z]:\, [A-Za-z]:/,
// \\host\share) regardless of preceding char with deterministic hash-tagged placeholders
// "[REDACTED_SENSITIVE_PATH:sha256=<first16hex>]". Ordinary slash-separated evidence values
// are never heuristically mangled here; they are encoded losslessly via bijective-percent-v1.
std::string redactLocalPaths(const std::string& input);

// Bijective reversible UTF-8-safe evidence encoding ("bijective-percent-v1"):
//   - Valid UTF-8 sequences pass through verbatim EXCEPT '%' -> "%25", '/' -> "%2F", '\\' -> "%5C".
//   - Any invalid UTF-8 byte 0xBB encodes as "%BB" (2 uppercase hex digits).
// Reversible decode rule: replace each %HH (2 uppercase hex digits) with byte 0xHH.
std::string encodeEvidenceValueBijective(const std::string& input);

// Human-readable name for StgValidationCode.
const char* stgValidationCodeName(StgValidationCode code) noexcept;

// Performs deterministic, read-only differential analysis across all 9 NF-12A Section-5 dimensions.
StgDiffReport diffStgBytes(
    const std::string& baselineBytes,
    const std::string& variantBytes,
    const StgDiffOptions& opts = {});

// Deterministic, classic-locale RFC 8259 UTF-8 JSON serializer (explicit confirmedObservations vs
// engineeringHypotheses) stamping "evidence_value_encoding": "bijective-percent-v1".
std::string formatStgDiffJson(const StgDiffReport& report);

// Deterministic, classic-locale Markdown serializer (explicit Confirmed Observations vs Engineering Hypotheses)
// documenting the reversible bijective-percent-v1 evidence decoding rule.
std::string formatStgDiffMarkdown(const StgDiffReport& report);

} // namespace ai_arranger::media::panative
