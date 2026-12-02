// Two-TU ODR check: both TUs include every aimt-dsp header; linking must succeed (-Werror).
#include "dsp/audio_analyzer.h"
#include "dsp/report_json.h"
#include "dsp/wav_reader.h"
int odr_tu2();
int main() { return odr_tu2() + int(ai_arranger::aimt::dsp::kNumMfcc) - 13; }
