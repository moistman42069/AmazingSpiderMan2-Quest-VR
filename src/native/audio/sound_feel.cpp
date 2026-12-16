// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio/sound_feel.h"

#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>
#include <dlfcn.h>

#include <atomic>
#include <cstring>
#include <mutex>

#include "audio/sound_feel_hook.h"
#include "core/log.h"

namespace tvr {
namespace {

using CreateEngineFn = SLresult (*)(SLObjectItf*, SLuint32, const SLEngineOption*, SLuint32, const SLInterfaceID*,
                                    const SLboolean*);

std::mutex g_m;
std::atomic<float> g_blow{0};
std::atomic<long> g_buffers{0};
std::atomic<bool> g_hush{false};
long g_blows = 0;
float g_most = 0;

// A player as it was made, then its queue: the sound's format, and what it has played lately.
struct Player {
    const void* object = nullptr;
    const void* queue = nullptr;
    int rate = 0, channels = 0, bits = 0;
    SoundFeel feel;
};
constexpr int kPlayers = 8;
Player g_players[kPlayers];
int g_next_player = 0;

// The interfaces' tables: ours are copies with one entry changed, put in the object's own first word (OpenSL ES gives
// every interface as a pointer to a pointer to its table). The first of each kind seen is copied; all objects of a kind
// share one table in Android's library, and one that does not is left alone.
const SLObjectItf_* g_object_real = nullptr;
SLObjectItf_ g_object_ours;
const SLEngineItf_* g_engine_real = nullptr;
SLEngineItf_ g_engine_ours;
const SLAndroidSimpleBufferQueueItf_* g_queue_real = nullptr;
SLAndroidSimpleBufferQueueItf_ g_queue_ours;
CreateEngineFn g_create_engine = nullptr;
SLInterfaceID g_iid_engine = nullptr, g_iid_queue = nullptr, g_iid_simple = nullptr;

bool same(SLInterfaceID a, SLInterfaceID b) {
    return a != nullptr && b != nullptr && (a == b || std::memcmp(a, b, sizeof(*a)) == 0);
}

SLresult queue_enqueue(SLAndroidSimpleBufferQueueItf self, const void* buffer, SLuint32 size) {
    {
        std::lock_guard<std::mutex> lock(g_m);
        for (Player& p : g_players) {
            if (p.queue != static_cast<const void*>(self)) continue;
            if (p.bits == 16 && buffer != nullptr && p.channels > 0) {
                const float hit = p.feel.feed(static_cast<const std::int16_t*>(buffer),
                                              static_cast<int>(size / (2u * static_cast<unsigned>(p.channels))));
                float was = g_blow.load(std::memory_order_relaxed);
                while (hit > was && !g_blow.compare_exchange_weak(was, hit, std::memory_order_relaxed)) {
                }
            }
            break;
        }
    }
    g_buffers.fetch_add(1, std::memory_order_relaxed);
    if (g_hush.load(std::memory_order_relaxed) && buffer != nullptr && size > 0) {
        // (silence in its place: a buffer of ours that lives for ever, or the game's own made quiet when larger)
        static const std::int16_t zeros[32768] = {};
        if (size <= sizeof zeros) return g_queue_real->Enqueue(self, zeros, size);
        std::memset(const_cast<void*>(buffer), 0, size);
    }
    return g_queue_real->Enqueue(self, buffer, size);
}

SLresult object_get(SLObjectItf self, const SLInterfaceID iid, void* out);

template <class Table>
bool take(const void* itf, const Table*& real, Table& ours) {
    auto** word = reinterpret_cast<const Table**>(const_cast<void*>(itf));
    if (*word == &ours) return true;
    if (real == nullptr) {
        real = *word;
        ours = *real;
    } else if (real != *word) {
        return false;
    }
    *word = &ours;
    return true;
}

void take_object(SLObjectItf object) {
    if (object == nullptr) return;
    if (take(object, g_object_real, g_object_ours)) g_object_ours.GetInterface = &object_get;
}

SLresult engine_player(SLEngineItf self, SLObjectItf* player, SLDataSource* source, SLDataSink* sink, SLuint32 n,
                       const SLInterfaceID* ids, const SLboolean* req) {
    const SLresult r = g_engine_real->CreateAudioPlayer(self, player, source, sink, n, ids, req);
    if (r != SL_RESULT_SUCCESS || player == nullptr || *player == nullptr || source == nullptr ||
        source->pFormat == nullptr) {
        return r;
    }
    const auto* f = static_cast<const SLDataFormat_PCM*>(source->pFormat);
    if (f->formatType != SL_DATAFORMAT_PCM) return r;
    std::lock_guard<std::mutex> lock(g_m);
    for (Player& old : g_players) {  // (a destroyed player's place in memory used again)
        if (old.object == static_cast<const void*>(*player)) old = Player{};
    }
    Player& p = g_players[g_next_player++ % kPlayers];
    p = Player{};
    p.object = *player;
    p.rate = static_cast<int>(f->samplesPerSec / 1000u);  // (OpenSL ES counts milliherz)
    p.channels = static_cast<int>(f->numChannels);
    p.bits = static_cast<int>(f->bitsPerSample);
    p.feel.format(p.rate, p.channels);
    take_object(*player);
    LOGI("sound: a player of %d Hz, %d channels, %d bits: its blows are felt in the hands", p.rate, p.channels, p.bits);
    return r;
}

SLresult object_get(SLObjectItf self, const SLInterfaceID iid, void* out) {
    const SLresult r = g_object_real->GetInterface(self, iid, out);
    if (r != SL_RESULT_SUCCESS || out == nullptr) return r;
    const void* itf = *static_cast<void**>(out);
    if (itf == nullptr) return r;
    std::lock_guard<std::mutex> lock(g_m);
    if (same(iid, g_iid_engine)) {
        if (take(itf, g_engine_real, g_engine_ours)) g_engine_ours.CreateAudioPlayer = &engine_player;
    } else if (same(iid, g_iid_queue) || same(iid, g_iid_simple)) {
        for (Player& p : g_players) {
            if (p.object != static_cast<const void*>(self)) continue;
            if (take(itf, g_queue_real, g_queue_ours)) {
                g_queue_ours.Enqueue = &queue_enqueue;
                p.queue = itf;
            }
            break;
        }
    }
    return r;
}

SLresult create_engine(SLObjectItf* engine, SLuint32 nopt, const SLEngineOption* opt, SLuint32 n,
                       const SLInterfaceID* ids, const SLboolean* req) {
    const SLresult r = g_create_engine(engine, nopt, opt, n, ids, req);
    if (r == SL_RESULT_SUCCESS && engine != nullptr) {
        std::lock_guard<std::mutex> lock(g_m);
        take_object(*engine);
    }
    return r;
}

}  // namespace

bool sound_feel_install(const LoadedLib& runtime) {
    void* lib = dlopen("libOpenSLES.so", RTLD_NOW);
    if (lib == nullptr) return false;
    const auto id = [lib](const char* name) {
        const auto* p = static_cast<const SLInterfaceID*>(dlsym(lib, name));
        return p != nullptr ? *p : nullptr;
    };
    g_iid_engine = id("SL_IID_ENGINE");
    g_iid_queue = id("SL_IID_BUFFERQUEUE");
    g_iid_simple = id("SL_IID_ANDROIDSIMPLEBUFFERQUEUE");
    g_create_engine = reinterpret_cast<CreateEngineFn>(dlsym(lib, "slCreateEngine"));
    if (g_iid_engine == nullptr || g_iid_simple == nullptr || g_create_engine == nullptr) return false;
    void* original = nullptr;
    const int n = patch_import(runtime, "slCreateEngine", reinterpret_cast<void*>(&create_engine), &original);
    LOGI("sound: the runtime's sound engine %s", n > 0 ? "listened to (its blows felt in the hands)" : "not found: not felt");
    return n > 0;
}

float sound_feel_take() {
    const float b = g_blow.exchange(0, std::memory_order_relaxed);
    if (b >= 0.25f) g_blows++;
    g_most = std::max(g_most, b);
    return b;
}

void sound_feel_hush(bool on) { g_hush.store(on, std::memory_order_relaxed); }

SoundFeelStats sound_feel_stats() {
    SoundFeelStats s;
    s.buffers = g_buffers.exchange(0, std::memory_order_relaxed);
    s.blows = g_blows;
    s.most = g_most;
    g_blows = 0;
    g_most = 0;
    std::lock_guard<std::mutex> lock(g_m);
    for (const Player& p : g_players) {
        if (p.queue != nullptr) s.rate = p.rate, s.channels = p.channels;
    }
    return s;
}
}  // namespace tvr
