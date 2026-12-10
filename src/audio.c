#include "audio.h"
#include "apu.h"
#include "dsp.h"

#define DSP_RATE 32040.0

// The console's DAC (uPD6376) runs at the raw 32 kHz with no oversampling and
// only a ~500 kHz RC after it, so its output is a zero-order hold: a sinc(f/fs)
// treble droop (-1.4 dB at 10 kHz, -3.4 dB at 15 kHz). This unity-gain 7-tap
// fit matches that curve within 0.13 dB up to 15 kHz.
static const double zohTaps[7] = {0.005946, -0.016621, 0.074294, 0.87276, 0.074294, -0.016621, 0.005946};

void rs_init(Resampler* rs, Snes* snes, int outRate) {
  rs->lastOffset = snes->apu->dsp->sampleOffset;
  rs->write = 10;
  rs->read = 5;  // history for the filter taps and the interpolator
  rs->frac = 0;
  rs->step = DSP_RATE / outRate;
  rs->console = true;
}

static inline double hermite(double y0, double y1, double y2, double y3, double t) {
  double c1 = 0.5 * (y2 - y0);
  double c2 = y0 - 2.5 * y1 + 2.0 * y2 - 0.5 * y3;
  double c3 = 0.5 * (y3 - y0) + 1.5 * (y1 - y2);
  return ((c3 * t + c2) * t + c1) * t + y1;
}

// DSP sample at ring slot s, optionally through the DAC response
static inline double sampleAt(const Resampler* rs, const int16_t* buf, uint16_t s, int ch) {
  if(!rs->console) return buf[(s & 0x3ff) * 2 + ch];
  double v = 0;
  for(int k = 0; k < 7; k++) v += zohTaps[k] * buf[((s + k - 3) & 0x3ff) * 2 + ch];
  return v;
}

int rs_pull(Resampler* rs, Snes* snes, double ratio, int16_t* out, int maxOut) {
  Dsp* dsp = snes->apu->dsp;
  uint16_t off = dsp->sampleOffset;
  rs->write += (uint16_t) (off - rs->lastOffset);
  rs->lastOffset = off;
  // the DSP ring holds 1024 samples; never fall further behind than that
  if(rs->write - rs->read > 900) rs->read = rs->write - 900;
  // absolute index i lives at ring slot (off - (write - i)) & 0x3ff
  const int16_t* buf = dsp->sampleBuffer;
  double step = rs->step * ratio;
  int n = 0;
  while(n < maxOut && rs->read + 5 < rs->write) {
    uint16_t base = (uint16_t) (off - (rs->write - rs->read));
    for(int ch = 0; ch < 2; ch++) {
      double v = hermite(sampleAt(rs, buf, base - 1, ch), sampleAt(rs, buf, base, ch),
                         sampleAt(rs, buf, base + 1, ch), sampleAt(rs, buf, base + 2, ch), rs->frac);
      out[n * 2 + ch] = v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t) v;
    }
    n++;
    rs->frac += step;
    while(rs->frac >= 1.0) {
      rs->frac -= 1.0;
      rs->read++;
    }
  }
  return n;
}
