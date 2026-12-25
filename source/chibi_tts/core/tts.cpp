// SPDX-License-Identifier: Apache-2.0
// Modified by KotoBox for Muse on StopWatch: distilled S3, shared scratch, flash weights.
// Adapted from chibi-runtime crates/tts (Copyright 2026 Sakasegawa).
// Fixed small/mio graph, symmetric W8A8, bounded scratch, dual-core P4.
#include "tts.h"
#include "compute.h"
#include <atomic>
#include <new>
#if !defined(CHIBI_MAPPED) || !CHIBI_DISTILL || defined(CHIBI_TEACHER)
#error This build requires mapped S3 weights and the distilled decoder
#endif
#include <cstdio>
#ifdef ESP_PLATFORM
#include "esp_timer.h"
#include "esp_attr.h"
extern "C" const int8_t *chibi_decoder;
#ifndef CHIBI_MAPPED
#include "lzma/LzmaDec.h"
#include <cstdlib>
extern "C" const uint8_t chibi_weights_end[];
#endif
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"
#else
#include <chrono>
#endif

namespace chibi {
namespace {
#ifndef CHIBI_MAPPED
// Optional SRAM for the active layer. Long sequences use the PSRAM scratch.
float *hot;
constexpr int HotFloats = 16 * 1024;
#endif
struct Pair {
    int w, b;
};
struct Dense {
    int w, b, scale, in, out;
};
struct Block {
    Pair norm1;
    Dense qkv, att;
    Pair norm2, dw;
    Dense expand, project;
};
#include "layout.h"
constexpr int C = 192, F = MaxFrames;
const int8_t *model;
const float *fp(int off) { return reinterpret_cast<const float *>(model + off); }
template <int length> struct alignas(128) HeadRows {
    static constexpr int capacity = length;
    int8_t q[length][48], k[length][48];
#ifdef CHIBI_MAPPED
    int8_t v[48][length];
#else
    int8_t v[3][length * 16];
#endif
    float qs[length], ks[length], vs[48];
};
// Only encoder attention remains. The separate decoder supplies frame
// features, without running either the prosody or the acoustic stack.
static_assert(MaxTokens == 96 && F >= 160 && F <= 480 && F % 32 == 0);
static_assert(modelBytes == 4782976 && prosody_stack_norm.w == WeightBytes);
static_assert(encoder[3].project.scale + 4 * C == WeightBytes);
static_assert(sizeof(encoder) / sizeof(encoder[0]) == 4);
constexpr int S3Rows = 16 * 6; // 16 normalized characters, six CTC slots each.
constexpr int StateFloats = S3Rows * 256;
constexpr int TempFloats = MaxTokens * 256;
static_assert(MaxTokens * C <= StateFloats && (MaxTokens + 6) * C <= TempFloats);
static_assert((MaxTokens + 4) * 64 <= StateFloats);
static_assert(MaxTokens * 256 <= TempFloats && MaxTokens * 640 <= F * 640);
static_assert(S3Rows * 1024 <= F * 640 && S3Rows * 3 * 256 <= F * 640);

struct alignas(128) Graph {
    float state[StateFloats], y[StateFloats], tmp[TempFloats];
    float wide[F * 640], enc[MaxTokens * C];
    // Views of the non-overlapping part of Scratch, rebound on every switch.
    float (*rot)[48];
    float *h, *g, *pitch;
};
struct alignas(128) Render {
    float audio[2][F * Hop], source[2][F * Hop + 1024];
};
struct alignas(128) Scratch {
    // The worker is quiescent at each switch: both() has joined every job.
    union {
        Graph graph;
        Render render;
    };
    float rot[MaxTokens][48];
    float h[F * 98], g[F * 36], pitch[F];
    int16_t pcm[F * Hop];  // Valid until the next successful synthesis.
};
Scratch *arena;
Graph *s;
void enterGraph() {
    s = ::new (&arena->graph) Graph;
    s->rot = arena->rot;
    s->h = arena->h;
    s->g = arena->g;
    s->pitch = arena->pitch;
}
struct RenderScope {
    RenderScope() {
        s = nullptr;
        ::new (&arena->render) Render;
    }
    ~RenderScope() { enterGraph(); }
    RenderScope(const RenderScope &) = delete;
    RenderScope &operator=(const RenderScope &) = delete;
};
Result stats;
// Shared scratch in internal SRAM. Reused between the attention and projection passes.
union alignas(128) Tile {
    Complex pair[512];
#ifndef CHIBI_MAPPED
    Head attention;
#else
    // The S3 reuses its matrix tile for one attention head per core.
    struct {
        enum { capacity = 128 };
        int8_t x[capacity / 2][C], weights[48][C];
        union {
            float values[capacity][48];
            struct {
                int8_t q[capacity][48], k[capacity][48];
            } rotated;
        } stage;
        int8_t v[48][capacity];
        float scales[capacity], qs[capacity], ks[capacity], vs[48];
    } compact;
    // Two 24-channel passes fit the 256-frame value projection in
    // the same bytes as the two 8-bit query/key matrices.
    struct {
        enum { capacity = 256 };
        int8_t weights[48][C];
        union {
            float values[capacity][24];
            struct {
                int8_t q[capacity][48], k[capacity][48];
            } rotated;
        } stage;
        int8_t v[48][capacity];
        float scales[capacity], qs[capacity], ks[capacity], vs[48];
    } extended;
    HeadRows<320> medium;
    struct {
        float input[32][256], weights[20][256];
    } classifier;
    struct {
        int8_t weights[10240], x[40960];
        float scales[64];
    } projection;
#endif
    struct {
#ifdef CHIBI_MAPPED
        union {
            int8_t weights[20480];
            struct {
                int8_t q[8][1024];
                int sum[8][256];
                alignas(16) int8_t row[256];
            } sharedDown;
        };
#else
        int8_t weights[20480];
#endif
#ifdef CHIBI_MAPPED
        union {
            int8_t x[32 * 1024]; // Two tiles together cover 102 rows of 640 channels.
            float relu[8][1024];
        };
#else
        int8_t x[48 * 1024];
#endif
        float scales[256];
    } fc;
};
Tile *local[2];
#ifdef CHIBI_MAPPED
// Auxiliary buffers are scratch for the current invocation only.
constexpr int ExtraBytes = 128 * C;
// Optional upstream SRAM accelerators are intentionally absent.
int8_t *const extra[2] = {nullptr, nullptr};
static_assert(sizeof(Tile) == 54272);
#endif
#ifdef ESP_PLATFORM
EXT_RAM_BSS_ATTR
#endif
float gelus[1025];

// StopWatch r9. The producer's stack is in PSRAM. On the S3 a plain
// release store there can race the locked read/update in __atomic_fetch_add_4.
// Keep the single producer's cursor in internal RAM, and use RMW operations
// for both publishing the excitation and claiming chunks while the job runs.
#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32S3)
DRAM_ATTR
#endif
static std::atomic<int> voicedNext{0};

#ifdef ESP_PLATFORM
TaskHandle_t worker;
SemaphoreHandle_t finished;
void (*execute)(void *);
void *job;
void otherCore(void *) {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        execute(job);
        xSemaphoreGive(finished);
    }
}
int64_t now() { return esp_timer_get_time(); }
#else
int64_t now() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
#endif
#if defined(ESP_PLATFORM) && defined(CHIBI_MAPPED)
// Only the producer dispatches jobs. A per-lambda timestamp would make
// each type of layer sleep independently, repeatedly in the same tick.
int64_t lastYield;
#endif
template <class Fn> void both(Fn fn) {
#ifdef ESP_PLATFORM
#ifdef CHIBI_MAPPED
    // Let the idle task and the Arduino event loop run on long sentences.
#ifdef CHIBI_MAPPED
    if (now() - lastYield >= 100000) {
#else
    if (now() - lastYield >= 40000) {
#endif
        vTaskDelay(1);
        lastYield = now();
    }
#endif
    job = &fn;
    execute = [](void *p) { (*static_cast<Fn *>(p))(1); };
    xTaskNotifyGive(worker);
    fn(0);
    xSemaphoreTake(finished, portMAX_DELAY);
#else
    fn(0);
    fn(1);
#endif
}
template <class Fn> void rows(int n, Fn fn) {
    both([&](int core) {
        for (int t = core * n / 2; t < (core + 1) * n / 2; ++t)
            fn(t);
    });
}

inline float gelu(float x) {
    if (x >= 5)
        return x;
    if (x <= -5)
        return 0;
    int i = nearest(x * 100) + 512;
    return gelus[i];
}
inline float quantize(const float *x, int8_t *q, int n) {
    float p0 = 1e-8f, p1 = p0, p2 = p0, p3 = p0;
    for (int i = 0; i < n; i += 4) {
        p0 = std::max(p0, fabsf(x[i]));
        p1 = std::max(p1, fabsf(x[i + 1]));
        p2 = std::max(p2, fabsf(x[i + 2]));
        p3 = std::max(p3, fabsf(x[i + 3]));
    }
    float peak = std::max(std::max(p0, p1), std::max(p2, p3));
    float mult = 127 / peak;
#pragma GCC unroll 4
    for (int i = 0; i < n; i++)
        q[i] = nearest(x[i] * mult);
    return peak * (1.0f / 127);
}
enum Mode { Set, Add, Gelu, Relu };
#ifdef CHIBI_MAPPED
#include "s3/matrix.inc"
#else
#include "p4_mac.inc"
#endif
template <int K, Mode mode> void dense(const float *x, float *y, int n, Dense d) {
    auto start = now();
#ifdef CHIBI_MAPPED
    mappedDense<K, mode>([&](int t, int8_t *row) { return quantize(x + t * K, row, K); }, y, n, d);
#else
    // Stream each matrix stripe once, sharing activation tiles between
    // cores. Quantize only once even when the sequence is short.
    constexpr int cols = (sizeof(local[0]->fc.weights) / K) & ~15;
    constexpr int rowsPerCore = std::min(256, int(sizeof(local[0]->fc.x) / K));
    const float *b = fp(d.b), *scale = fp(d.scale);
    for (int base = 0; base < n; base += 2 * rowsPerCore) {
        const int count = std::min(2 * rowsPerCore, n - base);
        both([&](int core) {
            auto &tile = local[core]->fc;
            const int first = count * core / 2, last = count * (core + 1) / 2;
            for (int t = first; t < last; t++)
                tile.scales[t - first] = quantize(x + (base + t) * K, tile.x + (t - first) * K, K);
        });
        both([&](int core) {
            const int mid = (d.out / 2 + 7) & ~15;
            const int end = core ? d.out : mid;
            auto *weights = local[core]->fc.weights;
            for (int j0 = core ? mid : 0; j0 < end; j0 += cols) {
                const int width = std::min(cols, end - j0);
                float bias[cols], gain[cols];
                memcpy(bias, b + j0, width * sizeof(float));
                memcpy(gain, scale + j0, width * sizeof(float));
                copyAligned(weights, model + d.w + j0 * K, width * K);
                for (int half = 0; half < 2; ++half) {
                    const auto &in = local[half]->fc;
                    const int first = count * half / 2, last = count * (half + 1) / 2;
                    for (int t = first; t < last; t++) {
                        auto *dst = y + (base + t) * d.out + j0;
                        const float a = in.scales[t - first];
                        const auto *input = in.x + (t - first) * K;
                        auto store = [&](int j, int v) {
#ifdef ESP_PLATFORM
                            // Preserve the P4 reference kernel's rounding order:
                            // scale the integer sum first, then fuse the bias.
                            float base = bias[j];
                            if constexpr (mode == Add)
                                base += dst[j];
                            float z = __builtin_fmaf(a * float(v), gain[j], base);
#else
                            float z = bias[j] + float(v) * (a * gain[j]);
#endif
                            if constexpr (mode == Gelu)
                                z = gelu(z);
                            if constexpr (mode == Relu)
                                z = std::max(z, 0.f);
#ifndef ESP_PLATFORM
                            if constexpr (mode == Add)
                                z += dst[j];
#endif
                            dst[j] = z;
                        };
                        int j = 0;
                        for (; j + 16 <= width; j += 16) {
                            alignas(16) int v[16];
                            mac16(input, weights + j * K, K, v);
#pragma GCC unroll 4
                            for (int k = 0; k < 16; ++k)
                                store(j + k, v[k]);
                        }
                        for (; j < width; ++j)
                            store(j, dot<K>(input, weights + j * K));
                    }
                }
            }
        });
    }
#endif
    stats.matrix += now() - start;
}

template <int N> void norm(const float *x, float *out, Pair p) {
    float sum = 0, square = 0;
#pragma GCC unroll 4
    for (int i = 0; i < N; i++) {
        sum += x[i];
        square += x[i] * x[i];
    }
    float m = sum / N;
    float k = 1 / sqrtf(std::max(0.f, square / N - m * m) + 1e-5f);
#pragma GCC unroll 4
    for (int i = 0; i < N; i++)
        out[i] = (x[i] - m) * k * fp(p.w)[i] + fp(p.b)[i];
}
void small(const float *x, float *out, Pair p, int inputs, int outputs) {
    for (int i = 0; i < outputs; i++) {
        float sum = fp(p.b)[i];
        for (int j = 0; j < inputs; j++)
            sum += x[j] * fp(p.w)[i * inputs + j];
        out[i] = sum;
    }
}
template <class Data, class Rotated> void mixHead(int h, int n, Data &a, const Rotated &qk) {
    const int padded = (n + 31) & ~31;
    float scores[F];
    alignas(16) int8_t probs[F] = {};
    for (int t = 0; t < n; t++) {
        float peak = -1e30f;
#pragma GCC unroll 2
        for (int j = 0; j < n; j++) {
            float score = dot<48>(qk.q[t], qk.k[j]) * a.ks[j] * a.qs[t];
            scores[j] = score;
            peak = std::max(peak, score);
        }
        int sum = 0;
        for (int j = 0; j < n; j++) {
            float diff = scores[j] - peak;
            int p = diff < -5.54f ? 0 : nearest(127 * fastExp(diff));
            probs[j] = p;
            sum += p;
        }
        float inv = 1.f / sum;
#ifndef CHIBI_MAPPED
        for (int i = 0; i < 48; i += 16) {
            alignas(16) int total[16];
            mac16(probs, a.v[i / 16], padded, total);
#pragma GCC unroll 4
            for (int j = 0; j < 16; ++j)
                s->y[t * C + h * 48 + i + j] = total[j] * inv * a.vs[i + j];
        }
#else
        for (int i = 0; i < 48; i++) {
            int total = 0;
            int j = 0;
            for (; j + 128 <= padded; j += 128)
                total += dot<128>(probs + j, a.v[i] + j);
            if (j + 64 <= padded) {
                total += dot<64>(probs + j, a.v[i] + j);
                j += 64;
            }
            if (j < padded)
                total += dot<32>(probs + j, a.v[i] + j);
            s->y[t * C + h * 48 + i] = total * inv * a.vs[i];
        }
#endif
    }
}
#ifdef CHIBI_MAPPED
#include "s3/attention.inc"
#endif
template <size_t Count>
void stack(int n, const Block (&blocks)[Count], Pair finalNorm) {
    auto x = s->state;
    auto y = s->y;
    auto z = s->tmp + 3 * C;
    memset(s->tmp, 0, 3 * C * sizeof(float));
    memset(z + n * C, 0, 3 * C * sizeof(float));
    static_assert(MaxTokens <= decltype(Tile::compact)::capacity);
    for (const auto &b : blocks) {
        const auto begin = now();
        compactAttention<false>(x, n, b.norm1, b.qkv);
        stats.attention += now() - begin;
        dense<C, Add>(y, x, n, b.att);
        rows(n, [&](int t) { norm<C>(x + t * C, z + t * C, b.norm2); });
        auto convolve = [&](int t, float *out) {
            const float *a[7];
            for (int j = 0; j < 7; j++)
                a[j] = s->tmp + (t + j) * C;
            const float *w = fp(b.dw.w);
            for (int i = 0; i < C; i++) {
                float f = fp(b.dw.b)[i];
                for (int j = 0; j < 7; j++)
                    f += w[j * C + i] * a[j][i];
                out[i] = f;
            }
        };
#ifdef CHIBI_MAPPED
        // Quantize each convolution output before evicting it from SRAM.
        auto expansion = now();
        mappedDense<C, Gelu>(
            [&](int t, int8_t *q) {
                float row[C];
                convolve(t, row);
                return quantize(row, q, C);
            },
            s->wide, n, b.expand);
        stats.matrix += now() - expansion;
#else
        rows(n, [&](int t) { convolve(t, y + t * C); });
        dense<C, Gelu>(y, s->wide, n, b.expand);
#endif
        // StopWatch r2: reuse the float activation store for GELU. The lookup
        // and quantization are the same, without a second 120 KiB index array.
        dense<640, Add>(s->wide, x, n, b.project);
    }
    rows(n, [&](int t) { norm<C>(x + t * C, s->state + t * C, finalNorm); });
}
#include "fit.inc"
int durations(int n, const int *id, int *counts) {
    memcpy(s->enc, s->state, n * C * sizeof(float));
    // Use 3 consecutive rows as the input of each duration convolution.
    // Overlapping windows need their own per-window activation scale.
    for (int layer = 0; layer < 2; layer++) {
        const int width = layer ? 128 : C;
        auto a = s->tmp;
        memset(a, 0, width * sizeof(float));
        memcpy(a + width, layer ? s->y : s->enc, n * width * sizeof(float));
        memset(a + (n + 1) * width, 0, width * sizeof(float));
#ifdef CHIBI_MAPPED
        auto window = [&](int t, int8_t *q) { return quantize(a + t * width, q, 3 * width); };
        if (!layer)
            mappedDense<576, Gelu>(window, s->y, n, conv1);
        else
            mappedDense<384, Gelu>(window, s->y, n, conv2);
#else
        for (int i = 0; i < n; i++)
            memcpy(s->wide + i * 3 * width, a + i * width, 3 * width * sizeof(float));
        if (!layer)
            dense<576, Gelu>(s->wide, s->y, n, conv1);
        else
            dense<384, Gelu>(s->wide, s->y, n, conv2);
#endif
        for (int i = 0; i < n; i++)
            norm<128>(s->y + i * 128, s->y + i * 128, layer ? duration_norm2 : duration_norm1);
    }
    int frames = 0;
    for (int i = 0; i < n; i++) {
        float d[2];
        small(s->y + i * 128, d, duration_out, 128, 2);
        bool keep = id[i] == 1 || id[i] == 2 || id[i] == 4 || id[i] >= 8 || d[1] > 0;
        counts[i] = keep ? std::max(1, nearest(expm1f(std::clamp(d[0], 0.f, 5.993961f)))) : 0;
        frames += counts[i];
    }
    return frames;
}
#if !defined(CHIBI_TEACHER) && CHIBI_DISTILL
#include "decoder.inc"
#endif
int hex(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}
} // namespace

uint32_t scratchBytes() { return sizeof(Scratch); }
uint32_t tileBytes() { return sizeof(Tile); }
uint32_t workerStackLeft() {
#ifdef ESP_PLATFORM
    return worker ? static_cast<uint32_t>(uxTaskGetStackHighWaterMark(worker)) : 0;
#else
    return 0;
#endif
}
static_assert(after(f0Out) == DecoderBytes);
static_assert(sizeof(Scratch) + 2 * sizeof(Tile) + 20480 <= 3 * 1024 * 1024);
bool init(const void *weights, int bytes, int decoderBytes) {
    // Single producer and no replacement while a worker exists.
    if (arena || !weights || (uintptr_t(weights) & 15u)
        || bytes != WeightBytes || decoderBytes != DecoderBytes)
        return false;
#ifdef ESP_PLATFORM
    if (!chibi_decoder || (uintptr_t(chibi_decoder) & 15u))
        return false;
    constexpr unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    auto fail = [] {
        if (finished) vSemaphoreDelete(finished);
        finished = nullptr;
        for (auto &t : local) {
            if (t) heap_caps_free(t);
            t = nullptr;
        }
        if (arena) heap_caps_free(arena);
        arena = nullptr;
        s = nullptr;
        model = nullptr;
        return false;
    };
    // A single largest block is the constraint. Reserve it before tiles.
    void *raw = heap_caps_aligned_alloc(128, sizeof(Scratch), caps);
    if (!raw) return false;
    arena = ::new (raw) Scratch;
    for (auto &tile : local) {
        raw = heap_caps_aligned_alloc(128, sizeof(Tile), caps);
        if (!raw) return fail();
        tile = ::new (raw) Tile;
    }
    finished = xSemaphoreCreateBinary();
    if (!finished) return fail();
    // Allocate the worker only after every other fallible allocation.
    // A failure leaves no sleeping task and no dangling callback.
    if (xTaskCreatePinnedToCoreWithCaps(otherCore, "tts_worker", 20480, nullptr,
                                         5, &worker, 1, caps) != pdPASS) {
        worker = nullptr;
        return fail();
    }
#else
    FILE *f = fopen("work/decoder.bin", "rb");
    if (!f) return false;
    bool loaded = fread(chibi_decoder, 1, sizeof chibi_decoder, f) == sizeof chibi_decoder
                  && fgetc(f) == EOF && !ferror(f);
    fclose(f);
    if (!loaded) return false;
    arena = new Scratch;
    for (auto &tile : local) tile = new Tile;
#endif
    model = static_cast<const int8_t *>(weights);
    enterGraph();
    for (int i = 0; i < 1025; i++) {
        float x = (i - 512) * .01f;
        gelus[i] = .5f * x * (1 + erff(x * .70710678f));
    }
    for (int t = 0; t < MaxTokens; t++)
        for (int i = 0; i < 48; i += 2) {
            float theta = t * powf(10000.f, -i / 48.f);
            s->rot[t][i] = cosf(theta);
            s->rot[t][i + 1] = sinf(theta);
        }
    synthInit();
    printf("distill weights=%d scratch=%u tiles=%u worker=%d frames=%d\n",
           WeightBytes, unsigned(sizeof(Scratch)), unsigned(2 * sizeof(Tile)), 20480, F);
    return true;
}

Result speak(const char *line, bool fast, bool distilled) {
    if (!distilled || !s || !model) return {};
    fast = true;
    auto start = now();
    stats = {};
    if (!line || strncmp(line, "S ", 2))
        return {};
    line += 2;
    size_t len = strlen(line);
    if (len < 6 || len % 2 || len > 2 * MaxTokens)
        return {};
    int n = len / 2;
    int id[MaxTokens], counts[MaxTokens];
    bool phone = false;
    for (int t = 0; t < n; t++) {
        int hi = hex(line[2 * t]), lo = hex(line[2 * t + 1]);
        if (hi < 0 || lo < 0)
            return {};
        int v = hi * 16 + lo;
        id[t] = v >> 2;
        if (id[t] >= 53 || !id[t] || (id[t] == 1) != (t == 0) || (id[t] == 2) != (t == n - 1))
            return {};
        phone |= id[t] >= 8;
        for (int i = 0; i < C; i++)
            s->state[t * C + i] = fp(tokens)[id[t] * C + i] + fp(stress)[(v & 3) * C + i] + fp(voices)[C + i];
    }
    if (!phone)
        return {};
    stack(n, encoder, encoder_norm);
    int frames = durations(n, id, counts);
    if (frames < 1) return {};
    stats.requiredFrames = frames;
    if (frames > F && !fitPhrase(n, counts, frames)) return stats;
    auto encoded = now();
    const int outputFrames = frames;
    int reduced[MaxTokens];
    int64_t predicted;
    decode(n, id, counts, reduced, frames, predicted);
    if (fast) {
        // Expand in reverse so each frame can be interpolated in place.
        int src = frames, dst = outputFrames;
        for (int t = n - 1; t >= 0; t--) {
            int k = counts[t], m = reduced[t];
            src -= m;
            dst -= k;
            for (int j = k - 1; j >= 0; j--) {
                float r = k < 2 ? 0.f : float(j * (m - 1)) / (k - 1);
                int lo = src + int(r), hi = std::min(lo + 1, src + m - 1);
                float f = r - int(r);
                auto interp = [&](float *a, int width) {
                    for (int i = 0; i < width; i++)
                        a[(dst + j) * width + i] = a[lo * width + i] * (1 - f) + a[hi * width + i] * f;
                };
                interp(s->h, 98);
                interp(s->g, 36);
                if (distilled)
                    interp(s->pitch, 1);
            }
        }
        frames = outputFrames;
    }
    // The encoder, decoder and pitch jobs have all joined. No more graph
    // reads until the RenderScope destructor restores it for the next read.
    RenderScope active;
    auto &waveform = arena->render;
    auto features = now();
#if 1
    if (fast) {
        // The worker starts on noise, then helps with the harmonic signal.
        // Until the pulse train is ready no chunk can be claimed. If the
        // worker finishes early, the producer can still render all chunks.
        // The previous both() has joined. No other task can see this reset.
        voicedNext.store(F, std::memory_order_relaxed);
        both([&](int core) {
            if (core)
#ifdef CHIBI_MAPPED
                renderNoise(frames, arena->g, waveform.source[1], waveform.audio[1], reinterpret_cast<float*>(local[core]));
#else
                renderNoise(frames, arena->g, waveform.source[1], waveform.audio[1]);
#endif
            else {
                excite(frames, arena->pitch, waveform.source[0]);
                voicedNext.exchange(0, std::memory_order_acq_rel);
            }
#ifdef CHIBI_MAPPED
            constexpr int chunk = 20;
#else
            constexpr int chunk = 24;
#endif
            for (;;) {
                int start = voicedNext.fetch_add(chunk, std::memory_order_acq_rel);
                if (start >= frames)
                    break;
#ifdef CHIBI_MAPPED
                renderVoiced(frames, arena->h, waveform.source[0], waveform.audio[0], start, std::min(frames, start + chunk), reinterpret_cast<float*>(local[core]));
#else
                renderVoiced(frames, arena->h, waveform.source[0], waveform.audio[0], start, std::min(frames, start + chunk));
#endif
            }
        });
    }
#endif
    const int samples = frames * Hop;
    float *wave = waveform.audio[0];
    float peaks[2];
    both([&](int core) {
        float peak = .99f;
        for (int i = core * samples / 2; i < (core + 1) * samples / 2; i++) {
            float v = waveform.audio[0][i] + waveform.audio[1][i];
            int edge = i < counts[0] * 128 ? counts[0] * 64 : counts[n - 1] * 64;
            int pos = i < counts[0] * 128 ? i : samples - i;
            if (pos < 2 * edge)
                v *= pos <= edge ? 0.f : .5f - .5f * cosf(3.14159265f * (pos - edge) / edge);
            wave[i] = v;
            peak = std::max(peak, fabsf(v));
        }
        peaks[core] = peak;
    });
    float gain = 32438.f / std::max(peaks[0], peaks[1]);
    both([&](int core) {
        for (int i = core * samples / 2; i < (core + 1) * samples / 2; i++)
            arena->pcm[i] = nearest(wave[i] * gain);
    });
    // Align the mouth to the original token durations, even in FAST mode.
    int frame = 0;
    for (int t = 0; t < n; ++t) {
        const int vowel = id[t] >= 8 && id[t] < 18 ? (id[t] - 8) % 5 : -1;
        for (int j = 0; j < counts[t]; ++j, ++frame) {
            int amplitude = 0;
            for (int i = 0; i < Hop; i += 4)
                amplitude += std::abs(int(arena->pcm[frame * Hop + i]));
            amplitude /= Hop / 4;
            if (amplitude < 260 || id[t] < 8 || id[t] == 35 || id[t] == 36 || id[t] == 28)
                stats.mouth[frame] = 0;
            else if (vowel >= 0)
                stats.mouth[frame] = 6 + 2 * vowel + (amplitude > 3500);
            else
                stats.mouth[frame] = std::min(3, 1 + amplitude / 1500);
        }
    }
    stats.pcm = arena->pcm;
    stats.samples = samples;
    auto end = now();
    stats.elapsed = end - start;
    stats.encoder = encoded - start;
    stats.prosody = predicted - encoded;
    stats.acoustic = features - predicted;
    stats.vocoder = end - features;
    return stats;
}
} // namespace chibi

#ifdef CHIBI_YOMI
#include "yomi.inc"
#endif
