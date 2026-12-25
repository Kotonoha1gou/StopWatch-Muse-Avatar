// SPDX-License-Identifier: Apache-2.0
// Modified by KotoBox for StopWatch/Muse: tile-wise packed yomi reader.
// StopWatch r2: keep float activations in Graph::wide through projection.
// Each core quantizes half the rows. Both cores can then use both sets of
// activations while streaming disjoint, contiguous weight ranges from flash.
// Wide projections trade output columns for more resident input rows.
// For 640 and 1024 features a pair of tiles can hold 128 and 80 rows.
template <int K> inline auto &matrixTile(int core) {
    if constexpr (K == 640 || K == 1024)
        return local[core]->projection;
    else
        return local[core]->fc;
}

// Decode chibi-tts-esp32 pack_yomi.py's 20-byte blocks, not GGUF.
// Unlike a GGUF Q4_1 blob, mul and offset here are signed Q7 integers.
// A block represents the low nibbles first, then the high nibbles.
// Both ends of every request are block boundaries, including partial QKV.
inline void yomiUnpack(int8_t *dst, const int8_t *src, int count) {
    struct BlockQ7 { int16_t mul, offset; uint8_t codes[16]; };
    static_assert(sizeof(BlockQ7) == 20);
    for (int i = 0; i < count; i += 32, src += 20) {
        BlockQ7 block;
        memcpy(&block, src, sizeof(block));
        const int bias = block.offset + 64;
        auto value = [&](int q) {
            return int8_t(std::clamp((q * block.mul + bias) >> 7, -127, 127));
        };
        for (int j = 0; j < 16; ++j) {
            const uint8_t q = block.codes[j];
            dst[i + j] = value(q & 15);
            dst[i + j + 16] = value(q >> 4);
        }
    }
}

template <int K, Mode mode, int ExpandedBase = -1, int PackedBase = -1, class Source> void mappedDense(Source inputRow, float *y, int n, Dense d) {
    constexpr int rowsPerCore = std::min(256, int(sizeof(matrixTile<K>(0).x) / K));
    constexpr int cols = (sizeof(matrixTile<K>(0).weights) / K) & ~7;
    const float *b = fp(d.b), *scale = fp(d.scale);
    for (int base = 0; base < n; base += 2 * rowsPerCore) {
        const int count = std::min(2 * rowsPerCore, n - base);
        both([&](int core) {
            auto &tile = matrixTile<K>(core);
            const int first = count * core / 2, last = count * (core + 1) / 2;
            for (int t = first; t < last; t++)
                tile.scales[t - first] = inputRow(base + t, tile.x + (t - first) * K);
        });
        both([&](int core) {
            const int mid = (d.out / 2 + 3) & ~7;
            const int end = core ? d.out : mid;
            auto *weights = matrixTile<K>(core).weights;
            for (int j0 = core ? mid : 0; j0 < end; j0 += cols) {
                const int width = std::min(cols, end - j0);
                // Fetch each scale and bias once, outside the hot dot loop.
                float bias[cols], gain[cols];
                memcpy(bias, b + j0, width * sizeof(float));
                memcpy(gain, scale + j0, width * sizeof(float));
                if constexpr (PackedBase >= 0) {
                    static_assert(ExpandedBase >= 0 && K % 32 == 0);
                    // d.w is a virtual int8 offset and may exceed the mapped size.
                    // Convert it *before* forming a pointer into flash.
                    const int block = (d.w + j0 * K - ExpandedBase) / 32;
                    yomiUnpack(weights, model + PackedBase + block * 20, width * K);
                } else {
                    copyAligned(weights, model + d.w + j0 * K, width * K);
                }
                for (int half = 0; half < 2; ++half) {
                    const auto &in = matrixTile<K>(half);
                    const int first = count * half / 2, last = count * (half + 1) / 2;
                    for (int t = first; t < last; t++) {
                        auto *dst = y + (base + t) * d.out + j0;
                        const float a = in.scales[t - first];
                        const auto *input = in.x + (t - first) * K;
#pragma GCC unroll 2
                        for (int j = 0; j < width; ++j) {
                            const int v = dot<K>(input, weights + j * K);
                            float z = bias[j] + float(v) * (a * gain[j]);
                            if constexpr (mode == Gelu)
                                z = gelu(z);
                            if constexpr (mode == Relu)
                                z = std::max(z, 0.f);
                            if constexpr (mode == Add)
                                z += dst[j];
                            dst[j] = z;
                        }
                    }
                }
            }
        });
    }
}
