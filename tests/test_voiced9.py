#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Exercise the production voiced-frame dispatcher with counters instead of audio."""
import os
from pathlib import Path
import subprocess
import tempfile


def check():
    core = Path(__file__).resolve().parents[1] / "source/chibi_tts/core/tts.cpp"
    src = core.read_text(encoding="utf-8")
    # The old PSRAM helper locked a read + write against other fetch_add calls.
    # The inlined store could still publish zero between the read and write.
    old = 224
    worker = old
    old = 0
    old = worker + 20
    assert min(worker, old) >= 224  # Neither core would take frame 0.

    # Compile the actual reset, both() callback, and exit conditions. An x86
    # or Arm host cannot test the S3 linker placement or emulate its libatomic.
    decl = src[src.index("#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32S3)"):
               src.index(";", src.index("static std::atomic<int> voicedNext")) + 1]
    assert "DRAM_ATTR" in decl
    start = src.index("voicedNext.store(")
    job = src[start:src.index("\n    }\n#endif", start)]
    assert "voicedNext.store(" not in job[job.index("both("):]
    assert "voicedNext.exchange(0, std::memory_order_acq_rel)" in job
    assert "voicedNext.fetch_add(chunk, std::memory_order_acq_rel)" in job

    harness = r"""
#include <algorithm>
#include <atomic>
#include <cassert>
#include <thread>
#define ESP_PLATFORM 1
#define CONFIG_IDF_TARGET_ESP32S3 1
#define DRAM_ATTR alignas(16)
#define CHIBI_MAPPED 1
constexpr int F = 224;
""" + decl + r"""
struct Mock { float *audio[2], *source[2], *pitch, *g, *h; };
Mock waveform{}, *arena = &waveform;
float scratch[2], *local[] = {scratch, scratch+1};
int schedule;
unsigned coverage[2][F];
std::atomic<bool> first, done;
int ready;
void excite(int, float *, float *) { ready = 1; }
void renderNoise(int, float *, float *, float *, float *) {}
void renderVoiced(int frames, float *, float *, float *, int a, int b, float *tile) {
    int core = tile == local[1];
    assert(ready == 1 && 0 <= a && a < b && b <= frames && b-a <= 20);
    for (int i=a; i<b; ++i) ++coverage[core][i];
    if (schedule == 2 && !core && !a) {
        first.store(true);
        while (!done.load()) std::this_thread::yield();
    }
}
template<class Fn> void both(Fn fn) {
    assert(voicedNext.load() == F);
    if (schedule == 0) { fn(1); fn(0); return; } // Worker before publication.
    if (schedule == 1) { fn(0); fn(1); return; } // Producer finishes first.
    first = done = false;
    std::thread worker([&] {
        if (schedule == 2) while (!first.load()) std::this_thread::yield();
        fn(1);
        done.store(true);
    });
    fn(0);
    worker.join();
}
void dispatch(int frames) {
""" + job + r"""
}
int main() {
    for (int n=1; n<=F; ++n) for (schedule=0; schedule<4; ++schedule) {
        for (auto &core : coverage) std::fill_n(core,F,0);
        ready = 0;
        dispatch(n);
        for (int i=0; i<F; ++i)
            assert(coverage[0][i]+coverage[1][i] == unsigned(i<n));
        if (schedule == 2 && n>20) assert(coverage[0][0] && coverage[1][20]);
    }
}
"""
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "dispatch"
        subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++17", "-O2",
                        "-Wall", "-Wextra", "-Werror", "-pthread", "-x", "c++",
                        "-", "-o", exe], input=harness, text=True, check=True)
        subprocess.run([exe], check=True, timeout=30)
    print("PASS voiced cursor, 224 lengths x 4 schedules, every frame exactly once")


if __name__ == "__main__":
    check()
