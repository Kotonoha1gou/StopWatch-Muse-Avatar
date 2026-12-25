// SPDX-License-Identifier: Apache-2.0
// Modified by KotoBox for Muse on StopWatch: distilled S3, shared scratch, flash weights.
#pragma once
#include <cstdint>
#include "voice.h"
namespace chibi {
#ifndef CHIBI_MAX_FRAMES
#define CHIBI_MAX_FRAMES 224
#endif
constexpr int MaxFrames = CHIBI_MAX_FRAMES, MaxTokens = 96, Rate = 24000, Hop = 256;
struct Result {
    int16_t *pcm;
    int samples;
    // On duration overflow only: samples == 0, requiredFrames > MaxFrames.
    int requiredFrames;
    // Keshin2D mouth index per original 256-sample frame.
    uint8_t mouth[MaxFrames];
    int64_t elapsed, encoder, prosody, acoustic, vocoder, matrix, attention;
    float rtf() const { return samples ? elapsed * 0.024f / samples : 0; }
};
// Single caller. PCM and model storage must remain valid until playback ends.
constexpr int WeightBytes = 1873280, DecoderBytes = 375104;
bool init(const void *weights, int bytes = WeightBytes, int decoderBytes = DecoderBytes);
uint32_t scratchBytes();
uint32_t tileBytes();
uint32_t workerStackLeft();
Result speak(const char *line, bool fast = true, bool distilled = false);
void synthInit();
#if 1
void excite(int frames, const float *f0, float *source);
#ifdef CHIBI_MAPPED
void renderNoise(int frames, const float *params, float *source, float *out, float *scratch);
void renderVoiced(int frames, const float *params, const float *source, float *out, int from, int to, float *scratch);
#else
void renderNoise(int frames, const float *params, float *source, float *out);
void renderVoiced(int frames, const float *params, const float *source, float *out, int from, int to);
#endif
#endif
struct Complex {
    float r, i;
};
void filter(int branch, int frames, const float *params, const float *f0, float *out, float *source,
            bool fast, Complex *pair = nullptr);
} // namespace chibi
