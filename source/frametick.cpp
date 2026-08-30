#include "frametick.h"

#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstddef>

#include "hitch.h"
#include "log.h"
#include "patterns.h"

namespace frametick {
namespace {

using UpdateFn = void (*)();
UpdateFn g_original = nullptr;
void* g_target = nullptr;

// A fixed array rather than a vector, because this is read from the game's
// thread while the main thread may still be registering. Four is more than the
// three that exist, and running out is logged rather than ignored.
constexpr std::size_t kMaxCallbacks = 8;
Callback g_callbacks[kMaxCallbacks]{};
std::atomic<std::size_t> g_callback_count{0};

// Which thread calls us, and does it stay the same one.
//
// Worth one comparison per frame. Everything riding on this hook assumes it is
// the game's frame loop on one thread: the frame timing measures the interval
// between entries, and the limiter sleeps here. Both are wrong if the function
// is called from two threads, and neither would look obviously wrong in a log.
// So the assumption is checked instead of trusted.
std::atomic<DWORD> g_thread{0};
std::atomic<bool> g_thread_reported{false};

void detour() {
    const DWORD thread = GetCurrentThreadId();
    DWORD expected = 0;
    if (!g_thread.compare_exchange_strong(expected, thread, std::memory_order_relaxed) &&
        expected != thread && !g_thread_reported.exchange(true, std::memory_order_relaxed)) {
        logger::info("frametick: called from thread {} as well as {} -- frame timing and the",
                     thread, expected);
        logger::info("frametick:   frame rate limit both assume a single thread");
    }

    // First, so it measures the whole frame including anything below it.
    hitch::tick();

    const std::size_t count = g_callback_count.load(std::memory_order_acquire);
    for (std::size_t i = 0; i < count; ++i) {
        if (g_callbacks[i] != nullptr) {
            g_callbacks[i]();
        }
    }

    g_original();
}

}  // namespace

void on_frame(Callback callback) {
    if (callback == nullptr) {
        return;
    }
    const std::size_t at = g_callback_count.load(std::memory_order_relaxed);
    if (at >= kMaxCallbacks) {
        logger::info("frametick: no room for another per-frame callback ({} already)", at);
        return;
    }
    g_callbacks[at] = callback;
    g_callback_count.store(at + 1, std::memory_order_release);
}

bool init(const std::vector<mem::NamedRegion>& sections) {
    if (g_target != nullptr) {
        return true;
    }
    const auto pattern = mem::parse_pattern(patterns::kLetterboxUpdate);
    if (!pattern) {
        logger::info("frametick: malformed letterbox update signature");
        return false;
    }

    std::vector<std::uintptr_t> hits;
    for (const auto& [name, region] : sections) {
        mem::find_all(region, *pattern, hits);
    }
    if (hits.size() != 1) {
        logger::info("frametick: the letterbox update matched {} time(s), need 1 -- nothing",
                     hits.size());
        logger::info("frametick:   that needs a frame will run");
        return false;
    }

    g_target = reinterpret_cast<void*>(hits.front());
    if (MH_CreateHook(g_target, reinterpret_cast<void*>(&detour),
                      reinterpret_cast<void**>(&g_original)) != MH_OK ||
        MH_EnableHook(g_target) != MH_OK) {
        logger::info("frametick: hooking the letterbox update failed");
        g_target = nullptr;
        return false;
    }
    logger::info("frametick: letterbox update hooked at 0x{:016X}", hits.front());
    return true;
}

bool installed() { return g_target != nullptr; }

}  // namespace frametick
