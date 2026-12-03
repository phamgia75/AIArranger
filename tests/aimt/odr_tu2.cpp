#include "dsp/audio_analyzer.h"
#include "dsp/beat_tracker.h"
#include "dsp/report_json.h"
#include "dsp/wav_reader.h"
#include "ingest/groove_extractor.h"
#include "ingest/reliability_calibrator.h"
#include "ingest/style_ingester.h"
#include "ingest/transcription_parser.h"
int odr_tu2() {
    ai_arranger::aimt::dsp::AudioQualityReport r;
    const auto p = ai_arranger::aimt::ingest::parseAimtTranscriptionV1("{}");
    const auto g = ai_arranger::aimt::dsp::trackBeats({}, 44100);
    return ai_arranger::aimt::dsp::reportToJson(r).empty() || p.index() != 1 || g.confidence != 0 ? 1 : 0;
}
