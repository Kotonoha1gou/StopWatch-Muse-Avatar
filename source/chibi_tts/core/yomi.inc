// SPDX-License-Identifier: Apache-2.0
// Modified by KotoBox for StopWatch/Muse: tile-wise packed yomi reader.
// Port of chibi-runtime crates/yomi and js/frontend.js (Copyright 2026 Sakasegawa).
// Modified by ailog for ESP32 memory limits and two-core inference.
// Included in tts.cpp to reuse both cores, the PIE kernels, and TTS scratch.
// read() and speak() are exclusively owned by the same producer task.
#include "yomi.h"
#ifdef ESP_PLATFORM
#include "esp_rom_crc.h"
#else
#include <zlib.h>
#endif
namespace chibi::yomi {
namespace {
struct Attention {
    Dense qkv, out;
};
struct Layer {
    Pair pre;
    Attention self;
    Pair post;
    Attention cross;
    Pair ff;
    Dense up, down;
};
namespace w {
#include "yomi_layout.h"
}
constexpr int D = 256, Limit = 16, Slots = 6, MaxMora = 96, MaxRows = Limit * Slots;
// StopWatch r2: the CTC decoder and accent model both reuse these arrays.
// S3 attention reads probabilities in 32-element blocks, including padding.
static_assert(MaxRows == S3Rows && MaxRows % 32 == 0 && MaxMora <= MaxRows);
static_assert(MaxRows * D <= StateFloats && MaxRows * 1024 <= F * 640);
static_assert(Limit * D <= MaxTokens * C && Limit * D <= TempFloats);
static_assert(MaxRows * 64 <= sizeof(Tile::fc.weights) && MaxRows * 64 <= sizeof(Tile::fc.x));
const int8_t *weights;

#ifdef CHIBI_MAPPED
// The P4 header describes the pre-stripe matrix layout, with 60 packed
// bytes per character and up to 127 bytes of *virtual* padding. No stripe
// or transpose is present in the stored blob. S3 kernels keep row order.
constexpr int matrixStart = w::packedBegin + w::numChars * 60;
static_assert(w::packedBegin == w::chars && w::widen.w >= matrixStart
              && w::widen.w - matrixStart < 128);
static_assert((w::packedSize - matrixStart) % 20 == 0);
static_assert((w::packedSize - matrixStart) / 20 * 32 == w::expandedSize - w::widen.w);
constexpr bool validDense(Dense d) {
    return d.in > 0 && d.out > 0 && d.in % 32 == 0
        && d.w >= w::widen.w && (d.w - w::widen.w) % 32 == 0
        && d.w + d.in * d.out <= w::expandedSize
        && d.b >= 0 && d.b + d.out * 4 <= w::packedBegin
        && d.scale >= 0 && d.scale + d.out * 4 <= w::packedBegin;
}
template <size_t L> constexpr bool validLayers(const Layer (&layers)[L], bool cross) {
    for (const auto &l : layers) {
        if (!validDense(l.self.qkv) || !validDense(l.self.out)
            || !validDense(l.up) || !validDense(l.down)) return false;
        if (cross && (!validDense(l.cross.qkv) || !validDense(l.cross.out))) return false;
    }
    return true;
}
static_assert(validDense(w::widen) && validDense(w::expand)
              && validLayers(w::encoder, false) && validLayers(w::slot, false)
              && validLayers(w::accent, true));
#endif
template <int K, Mode mode>
inline void yomiDense(const float *x, float *y, int n, Dense d) {
#ifdef CHIBI_MAPPED
    const auto start = now();
    mappedDense<K, mode, w::widen.w, matrixStart>(
        [&](int t, int8_t *row) { return quantize(x + t * K, row, K); }, y, n, d);
    stats.matrix += now() - start;
#else
    dense<K, mode>(x, y, n, d);
#endif
}

template <int N> void lookup(int row, int off, int scale, float *dst, bool add) {
    float a = fp(scale)[row];
    auto p = model + off + row * N;
    for (int i = 0; i < N; i++)
        dst[i] = (add ? dst[i] : 0) + p[i] * a;
}
int argmax(const float *x, int n) { return int(std::max_element(x, x + n) - x); }
void attend(float *state, float *temp, int n, Pair normData, Attention a, int memory = 0) {
    rows(n, [&](int i) { norm<D>(state + i * D, temp + i * D, normData); });
    int m = memory ? memory : n;
    auto q = s->wide;
#ifndef CHIBI_MAPPED
    if (hot && (memory ? n + 2 * m : n * 3) * D <= HotFloats)
        q = hot;
#endif
    auto kv = q + D;
    int qStep = 3 * D, kvStep = qStep;
    if (memory) {
        Dense d = a.qkv;
        d.out = D;
        yomiDense<D, Set>(temp, q, n, d);
        qStep = D;
        kvStep = 2 * D;
        kv = q + n * D;
        d.w += D * D;
        d.b += D * 4;
        d.scale += D * 4;
        d.out = 2 * D;
        yomiDense<D, Set>(s->enc, kv, m, d);
    } else
        yomiDense<D, Set>(temp, q, n, a.qkv);
    // 64 channels per head. Keep each head's scores and values in SRAM.
    both([&](int core) {
        auto &tile = local[core]->fc;
        auto keys = tile.weights;
        auto values = tile.x;
        const int padded = (m + 31) & ~31;
        alignas(16) int8_t query[64], prob[MaxRows] = {};
        float scores[MaxRows], ks[MaxRows], vs[64];
        for (int h = core * 64; h < D; h += 128) {
            for (int j = 0; j < m; j++)
                ks[j] = quantize(kv + j * kvStep + h, keys + j * 64, 64);
#ifdef CHIBI_MAPPED
            float multiplier[64];
            std::fill_n(vs, 64, 1e-8f);
            for (int j = 0; j < m; ++j) {
                const auto *v = kv + j * kvStep + h + D;
                for (int i = 0; i < 64; ++i)
                    vs[i] = std::max(vs[i], fabsf(v[i]));
            }
            for (int i = 0; i < 64; ++i) {
                multiplier[i] = 127 / vs[i];
                vs[i] /= 127;
                memset(values + i * padded + m, 0, padded - m);
            }
            for (int j = 0; j < m; ++j) {
                const auto *v = kv + j * kvStep + h + D;
                for (int i = 0; i < 64; ++i)
                    values[i * padded + j] = nearest(v[i] * multiplier[i]);
            }
#else
            for (int i = 0; i < 64; i += 16) {
                float factors[16] = {};
                for (int j = 0; j < m; ++j) {
                    auto src = kv + j * kvStep + h + D + i;
#pragma GCC unroll 4
                    for (int k = 0; k < 16; ++k)
                        factors[k] = std::max(factors[k], fabsf(src[k]));
                }
                for (int k = 0; k < 16; ++k) {
                    float peak = std::max(factors[k], 1e-8f);
                    vs[i + k] = peak / 127;
                    factors[k] = 127 / peak;
                }
                auto dst = values + i * padded;
                for (int j = 0; j < m; ++j) {
                    auto src = kv + j * kvStep + h + D + i;
#pragma GCC unroll 4
                    for (int k = 0; k < 16; ++k)
                        dst[j * 16 + k] = nearest(src[k] * factors[k]);
                }
                memset(dst + m * 16, 0, (padded - m) * 16);
            }
#endif
            for (int r = 0; r < n; r++) {
                float scale = quantize(q + r * qStep + h, query, 64) * .125f;
                float best = -1e30f;
                for (int j = 0; j < m; j++) {
                    scores[j] = dot<64>(query, keys + j * 64) * scale * ks[j];
                    best = std::max(best, scores[j]);
                }
                int sum = 0;
                for (int j = 0; j < m; j++) {
                    float v = scores[j] - best;
                    prob[j] = v < -5.54f ? 0 : nearest(127 * fastExp(v));
                    sum += prob[j];
                }
                float inv = 1.f / sum;
#ifndef CHIBI_MAPPED
                for (int i = 0; i < 64; i += 16) {
                    alignas(16) int total[16];
                    mac16(prob, values + i * padded, padded, total);
#pragma GCC unroll 4
                    for (int k = 0; k < 16; ++k)
                        temp[r * D + h + i + k] = total[k] * inv * vs[i + k];
                }
#else
                for (int i = 0; i < 64; i++) {
                    int total = 0;
                    for (int j = 0; j < padded; j += 32)
                        total += dot<32>(prob + j, values + i * padded + j);
                    temp[r * D + h + i] = total * inv * vs[i];
                }
#endif
            }
        }
    });
    yomiDense<D, Add>(temp, state, n, a.out);
}
#ifdef CHIBI_MAPPED
#include "s3/reading.inc"
#else
#include "sparse.inc"
#endif
void layer(int n, const Layer &l, int memory = 0) {
    float *state = s->state, *temp = s->y;
#ifdef CHIBI_MAPPED
    const int bytes = n * D * sizeof(float);
    if (bytes <= ExtraBytes && extra[0] && extra[1]) {
        state = reinterpret_cast<float *>(extra[0]);
        temp = reinterpret_cast<float *>(extra[1]);
        memcpy(state, s->state, bytes);
    }
#endif
    attend(state, temp, n, l.pre, l.self);
    if (memory)
        attend(state, temp, n, l.post, l.cross, memory);
    rows(n, [&](int i) { norm<D>(state + i * D, temp + i * D, memory ? l.ff : l.post); });
#ifdef CHIBI_MAPPED
    yomiDense<D, Relu>(temp, s->wide, n, l.up);
    yomiDense<1024, Add>(s->wide, state, n, l.down);
    if (state != s->state)
        memcpy(s->state, state, bytes);
#else
    auto wide = hot && n * 1024 <= HotFloats ? hot : s->wide;
    yomiDense<D, Relu>(temp, wide, n, l.up);
    if (l.down.w == w::slot[0].down.w || l.down.w == w::slot[1].down.w)
        yomiDense<1024, Add>(wide, state, n, l.down);
    else
        sparseDown(n, l.down, wide);
#endif
}
bool letter(unsigned c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
int dictionary(const char *key) {
    auto index = reinterpret_cast<const uint32_t *>(model + w::wordOffsets);
    int lo = 0, hi = w::wordCount;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        auto p = (const char *)model + w::words + index[mid];
        int diff = strcmp(key, p);
        if (!diff)
            return w::words + index[mid] + strlen(p) + 1;
        if (diff > 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return -1;
}
int normalize(const char *text, uint32_t *out, int &ending) {
    uint32_t raw[Limit + 1] = {};
    int size = 0;
    auto p = (const uint8_t *)text;
    while (*p) {
        uint32_t c = *p++;
        if (c >= 128) {
            int n = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : 1;
            if (c < 0xc2 || c > 0xf4)
                return 0;
            c &= (1u << (6 - n)) - 1;
            for (int j = 0; j < n; j++) {
                if ((*p & 192) != 128)
                    return 0;
                c = (c << 6) | (*p++ & 63);
            }
            if ((n == 2 && c < 2048) || (n == 3 && c < 65536) || (c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff)
                return 0;
        }
        if (c >= 0xff01 && c <= 0xff5e)
            c -= 0xfee0;
        if (c == 0x3000 || c == 9)
            c = 32;
        if (c == 32 && (!size || raw[size - 1] == 32))
            continue;
        if (size == Limit || c < 32)
            return 0;
        raw[size++] = c;
    }
    if (size && raw[size - 1] == 32)
        size--;
    if (!size)
        return 0;
    uint32_t last = raw[size - 1];
    if (last != '!' && last != '?' && last != U'。' && last != U'、' && last != ',' && last != U'…' &&
        last != '.') {
        if (size == Limit)
            return 0;
        raw[size++] = U'。';
    }
    ending = 5;
    for (int i = size - 1; i >= 0; i--) {
        auto c = raw[i];
        if (c == '?') {
            ending = 6;
            break;
        }
        if (c == '!')
            ending = 7;
        else if (c != U'。' && c != U'、' && c != ' ' && c != ',' && c != U'」')
            break;
    }
    int n = 0;
    for (int i = 0; i < size;) {
        if (letter(raw[i])) {
            char key[Limit + 1] = {};
            int chosen = -1, stop = i;
            for (int j = i; j < size && (letter(raw[j]) || raw[j] == ' '); j++) {
                key[j - i] = char(raw[j] | 32);
                if (letter(raw[j]) && (j + 1 == size || !letter(raw[j + 1]))) {
                    int off = dictionary(key);
                    if (off >= 0) {
                        chosen = off;
                        stop = j + 1;
                    }
                }
            }
            if (chosen >= 0) {
                for (auto a = model + chosen; *a; a++) {
                    if (n == Limit)
                        return 0;
                    out[n++] = w::kana[int(*a)];
                }
                i = stop;
                continue;
            }
            while (i < size && letter(raw[i])) {
                if (n == Limit)
                    return 0;
                out[n++] = raw[i++];
            }
        } else {
            if (n == Limit)
                return 0;
            out[n++] = raw[i++];
        }
    }
    return n;
}
struct Syllable {
    int id, onset, end, pitch, sep;
    bool fall, longer, quiet;
};
bool phones(Syllable *m, int count, int ending, Reading &out) {
    int start = 0;
    while (start < count) {
        int end = start, drop = -1, vowel = 0;
        do {
            auto &a = m[end];
            if (a.fall && drop < 0)
                drop = end;
            if (!a.end)
                a.end = end > start && m[end - 1].end == 35 ? 35 : vowel;
            if (!a.end)
                return false;
            if (a.longer && end && !a.onset) {
                int prev = m[end - 1].end;
                if ((prev == 12 && a.end == 10) || (prev == 11 && a.end == 9))
                    a.end = prev;
            }
            if (a.end >= 8 && a.end <= 12)
                vowel = a.end;
        } while (!m[end++].sep && end < count);
        if (drop == end - 1)
            drop = -1;
        for (int j = start; j < end; j++) {
            bool high = drop == start ? j == start : j > start && (drop < 0 || j <= drop);
            m[j].pitch = (j == drop || (j == end - 1 && m[j].fall)) ? 3 : high ? 2 : 1;
        }
        start = end;
    }
    auto voiceless = [](int c) {
        return c == 18 || c == 20 || c == 22 || c == 25 || c == 27 || c == 32 || c == 37 || c == 38 ||
               c == 39 || c == 40 || c == 42 || c == 44 || c == 48 || c == 49 || c == 51;
    };
    auto candidate = [&](int k) { return (m[k].end == 9 || m[k].end == 10) && voiceless(m[k].onset); };
    auto final = [&](int k) { return k + 1 == count || m[k].sep == 5; };
    auto can = [&](int k) {
        return final(k) ? m[k].onset == 20 && m[k].end == 10
                        : m[k].pitch != 3 && m[k + 1].end != 36 && voiceless(m[k + 1].onset);
    };
    for (int i = 0; i < count; i++) {
        if (!candidate(i) || (i && m[i - 1].quiet) || !can(i))
            continue;
        if (!final(i)) {
            int c = m[i + 1].onset;
            if ((c == 20 || c == 37 || c == 25 || c == 32 || c == 42 || c == 48) && candidate(i + 1) &&
                can(i + 1))
                ++i;
        }
        m[i].quiet = true;
    }
    char *p = out.phones;
    *p++ = 'S';
    *p++ = ' ';
    auto emit = [&](int id, int pitch) {
        if (p - out.phones >= 2 + MaxTokens * 2)
            return false;
        constexpr char hex[] = "0123456789abcdef";
        *p++ = hex[id >> 2];
        *p++ = hex[(id % 4) * 4 + pitch];
        return true;
    };
    emit(1, 0);
    for (int i = 0; i < count; i++) {
        auto &a = m[i];
        if (a.onset && !emit(a.onset, a.pitch))
            return false;
        if (!emit(a.end + (a.quiet ? 5 : 0), a.pitch))
            return false;
        if (a.sep && !emit(a.sep, 0))
            return false;
    }
    return emit(ending, 0) && emit(2, 0);
}
#ifndef CHIBI_MAPPED
alignas(16) int8_t readWeights[92][D];
float readScales[92];
#endif
bool infer(const char *text, Reading &out, bool compactReading) {
    uint32_t ids[Limit];
    int ending = 0, n = normalize(text, ids, ending);
    if (!n)
        return false;
#ifdef CHIBI_MAPPED
    if (compactReading) {
        for (int i=0; i<n; ++i) {
            auto c=ids[i];
            // Preserve context for counters and ambiguous verb readings.
            if ((c>='0' && c<='9') ||
                (c>=0x3400 && c<=0x9fff && i+1<n && ids[i+1]==U'れ')) {
                compactReading=false;
                break;
            }
            if (c<0x3400 || c>0x9fff) continue;
            if (!i) continue;
            auto prev=ids[i-1];
            bool compound=i>=2 && ids[i-2]>=0x3400 && ids[i-2]<=0x9fff &&
                prev>=U'ぁ' && prev<=U'ゖ' && prev!=U'と' && prev!=U'の' &&
                prev!=U'に' && prev!=U'で' && prev!=U'は' && prev!=U'を' && prev!=U'も';
            if (compound || prev==U'お' || prev==U'ご' || prev==U'が') {
                compactReading=false;
                break;
            }
        }
    }
#endif
    auto alphabet = reinterpret_cast<const uint32_t *>(model + w::alphabet);
    for (int i = 0; i < n; i++) {
        // SPDX-License-Identifier: Apache-2.0
        // Only expand the 96 values that correspond to the character being read.
        // Use precisely the same Q7 affine transform as the original startup path.
        const auto end = alphabet + w::numChars;
        const auto entry = std::lower_bound(alphabet + 2, end, ids[i]);
        const int j = entry != end && *entry == ids[i] ? int(entry - alphabet) : 1;
        const float scale = fp(w::charsScale)[j];
        for (int t = 0; t < 3; ++t) {
            struct Block { int16_t mul, offset; uint8_t q[16]; } block;
            static_assert(sizeof(Block) == 20);
            memcpy(&block, model + w::chars + j * 60 + t * 20, sizeof(block));
            auto decode = [&](int v) {
                return std::clamp((v * block.mul + block.offset + 64) >> 7, -127, 127) * scale;
            };
            auto out = s->y + i * 96 + t * 32;
            for (int h = 0; h < 16; ++h) {
                out[h] = decode(block.q[h] & 15);
                out[h + 16] = decode(block.q[h] >> 4);
            }
        }
    }
    yomiDense<96, Set>(s->y, s->state, n, w::widen);
    for (int i = 0; i < n; i++)
        lookup<D>(i, w::pos, w::posScale, s->state + i * D, true);
    for (auto &l : w::encoder)
        layer(n, l);
    memcpy(s->enc, s->state, n * D * sizeof(float));
    // The contextual character encoder and accent decoder always see
    // the full text. In the compact path, unambiguous kana already specify their
    // reading. Reserve the neural CTC slots for kanji, numbers, particles
    // and other characters requiring a reading decision.
    uint8_t symbols[MaxRows + 1] = {}, which[Limit];
    // Ambiguous particles are usually resolved by the contextual
    // embedding. A small margin needs the full slot decoder and context.
    int unknown = 0;
    for (int i = 0; i < n; i++) {
        auto c = ids[i];
#ifdef CHIBI_MAPPED
        // The slot decoder may align some kanji sounds with adjacent kana.
        // Keep these kana in the neural decoder, including voiced okurigana.
        auto kanji = [&](int j) { return j >= 0 && j < n && ids[j] >= 0x3400 && ids[j] <= 0x9fff; };
        bool particle = c == U'の' || c == U'を' || c == U'に' || c == U'と' ||
                        c == U'で' || c == U'も' || c == U'は' || c == U'へ';
        bool adjacent = (kanji(i-1) || kanji(i+1)) && !particle && c>=U'ぁ' && c<=U'ー';
        if (kanji(i-2) && ids[i-1] >= U'ぁ' && ids[i-1] <= U'ゖ' && c>=U'ぁ' && c<=U'ゖ') {
            uint32_t v=ids[i-1];
            if ((v>=U'が' && v<=U'ぢ' && (v-U'が')%2==0) || v==U'づ' || v==U'で' || v==U'ど' ||
                v==U'ば' || v==U'び' || v==U'ぶ' || v==U'べ' || v==U'ぼ') adjacent=true;
        }
        if (compactReading && !adjacent) {
#else
        if (compactReading) {
#endif
            if (c == U'、' || c == U'。' || c == '!' || c == '?' || c == ',' || c == ' ')
                continue;
            if (c >= U'ぁ' && c <= U'ゖ' && c != U'は' && c != U'へ')
                c += 0x60;
            if (c >= U'ァ' && c <= U'ー') {
                for (int j = 1; j < 92; j++)
                    if (w::kana[j] == c) {
                        symbols[i * Slots + 3] = j;
                        break;
                    }
                if (symbols[i * Slots + 3])
                    continue;
            }
        }
        which[unknown] = i;
        memcpy(s->tmp + unknown * D, s->enc + i * D, D * sizeof(float));
        ++unknown;
    }
    if (unknown) {
        yomiDense<D, Set>(s->tmp, s->state, unknown, w::expand);
        int rowsN = unknown * Slots;
        for (int i = 0; i < rowsN; i++)
            lookup<D>(i % Slots, w::slots, w::slotsScale, s->state + i * D, true);
        if (compactReading) {
            int keep = 0;
            for (int j = 0; j < unknown; j++) {
                int ix = which[j];
                auto c = ids[ix];
                if (c == U'は' || c == U'へ') {
                    int one = 0, two = 0;
                    for (int t = 1; t < 92; t++) {
                        if (w::kana[t] == c + 0x60)
                            one = t;
                        if (w::kana[t] == (c == U'は' ? U'ワ' : U'エ'))
                            two = t;
                    }
                    float confidence[2] = {-1e30f, -1e30f};
                    bool uncertain = false;
                    for (int slot = 0; slot < Slots; slot++) {
                        float x[D];
                        norm<D>(s->state + (j * Slots + slot) * D, x, w::normRead);
                        for (int token : {one, two}) {
                            float score = fp(w::logits.b)[token];
                            auto a = fp(w::logits.w) + D * token;
                            for (int k = 0; k < D; k++)
                                score += x[k] * a[k];
                            confidence[token == two] = std::max(confidence[token == two], score);
                        }
                    }
                    uncertain = fabsf(confidence[0] - confidence[1]) < 2.f;
                    if (uncertain) {
                        memset(symbols, 0, sizeof symbols);
                        yomiDense<D, Set>(s->enc, s->state, n, w::expand);
                        for (int i = 0; i < n * Slots; i++)
                            lookup<D>(i % Slots, w::slots, w::slotsScale, s->state + i * D, true);
                        for (int i = 0; i < n; i++)
                            which[i] = i;
                        keep = n;
                        break;
                    }
                    symbols[ix * Slots + 3] = confidence[1] > confidence[0] ? two : one;
                } else {
                    if (keep != j)
                        memcpy(s->state + keep * Slots * D, s->state + j * Slots * D,
                               D * Slots * sizeof(float));
                    which[keep++] = ix;
                }
            }
            rowsN = keep * Slots;
        }
        if (rowsN) {
            for (auto &l : w::slot)
                layer(rowsN, l);

#ifdef CHIBI_MAPPED
            classifySlots(rowsN, which, symbols);
#else
            rows(rowsN, [&](int i) {
                float x[D], scores[92];
                norm<D>(s->state + i * D, x, w::normRead);
                // Both slot layers ran. Use the quantized readout only for
                // well-separated winners. Recheck close scores in float.
                if (compactReading) {
                    alignas(16) int8_t q[D];
                    float scale = quantize(x, q, D);
                    float best = -1e30f, second = -1e30f;
                    int label = 0;
                    for (int j = 0; j < 92; ++j) {
                        float score = fp(w::logits.b)[j] + dot<D>(q, readWeights[j]) * scale * readScales[j];
                        if (score > best) {
                            second = best;
                            best = score;
                            label = j;
                        } else
                            second = std::max(score, second);
                    }
                    if (best - second > 0.5f) {
                        symbols[which[i / Slots] * Slots + i % Slots] = label;
                        return;
                    }
                }
                small(x, scores, w::logits, D, 92);
                symbols[which[i / Slots] * Slots + i % Slots] = argmax(scores, 92);
            });
#endif
        }
    }
    int size = 0, last = 0;
    for (int i = 0; i < n * Slots; ++i) {
        int best = symbols[i];
        if (best && best != last)
            symbols[size++] = best;
        last = best;
    }
    int count = 0;
    Syllable m[MaxMora] = {};
    for (int i = 0; i < size; i++) {
        int id = 1;
        for (int j = 2; j < 180; j++) {
            auto v = w::morae[j];
            if (v.first != symbols[i])
                continue;
            if (!v.second)
                id = j;
            else if (i + 1 < size && symbols[i + 1] == v.second) {
                id = j;
                i++;
                break;
            }
        }
        if (id == 1 || count >= MaxMora)
            return false;
        lookup<D>(id, w::mora, w::moraScale, s->state + count * D, false);
        lookup<D>(count, w::mpos, w::mposScale, s->state + count * D, true);
        m[count++] = {id, w::morae[id].onset, w::morae[id].end, 0, 0, false, false, false};
    }
    if (!count)
        return false;
    for (auto &l : w::accent)
        layer(count, l, n);
    char *p = out.tokens;
    for (int i = 0; i < count; i++) {
        float x[D], scores[3];
        norm<D>(s->state + i * D, x, w::normAccent);
        auto classify = [&](Pair head, int k) {
            small(x, scores, head, D, k);
            return argmax(scores, k);
        };
        auto &a = m[i];
        a.fall = classify(w::fall, 2);
        a.longer = classify(w::longVowel, 2);
        int b = i + 1 == count ? 0 : classify(w::boundary, 3);
        a.sep = b == 1 ? 3 : b == 2 ? 5 : 0;
        auto v = w::morae[a.id];
        if (p - out.tokens + 8 >= int(sizeof out.tokens))
            return false;
        for (int t : {v.first, v.second})
            if (t) {
                auto c = w::kana[t];
                *p++ = 0xe0 | (c >> 12);
                *p++ = 0x80 | ((c >> 6) & 63);
                *p++ = 0x80 | (c & 63);
            }
        if (a.fall)
            *p++ = 39;
        if (b)
            *p++ = b == 1 ? '/' : '_';
    }
    return phones(m, count, ending, out);
}
} // namespace
#ifdef CHIBI_MAPPED
bool initMapped(const int8_t *data, int bytes) {
    weights = nullptr;
    if (!data || (reinterpret_cast<uintptr_t>(data) & 3u) || bytes != w::packedSize)
        return false;
#ifdef ESP_PLATFORM
    if (esp_rom_crc32_le(0, reinterpret_cast<const uint8_t *>(data), bytes) != w::checksum)
        return false;
#else
    if (crc32(0, reinterpret_cast<const uint8_t *>(data), bytes) != w::checksum)
        return false;
#endif
#else
bool init(ReadAt read) {
    // Align the start of packed projection matrices with an L2 line.
    [[maybe_unused]] constexpr int pad = (128 - w::widen.w % 128) % 128;
    if (weights)
        return true;
#ifdef ESP_PLATFORM
    auto data = (int8_t *)heap_caps_aligned_alloc(128, w::expandedSize + pad, MALLOC_CAP_SPIRAM);
#else
    auto data = new int8_t[w::expandedSize];
#endif
    if (!data)
        return false;
#ifdef ESP_PLATFORM
    data += pad;
#endif
    auto src = data + w::expandedSize - w::packedSize;
    bool ok = read(0, src, w::packedSize);
#ifdef ESP_PLATFORM
    if (ok)
        ok = esp_rom_crc32_le(0, (const uint8_t *)src, w::packedSize) == w::checksum;
#else
    if (ok)
        ok = crc32(0, (const uint8_t *)src, w::packedSize) == w::checksum;
#endif
    if (!ok) {
#ifdef ESP_PLATFORM
        heap_caps_free(data - pad);
#else
        delete[] data;
#endif
        return false;
    }
    constexpr int prefix = w::packedBegin + w::numChars * 60;
    static_assert(prefix <= w::widen.w && w::widen.w - prefix < 128);
    static_assert((w::packedSize-prefix)*8 == (w::expandedSize-w::widen.w)*5);
    memmove(data, src, prefix);
    src += prefix;
    // Source and destination meet in the last blocks. Copy each block first.
    for (auto dst = data + w::widen.w; dst < data + w::expandedSize; dst += 32, src += 20) {
        struct {
            int16_t mul, offset;
            uint8_t q[16];
        } block;
        memcpy(&block, src, 20);
        auto cvt = [&](int x) { return std::clamp((x * block.mul + block.offset + 64) >> 7, -127, 127); };
        for (int j = 0; j < 16; j++) {
            dst[j] = cvt(block.q[j] & 15);
            dst[j + 16] = cvt(block.q[j] >> 4);
        }
    }
    stripe(data, w::widen);
    stripe(data, w::expand);
    auto pack = [&](const auto &layers, bool slot, bool accent) {
        for (const auto &l : layers) {
            for (auto d : {l.self.qkv, l.self.out, l.up})
                stripe(data, d);
            if (slot)
                stripe(data, l.down);
            if (accent) {
                stripe(data, l.cross.qkv);
                stripe(data, l.cross.out);
            }
        }
    };
    pack(w::encoder, false, false);
    pack(w::slot, true, false);
    pack(w::accent, false, true);
    for (const auto &l : w::encoder)
        transposeDown(data, l.down);
    for (const auto &l : w::accent)
        transposeDown(data, l.down);
    auto logits = reinterpret_cast<const float *>(data + w::logits.w);
    for (int j = 0; j < 92; j++)
        readScales[j] = quantize(logits + j * D, readWeights[j], D);
#endif
    weights = data;
    return true;
}
bool read(const char *text, Reading &out, bool compactReading) {
    if (!weights || !s || !text)
        return false;
    auto start = now();
    auto saved = model;
    model = weights;
    out = {};
    bool ok = infer(text, out, compactReading);
    model = saved;
    out.us = now() - start;
    return ok;
}
} // namespace chibi::yomi
