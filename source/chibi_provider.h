// SPDX-License-Identifier: Apache-2.0
// KotoBox — StopWatch local PCM provider. Single Muse session consumer.
#pragma once
#include "muse_tts.h"

namespace local_tts {
void launch();
bool start(const char *text);
void cancel();
muse_tts_state_t state();
// 24 kHz mono. Both size and return value count int16_t samples, not bytes.
// Query state() before draining; only a terminal state and empty read mean EOF.
size_t read(int16_t *pcm, size_t max_samples);
}
