#include "dsp/audio_analyzer.h"
#include "dsp/report_json.h"
#include "dsp/wav_reader.h"
int odr_tu2() {
    ai_arranger::aimt::dsp::AudioQualityReport r;
    return ai_arranger::aimt::dsp::reportToJson(r).empty() ? 1 : 0;
}
