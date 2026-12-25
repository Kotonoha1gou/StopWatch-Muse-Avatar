// SPDX-License-Identifier: Apache-2.0
// KotoBox — Muse Gadget SDK / chibi-tts-esp32 93ee60c, ailog distilled S3.
// One session task owns the public callbacks, one task owns inference.
// The SDK's MP3 provider and contract are left untouched.
#include "chibi_provider.h"
#include "tts.h"
#include "yomi.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_memory_utils.h"
#include "freertos/idf_additions.h"
#include <algorithm>
#include <cmath>
#include <cstring>

extern "C" { const int8_t *chibi_decoder = nullptr; }

namespace local_tts {
namespace {
constexpr const char *Tag = "local_tts";
constexpr unsigned Ps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
constexpr unsigned Internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr size_t Capacity = 32768; // 64 KiB, 1.365 s at 24 kHz
constexpr size_t ProducerStack = 24 * 1024;
constexpr size_t WorkerStack = 20 * 1024;
constexpr size_t Reserve = 256 * 1024; // leave headroom for Muse and networking
constexpr size_t ChunkChars = 14;      // 16 normalized slots including punctuation
static_assert(chibi::Rate == 24000 && chibi::Hop == 256);
static_assert(chibi::WeightBytes == 1873280 && chibi::DecoderBytes == 375104);
// Synchronize with muse_chat_session.cpp's TEXT_MAX (including the NUL).
#if CONFIG_MUSE_BOARD_SENSECAP_WATCHER || CONFIG_MUSE_LATEST_REPLY
constexpr size_t TextBytes = 32 * 1024;
#else
constexpr size_t TextBytes = 1024;
#endif

// Protect metadata only. Never wait, allocate, log, or copy PSRAM with
// interrupts disabled. The producer commits each copy only if still current.
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
struct Lock {
    Lock() { portENTER_CRITICAL(&mux); }
    ~Lock() { portEXIT_CRITICAL(&mux); }
    Lock(const Lock &) = delete;
    Lock &operator=(const Lock &) = delete;
};
TaskHandle_t owner;
char *nextText, *workText;
int16_t *ring;
size_t head, tail, used;
uint32_t generation;
muse_tts_state_t status = MUSE_TTS_IDLE;
bool pending, disabled;
bool current(uint32_t gen) {
    Lock guard;
    return generation == gen && status == MUSE_TTS_RUNNING;
}
void memoryLog(const char *phase) {
    ESP_LOGI(Tag, "%s psram_free=%u largest=%u min=%u internal=%u dma=%u stack=%u worker=%u",
             phase, unsigned(heap_caps_get_free_size(Ps)),
             unsigned(heap_caps_get_largest_free_block(Ps)),
             unsigned(heap_caps_get_minimum_free_size(Ps)),
             unsigned(heap_caps_get_free_size(Internal)),
             unsigned(heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)),
             unsigned(uxTaskGetStackHighWaterMark(nullptr)), unsigned(chibi::workerStackLeft()));
}

struct Blob {
    const char *label;
    uint8_t subtype;
    uint32_t bytes;
    uint32_t crc; // yomi::initMapped checks the packed-yomi CRC from its header
    const void *data = nullptr;
    esp_partition_mmap_handle_t handle = {};
    void release() {
        if (data) esp_partition_munmap(handle);
        data = nullptr;
    }
};
Blob weights{"weights", 0x50, chibi::WeightBytes, 0x4ff332e9u};
Blob decoder{"decoder", 0x51, chibi::DecoderBytes, 0xf4e378cbu};
Blob yomi{"yomi", 0x52, 6822264u, 0xe528c11fu};
bool ready;
enum class Setup { Success, NoMemory, BadModel };

Setup mapBlob(Blob &b) {
    auto subtype = static_cast<esp_partition_subtype_t>(b.subtype);
    const auto *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, subtype, b.label);
    if (!part || part->type != ESP_PARTITION_TYPE_DATA || part->subtype != subtype ||
        std::strcmp(part->label, b.label) || part->size < b.bytes ||
        (part->address & 15u) || part->address > 0x1000000u - b.bytes) {
        ESP_LOGE(Tag, "%s partition unavailable or too small", b.label);
        return Setup::BadModel;
    }
    esp_err_t err = esp_partition_mmap(part, 0, b.bytes, ESP_PARTITION_MMAP_DATA, &b.data, &b.handle);
    if (err != ESP_OK || !b.data) {
        b.data = nullptr;
        ESP_LOGE(Tag, "map %s error=%d", b.label, int(err));
        return Setup::NoMemory;
    }
    // The yomi reader authenticates the *length and CRC* itself. All three
    // checks cover the exact blobs, never the partition's trailing padding.
    if (&b != &yomi) {
        uint32_t sum = 0;
        for (uint32_t off = 0; off < b.bytes; ) {
            const uint32_t n = std::min<uint32_t>(256 * 1024, b.bytes - off);
            sum = esp_rom_crc32_le(sum, static_cast<const uint8_t *>(b.data) + off, n);
            off += n;
            if (off < b.bytes) vTaskDelay(1);
        }
        if (sum != b.crc) {
            ESP_LOGE(Tag, "%s CRC mismatch", b.label);
            return Setup::BadModel;
        }
    }
    return Setup::Success;
}
Setup prepareInternal() {
    if (ready) return Setup::Success;
    memoryLog("first_request");
    const size_t need = chibi::scratchBytes() + 2 * chibi::tileBytes() + WorkerStack;
    auto cleanup = [](Setup result) {
        chibi_decoder = nullptr;
        weights.release();
        decoder.release();
        yomi.release();
        if (ring) heap_caps_free(ring);
        ring = nullptr;
        memoryLog("setup_failed");
        return result;
    };
    if (heap_caps_get_free_size(Ps) < need + Reserve + Capacity * sizeof(int16_t) ||
        heap_caps_get_largest_free_block(Ps) < chibi::scratchBytes() + 128) {
        ESP_LOGW(Tag, "insufficient PSRAM; captions only, retry next turn");
        return Setup::NoMemory;
    }
    // Keep the largest mapping contiguous. None of these pointers may be
    // released after init() succeeds, even on user cancellation.
    for (Blob *b : {&yomi, &weights, &decoder}) {
        auto result = mapBlob(*b);
        if (result != Setup::Success) return cleanup(result);
    }
    ring = static_cast<int16_t *>(heap_caps_malloc(Capacity * sizeof(int16_t), Ps));
    if (!ring || heap_caps_get_largest_free_block(Ps) < chibi::scratchBytes() + 128)
        return cleanup(Setup::NoMemory);
    if (!chibi::yomi::initMapped(static_cast<const int8_t *>(yomi.data), int(yomi.bytes))) {
        ESP_LOGE(Tag, "packed yomi length or CRC mismatch");
        return cleanup(Setup::BadModel);
    }
    chibi_decoder = static_cast<const int8_t *>(decoder.data);
    if (!chibi::init(weights.data, int(weights.bytes), int(decoder.bytes)))
        return cleanup(Setup::NoMemory);
    ready = true;
    memoryLog("ready");
    return Setup::Success;
}

// ESP-IDF 6.0.3 on S3 freezes the external cache during both mmap and
// munmap, even with XIP. Do not do either on the PSRAM producer stack.
// The normal IDF task allocator supplies an internal stack. Guard its
// location too, before the first call into the partition mapper.
// Run once per initialization attempt. No audio buffers on this stack.
struct InitCall {
    SemaphoreHandle_t done;
    Setup result;
};
static void initTask(void *arg) {
    auto *call = static_cast<InitCall *>(arg);
    unsigned marker = 0;
    if (esp_ptr_internal(&marker)) {
        call->result = prepareInternal();
    } else {
        ESP_LOGE(Tag, "internal stack unavailable");
    }
    // Both tasks are pinned to CPU 0. No use of call after the give.
    xSemaphoreGive(call->done);
    vTaskDelete(nullptr);
}
Setup prepare() {
    if (ready) return Setup::Success;
    InitCall request{xSemaphoreCreateBinary(), Setup::NoMemory};
    if (!request.done) return Setup::NoMemory;
    if (xTaskCreatePinnedToCore(initTask, "chibi_map", 7168, &request,
                                5, nullptr, 0) == pdPASS) {
        while (xSemaphoreTake(request.done, portMAX_DELAY) != pdTRUE) { }
    } else {
        ESP_LOGW(Tag, "internal stack unavailable");
    }
    vSemaphoreDelete(request.done);
    return request.result;
}

// The producer never holds a lock while waiting for a stalled speaker.
// A superseding request can reuse the ring after this producer returns to
// the task loop. A cancellation during memcpy discards the uncommitted data.
bool push(uint32_t gen, const int16_t *data, size_t count) {
    while (count) {
        size_t position, n;
        {
            Lock guard;
            if (generation != gen || status != MUSE_TTS_RUNNING) return false;
            position = tail;
            n = std::min({count, Capacity - used, Capacity - position, size_t(2048)});
        }
        if (!n) {
            vTaskDelay(1);
            continue;
        }
        std::memcpy(ring + position, data, n * sizeof(*data));
        {
            Lock guard;
            if (generation != gen || status != MUSE_TTS_RUNNING) return false;
            tail = (position + n) % Capacity;
            used += n;
        }
        data += n;
        count -= n;
    }
    return true;
}

// Validate before handing a message to the inference task. No partial scalar,
// overlong encoding, surrogate, or code point above U+10FFFF is accepted.
size_t scalar(const char *p, size_t left, uint32_t &ch) {
    if (!left) return 0;
    const auto b = static_cast<uint8_t>(p[0]);
    if (b < 128) { ch = b; return 1; }
    if (b < 0xc2 || b > 0xf4) return 0;
    const size_t n = b < 0xe0 ? 2 : b < 0xf0 ? 3 : 4;
    if (left < n) return 0;
    ch = b & (0x7fu >> n);
    for (size_t i = 1; i < n; ++i) {
        const auto v = static_cast<uint8_t>(p[i]);
        if ((v & 0xc0u) != 0x80) return 0;
        ch = (ch << 6) | (v & 63u);
    }
    if ((n == 3 && ch < 0x800) || (n == 4 && ch < 0x10000) ||
        ch > 0x10ffff || (ch >= 0xd800 && ch <= 0xdfff)) return 0;
    return n;
}
bool endMark(uint32_t c) {
    return c == U'。' || c == U'！' || c == U'？' || c == '!' || c == '?' || c == '.';
}
bool pauseMark(uint32_t c) {
    return c == ' ' || c == 0x3000 || c == ',' || c == U'、' || c == U'，' ||
           c == U'…' || c == ':' || c == U'：' || c == ';' || c == U'；';
}
bool skip(uint32_t c) {
    return c < 32 || endMark(c) || pauseMark(c) || c == U'「' || c == U'」' ||
           c == U'『' || c == U'』' || c == 0x200d || c == 0xfe0f ||
           (c >= 0x1f000 && c <= 0x1faff);
}
// Look beyond a full phrase so a 14-character cap does not strand the
// last mora. Prefer punctuation and likely phrase boundaries. Keep runs
// of kanji or katakana together when a reasonable alternative exists.
constexpr size_t Look = ChunkChars + 6;
static bool kanji(uint32_t c) {return c >= 0x3400 && c <= 0x9fff;}
static bool kata(uint32_t c) {return c >= 0x30a0 && c <= 0x30ff;}
static bool asciiWord(uint32_t c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}
static bool smallKana(uint32_t c) {
    switch (c) {
    case U'ぁ':case U'ぃ':case U'ぅ':case U'ぇ':case U'ぉ':
    case U'ゃ':case U'ゅ':case U'ょ':case U'っ':case U'ー':
    case U'ァ':case U'ィ':case U'ゥ':case U'ェ':case U'ォ':
    case U'ャ':case U'ュ':case U'ョ':case U'ッ':return true;
    default:return false;
    }
}
struct Slice {
    size_t offsets[Look + 1]{};
    uint32_t cp[Look]{};
    size_t count = 0;
    size_t chars = 0;
    bool match(size_t i, const char32_t *pattern) const {
        for (;*pattern;++pattern,++i) if(i>=chars || cp[i]!=uint32_t(*pattern))return false;
        return true;
    }
    int boundary(size_t k) const {
        const auto before = cp[k-1], after = cp[k];
        if (pauseMark(before)) return 60;
        if (pauseMark(after) || endMark(after) || smallKana(after) ||
            before==U'っ' || before==U'ッ') return -120;
        if ((kanji(before) && kanji(after)) || (kata(before) && kata(after)) ||
            (asciiWord(before) && asciiWord(after))) return -65;
        // Particles can also be the beginning of the following word.
        if(match(k-1,U"もう") || match(k-1,U"でき") || match(k-1,U"てる") ||
           match(k-1,U"して") || match(k-1,U"から") || match(k-1,U"まで") ||
           match(k-1,U"てき") || match(k-1,U"てい") || match(k-1,U"ので") || match(k-1,U"けど") || match(k-1,U"よう") ||
           match(k-1,U"なっ") || match(k-1,U"ても") || match(k-1,U"って") ||
           (k>=2 && match(k-2,U"ながら"))) return -82;
        if(match(k,U"もう") || match(k,U"ように")) return 27;
        if (k>=2 && (match(k-2,U"から") || match(k-2,U"まで") ||
            match(k-2,U"なら") || match(k-2,U"けど") || match(k-2,U"ので") ||
            match(k-2,U"って") || match(k-2,U"たり") || match(k-2,U"ても"))) return 30;
        if (k>=3 && match(k-3,U"ながら")) return 32;
        if (kanji(after) && (before==U'お' || before==U'ご')) return -55;
        if (before==U'を' || before==U'は' || before==U'が' ||
            before==U'も' || before==U'に' || before==U'で' ||
            before==U'と' || before==U'へ' || before==U'や') return 22;
        if (after==U'お' || after==U'ご') return 12;
        if (kanji(after) || kata(after)) return 19;
        if (kanji(before) || kata(before)) return -11;
        return 0;
    }
    size_t select(size_t lo, size_t hi, size_t goal) const {
        size_t best=goal;
        int bestScore=-1000;
        for (size_t k=lo; k<=hi; ++k) {
            // Count speakable characters, ignoring separators.
            size_t tail=0;
            for (size_t i=k; i<chars; ++i) tail+=!skip(cp[i]);
            const int distance=static_cast<int>(k>goal ? k-goal : goal-k);
            // Keep a useful next phrase before a nearby comma.
            int shortTail=0;
            for (size_t i=k;i<chars && i<k+5;++i) {
                if (pauseMark(cp[i]) || endMark(cp[i])) {
                    shortTail=24;break;
                }
            }
            const int score=boundary(k) - 3*distance - (tail<4 ? 180 : 0) - shortTail;
            if (score>=bestScore) {best=k; bestScore=score;}
        }
        return best;
    }
    size_t shorter(size_t n) const {
        if (n<7) return n/2;
        return select(std::max(size_t(2),n/3),std::min(n-1,(n*3+1)/4),n/2);
    }
};
Slice window(const char *p, size_t left) {
    Slice out;
    size_t bytes = 0;
    while (bytes < left && out.chars < Look) {
        uint32_t c;
        const size_t n=scalar(p+bytes,left-bytes,c);
        if (!n || c<32 || (skip(c) && !endMark(c) && !pauseMark(c))) break;
        bytes+=n;
        out.cp[out.chars++]=c;
        out.offsets[out.chars]=bytes;
        if (endMark(c)) break;
    }
    out.count=std::min(out.chars,ChunkChars);
    // Take terminal punctuation as the 15th scalar when it fits the
    // normalizer. A complete phrase stays together if duration permits.
    bool earlierPause=false;
    for(size_t i=3; i+5<out.chars; ++i) earlierPause|=pauseMark(out.cp[i]);
    if (!earlierPause && out.chars==ChunkChars+1 && endMark(out.cp[ChunkChars]))
        out.count=out.chars;
    else if (out.chars>ChunkChars)
        out.count=out.select(5,ChunkChars, (out.chars+1)/2);
    return out;
}

// The model peak-normalizes each independent phrase. Reduce a loud
// phrase as a unit before queuing it. No amplification, no device volume
// changes and no dynamic gain modulation inside individual words.
struct Level {
    unsigned peak, rms, gain;
};
Level tame(int16_t *pcm, size_t count) {
    unsigned peak=0;
    uint64_t energy=0;
    for (size_t i=0; i<count; ++i) {
        int v=pcm[i];
        peak=std::max(peak, unsigned(v<0 ? -v : v));
        energy+=uint32_t(v*v);
    }
    const unsigned rms=count ? unsigned(std::sqrt(float(energy)/float(count))+0.5f) : 0;
    unsigned gain=32768;
    if (rms>3600) gain=3600u*32768/rms;
    if (peak>28000) gain=std::min(gain,28000u*32768/peak);
    if (gain<32768) {
        for (size_t i=0;i<count;++i)
            pcm[i]=int16_t(int32_t(pcm[i])*int32_t(gain)/32768);
    }
    return {peak,rms,gain};
}

// Do not shorten deliberate pauses. At forced breaks only, remove
// exact zero samples at the two edges, keeping 12 ms on each side.
// Never discard a nonzero sample. No delay, lookahead audio or gain boost.
struct Bounds {int start, end;};
Bounds bounds(const int16_t *pcm,int count,bool fromPrevious,bool toNext) {
    Bounds out{0,count};
    constexpr int guard=chibi::Rate*12/1000;
    constexpr int cap=chibi::Rate*45/1000;
    if (count<=2*(guard+cap)) return out;
    int a=0,b=0;
    if(fromPrevious)while(a<guard+cap && !pcm[a])++a;
    if(toNext)while(b<guard+cap && !pcm[count-1-b])++b;
    out.start=std::max(0,a-guard);
    out.end-=std::max(0,b-guard);
    return out;
}
bool hasNext(const Slice &cut,size_t n,const char* next,size_t remain) {
    uint32_t right;
    return n && !skip(cut.cp[n-1]) && scalar(next,remain,right) && !skip(right);
}
void process(uint32_t gen, const char *text) {
    const int64_t begin = esp_timer_get_time();
    const Setup setup = prepare();
    if (setup != Setup::Success) {
        Lock guard;
        if (setup == Setup::BadModel) disabled = true;
        if (generation == gen) status = MUSE_TTS_FAILED;
        return;
    }
    const int64_t afterSetup = esp_timer_get_time();
    size_t remain = std::strlen(text);
    uint32_t chunks = 0, retried = 0, dropped = 0;
    int64_t samples = 0, computeUs = 0, firstUs = 0;
    bool link=false;
    while (remain && current(gen)) {
        uint32_t c;
        size_t first = scalar(text, remain, c);
        if (!first) break;
        if (skip(c)) {
            link=false;
            text += first;
            remain -= first;
            continue;
        }
        const Slice cuts = window(text, remain);
        size_t n = cuts.count;
        const int64_t partStart=esp_timer_get_time();
        unsigned tries=0;
        size_t consumed = 0;
        while (n && current(gen)) {
            char part[4 * (ChunkChars + 1) + 1];
            const size_t bytes = cuts.offsets[n];
            std::memcpy(part, text, bytes);
            part[bytes] = 0;
            chibi::yomi::Reading reading{};
            chibi::Result result{};
            ++tries;
            const auto startUs = esp_timer_get_time();
            // r10: use all reading slots. Keep the r9 voice and fast distilled decoder.
            if (chibi::yomi::read(part, reading, false) && current(gen))
                result = chibi::speak(reading.phones, true, true);
            computeUs += esp_timer_get_time() - startUs;
            if (!current(gen)) return;
            if (result.pcm && result.samples > 0 && result.samples <= chibi::MaxFrames * chibi::Hop) {
                const auto level=tame(result.pcm,size_t(result.samples));
                if (!samples) firstUs = esp_timer_get_time() - begin;
                const bool next=hasNext(cuts,n,text+bytes,remain-bytes);
                const Bounds segment=bounds(result.pcm,result.samples,link,next);
                const auto pushStart=esp_timer_get_time();
                if (!push(gen,result.pcm+segment.start,size_t(segment.end-segment.start))) return;
                link=next;
                samples+=segment.end-segment.start;
                consumed = bytes;
                ++chunks;
                ESP_LOGI(Tag, "part=%u chars=%u frames=%u peak=%u rms=%u gain_q15=%u wait_ms=%lld work_ms=%lld tries=%u",
                         unsigned(chunks), unsigned(n), unsigned(result.samples / chibi::Hop),
                         level.peak, level.rms, level.gain,
                         (long long)((esp_timer_get_time()-pushStart)/1000),
                         (long long)((pushStart-partStart)/1000),tries);
                break;
            }
            // Includes duration overflow and a normalized input exceeding
            // yomi's limit. Only a single failing scalar may be skipped.
            if (n > 1) ++retried;
            n = cuts.shorter(n);
        }
        if (!consumed) {
            link=false;
            consumed = first;
            ++dropped;
        }
        text += consumed;
        remain -= consumed;
    }
    {
        Lock guard;
        if (generation != gen) return;
        status = samples ? MUSE_TTS_DONE : MUSE_TTS_FAILED;
    }
    const int64_t audioUs = samples * 1000000LL / chibi::Rate;
    const int64_t rtf1000 = audioUs ? computeUs * 1000 / audioUs : 0;
    ESP_LOGI(Tag, "chunks=%u retries=%u skipped=%u init_ms=%lld first_ms=%lld synth_ms=%lld audio_ms=%lld RTF_x1000=%lld",
             unsigned(chunks), unsigned(retried), unsigned(dropped),
             (long long)((afterSetup - begin) / 1000), (long long)(firstUs / 1000),
             (long long)(computeUs / 1000), (long long)(audioUs / 1000), (long long)rtf1000);
    memoryLog("end");
}
void producer(void *) {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        uint32_t gen;
        {
            Lock guard;
            if (!pending) continue;
            pending = false;
            if (disabled) {
                status = MUSE_TTS_FAILED;
                continue;
            }
            std::swap(workText, nextText);
            gen = generation;
        }
        process(gen, workText);
    }
}
} // namespace

void launch() {
    if (owner || disabled) return; // called once before Muse session starts
    char *buffers = static_cast<char *>(heap_caps_malloc(2 * TextBytes, Ps));
    if (buffers) {
        nextText = buffers;
        workText = buffers + TextBytes;
        if (xTaskCreatePinnedToCoreWithCaps(producer, "chibi_local", ProducerStack, nullptr,
                                          4, &owner, 0, Ps) == pdPASS) return;
        heap_caps_free(buffers);
        owner = nullptr;
        nextText = workText = nullptr;
    }
    disabled = true;
    ESP_LOGE(Tag, "provider task unavailable; captions only");
}
void cancel() {
    Lock guard;
    ++generation;
    status = MUSE_TTS_IDLE;
    pending = false;
    head = tail = used = 0;
}
bool start(const char *text) {
    cancel(); // Even a rejected replacement invalidates old PCM.
    if (!text) return false;
    const size_t len = strnlen(text, TextBytes);
    if (!len || len == TextBytes) return false;
    char *slot;
    uint32_t gen;
    {
        Lock guard;
        if (!owner || disabled) return false;
        slot = nextText;
        gen = generation;
    }
    bool meaningful = false;
    for (size_t i = 0; i < len;) {
        uint32_t c;
        const size_t n = scalar(text + i, len - i, c);
        if (!n) return false;
        i += n;
        if (!skip(c)) meaningful = true;
    }
    if (!meaningful) return false;
    std::memcpy(slot, text, len + 1);
    {
        Lock guard;
        if (generation != gen || disabled) return false;
        pending = true;
        status = MUSE_TTS_RUNNING;
    }
    xTaskNotifyGive(owner);
    return true;
}
muse_tts_state_t state() {
    Lock guard;
    return status;
}
size_t read(int16_t *pcm, size_t max_samples) {
    if (!pcm || !max_samples) return 0;
    size_t n, position;
    uint32_t gen;
    {
        Lock guard;
        n = std::min(max_samples, used);
        if (!n) return 0;
        gen = generation;
        position = head;
    }
    size_t first = std::min(n, Capacity - position);
    std::memcpy(pcm, ring + position, first * sizeof(*pcm));
    if (n > first) std::memcpy(pcm + first, ring, (n - first) * sizeof(*pcm));
    {
        Lock guard;
        if (generation != gen) return 0;
        head = (position + n) % Capacity;
        used -= n;
    }
    return n;
}
} // namespace local_tts
