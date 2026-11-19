#ifndef VISUALIZER_H
#define VISUALIZER_H

#include <stdint.h>

// 5-band spectrum analyzer (Goertzel). Feed it PCM from any task; read
// vizLevel[] (0..255, auto-normalised) from the UI task.
#define VIZ_BANDS 5

// audio_process_raw_samples(outBuff, validSamples): is validSamples a number of
// stereo FRAMES (1) or the total number of int32 VALUES, L+R (0)?
// If the bars look "half speed" / odd on a known pure tone, flip this.
#ifndef VIZ_COUNT_IS_FRAMES
#define VIZ_COUNT_IS_FRAMES 1
#endif

extern volatile uint8_t vizLevel[VIZ_BANDS];

void vizSetSampleRate(uint32_t hz);                       // ignores 0 and unchanged values
void vizPushStereoI32(const int32_t *buf, int count);     // interleaved L,R as int32 (Audio.h raw samples)
void vizPushStereoI16(const int16_t *buf, int frames);    // interleaved L,R as int16 (Bluetooth PCM)
void vizReset();

#endif
