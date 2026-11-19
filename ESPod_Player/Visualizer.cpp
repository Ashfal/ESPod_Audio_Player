#include "Visualizer.h"
#include <math.h>

volatile uint8_t vizLevel[VIZ_BANDS] = {0, 0, 0, 0, 0};

namespace {

// Band centre frequencies (Hz): bass, low-mid, mid, upper-mid, treble
const float kFreq[VIZ_BANDS] = {60.f, 230.f, 910.f, 3600.f, 10000.f};

const int   kBlock = 1024;     // samples per analysis block (~23 ms @ 44.1 kHz, ~43 Hz resolution)
const float kDecay = 0.9995f;  // auto-gain release (~8 s half-life at 44.1 kHz)
const float kFloor = 0.15f;    // a band never normalises below 15% of the loudest band

float    coeff[VIZ_BANDS];
float    s1[VIZ_BANDS], s2[VIZ_BANDS];
float    bandPeak[VIZ_BANDS];
float    globalPeak = 0.f;
int      fill = 0;
uint32_t sampleRate = 0;

void clearState() {
    for (int b = 0; b < VIZ_BANDS; b++) { s1[b] = s2[b] = 0.f; }
    fill = 0;
}

void finishBlock() {
    float mag[VIZ_BANDS];
    float gmax = 0.f;

    for (int b = 0; b < VIZ_BANDS; b++) {
        float p = s1[b] * s1[b] + s2[b] * s2[b] - coeff[b] * s1[b] * s2[b];
        if (p < 0.f) p = 0.f;
        mag[b] = sqrtf(p);
        if (mag[b] > gmax) gmax = mag[b];
    }
    clearState();

    globalPeak *= kDecay;
    if (gmax > globalPeak) globalPeak = gmax;

    for (int b = 0; b < VIZ_BANDS; b++) {
        bandPeak[b] *= kDecay;
        if (mag[b] > bandPeak[b]) bandPeak[b] = mag[b];

        float ref = bandPeak[b];
        float lo  = globalPeak * kFloor;
        if (ref < lo) ref = lo;

        float r = (ref > 1e-12f) ? (mag[b] / ref) : 0.f;
        if (r > 1.f) r = 1.f;
        r = sqrtf(r);                         // perceptual-ish compression
        vizLevel[b] = (uint8_t)(r * 255.f);
    }
}

inline void feed(float x) {
    for (int b = 0; b < VIZ_BANDS; b++) {
        float s0 = x + coeff[b] * s1[b] - s2[b];
        s2[b] = s1[b];
        s1[b] = s0;
    }
    if (++fill >= kBlock) finishBlock();
}

inline void ensureRate() {
    if (sampleRate == 0) vizSetSampleRate(44100);
}

}  // namespace

void vizSetSampleRate(uint32_t hz) {
    if (hz == 0 || hz == sampleRate) return;
    sampleRate = hz;
    for (int b = 0; b < VIZ_BANDS; b++) {
        float f = kFreq[b];
        float nyq = 0.45f * (float)hz;
        if (f > nyq) f = nyq;
        coeff[b] = 2.f * cosf(2.f * (float)M_PI * f / (float)hz);
    }
    clearState();
}

void vizPushStereoI32(const int32_t *buf, int count) {
    if (!buf || count <= 0) return;
    ensureRate();
#if VIZ_COUNT_IS_FRAMES
    for (int i = 0; i < count; i++) {
        feed(0.5f * ((float)buf[2 * i] + (float)buf[2 * i + 1]));
    }
#else
    for (int i = 0; i + 1 < count; i += 2) {
        feed(0.5f * ((float)buf[i] + (float)buf[i + 1]));
    }
#endif
}

void vizPushStereoI16(const int16_t *buf, int frames) {
    if (!buf || frames <= 0) return;
    ensureRate();
    for (int i = 0; i < frames; i++) {
        feed(0.5f * ((float)buf[2 * i] + (float)buf[2 * i + 1]));
    }
}

void vizReset() {
    clearState();
    globalPeak = 0.f;
    for (int b = 0; b < VIZ_BANDS; b++) { bandPeak[b] = 0.f; vizLevel[b] = 0; }
}
