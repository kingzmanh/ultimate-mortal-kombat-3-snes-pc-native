// Sound output: pulls every new S-DSP sample (32040 Hz) exactly once and
// resamples it to the device rate with 4-point Hermite interpolation.
//
// LakeSnes' own dsp_getSamples copies a fixed 534-sample window per frame
// with nearest-neighbour picking, but a 60.0988 Hz frame holds ~533.1 DSP
// samples, so most frame edges repeat or skip a sample (a buzz at the frame
// rate). The old host loop also dropped whole 800-sample blocks whenever the
// queue filled, because 800/frame is slightly more than 48 kHz.
#pragma once
#include <stdint.h>
#include "snes.h"

typedef struct Resampler {
  uint32_t read;   // absolute index of the next DSP sample to interpolate from
  uint32_t write;  // absolute count of DSP samples produced
  uint16_t lastOffset;
  double frac;     // position between read and read + 1
  double step;     // DSP samples per output sample
  bool console;    // apply the console DAC's treble droop (default on)
} Resampler;

void rs_init(Resampler* rs, Snes* snes, int outRate);
// Resamples everything the DSP produced since the last call. ratio scales
// the step (1.0 = nominal; >1 produces fewer output samples). Returns the
// number of stereo frames written to out (at most maxOut).
int rs_pull(Resampler* rs, Snes* snes, double ratio, int16_t* out, int maxOut);
