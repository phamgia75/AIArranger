// Two-TU ODR check: both TUs include every aimt-dsp / aimt-ingest header; linking must succeed (-Werror).
#include "dsp/audio_analyzer.h"
#include "dsp/beat_tracker.h"
#include "dsp/report_json.h"
#include "dsp/wav_reader.h"
#include "ingest/groove_extractor.h"
#include "ingest/reliability_calibrator.h"
#include "ingest/style_ingester.h"
#include "ingest/transcription_parser.h"
int odr_tu2();
int main() { return odr_tu2() + int(ai_arranger::aimt::dsp::kNumMfcc) - 13; }
