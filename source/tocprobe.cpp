#include "tocprobe.h"

#include <windows.h>

#include <cstring>
#include <string>
#include <vector>

#include "log.h"

namespace tocprobe {
namespace {

// Assembled at runtime, and never written to the log before the scan.
//
// The first run found exactly one hit: this plugin's own log buffer, holding the
// line that announced what it was looking for. The same mistake is already a
// commit in this project's history.
// Four names out of the widget the update added.
//
// Comparing the two `countdown_timer.ymt` as XML showed what Rockstar actually
// broke: the update adds a second text element, `TXT_Message`, whose `RawText`
// is the editor's placeholder -- the literal word "Message" -- and whose binding
// to `timerMessageString` evidently never fires outside the content it was made
// for. The placeholder is what players see.
//
// So the fix does not need the file swapped. It needs that one element's text
// emptied after parsing, which means finding the parsed widget. These four names
// come from it: the element, its two bound paths, and the panel wrapping it.
//
// If none of them exists as text, the parsed form keeps hashes rather than
// names, and this route ends the way the archive route did.
const std::vector<std::string>& needles() {
    static const std::vector<std::string> value = {
        std::string("TXT_") + "Message",
        std::string("timerMessage") + "String",
        std::string("isTimerMessage") + "Low",
        std::string("PAN_Textfield") + "Wrapper",
    };
    return value;
}

// A name table for an archive of some hundreds of entries is tens of kilobytes.
// Anything larger than a few megabytes is a heap the game streams into, and
// reading it is minutes of page faults for nothing -- which is what the first
// run spent its time on: four and a half minutes and no summary line.
constexpr SIZE_T kMaxRegion = 8u * 1024u * 1024u;

// Stop and report rather than run until the player quits. An unfinished scan
// says nothing at all, which is the one outcome worth engineering away.
constexpr DWORD kBudgetMs = 120u * 1000u;

bool readable(const MEMORY_BASIC_INFORMATION& info) {
    if (info.State != MEM_COMMIT || info.Type != MEM_PRIVATE) {
        return false;
    }
    if ((info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
        return false;
    }
    return (info.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_WRITECOPY)) != 0;
}

// Prints what surrounds a hit, printable runs only.
//
// A name table looks unmistakable: neighbouring widget names, one after another,
// separated by terminators. Anything else means this is a different string that
// happens to contain the name.
// Copies a window of memory out. No C++ objects live here on purpose: MSVC will
// not compile __try in a function that needs unwinding, and the guard is the
// point -- this address came from a scan, not from a structure we understand.
bool copy_window(std::uintptr_t start, char* out, std::size_t bytes) {
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(start), bytes);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// True if the hit sits in this plugin's own log text rather than in the game's.
//
// Recognised by content, not by address: a log line carries the marker this file
// prints in front of everything, and no name table will.
bool ours(std::uintptr_t hit) {
    char window[192]{};
    if (!copy_window(hit - 96, window, sizeof(window))) {
        return false;
    }
    for (std::size_t i = 0; i + 8 < sizeof(window); ++i) {
        if (std::memcmp(window + i, "tocprobe", 8) == 0) {
            return true;
        }
    }
    return false;
}

// joaat("countdown_timer"), so a record that stores the hash next to the name
// can be recognised.
constexpr std::uint32_t kCountdownTimerHash = 0x75A48961u;  // joaat("countdown_timer")

// Everything worth knowing about the table, in one pass.
//
// Three questions: what else is in the blob, does anything point into it, and
// are those pointers evenly spaced. Even spacing is what turns "a heap of
// strings" into "an array of records", and the stride is the record size.
void dissect(std::uintptr_t hit, std::uintptr_t region, SIZE_T size) {
    constexpr std::size_t kWindow = 4096;
    static std::vector<char> window;
    window.assign(2 * kWindow, 0);
    const std::uintptr_t start = hit - kWindow;
    if (!copy_window(start, window.data(), window.size())) {
        logger::info("tocprobe:   window unreadable");
        return;
    }

    logger::info("tocprobe:   --- strings around the hit ---");
    std::string run;
    std::size_t run_start = 0;
    int printed = 0;
    for (std::size_t i = 0; i < window.size() && printed < 60; ++i) {
        const char c = window[i];
        if (c >= 0x20 && c < 0x7f) {
            if (run.empty()) {
                run_start = i;
            }
            run.push_back(c);
            continue;
        }
        if (run.size() >= 4) {
            logger::info("tocprobe:     {:+6}  \"{}\"",
                         static_cast<long long>(run_start) - static_cast<long long>(kWindow), run);
            ++printed;
        }
        run.clear();
    }

    // Anything in the region pointing into the window is a candidate record.
    logger::info("tocprobe:   --- pointers into it ---");
    std::uintptr_t previous = 0;
    int shown = 0;
    static std::vector<char> whole;
    const SIZE_T copy = size < 8u * 1024u * 1024u ? size : 8u * 1024u * 1024u;
    whole.assign(copy, 0);
    if (!copy_window(region, whole.data(), whole.size())) {
        logger::info("tocprobe:     region unreadable");
        return;
    }
    const std::uintptr_t low = start;
    const std::uintptr_t high = start + window.size();
    for (std::size_t i = 0; i + 8 <= whole.size() && shown < 40; i += 8) {
        std::uintptr_t value = 0;
        std::memcpy(&value, whole.data() + i, sizeof(value));
        if (value < low || value >= high) {
            continue;
        }
        const std::uintptr_t at = region + i;
        logger::info("tocprobe:     at 0x{:016X} -> +{}{}", at,
                     static_cast<long long>(value) - static_cast<long long>(hit),
                     previous != 0 ? std::string("   stride ") + std::to_string(at - previous) : "");
        previous = at;
        ++shown;
    }

    logger::info("tocprobe:   --- hash 0x{:08X} in the region ---", kCountdownTimerHash);
    int hashes = 0;
    for (std::size_t i = 0; i + 4 <= whole.size() && hashes < 8; i += 4) {
        std::uint32_t value = 0;
        std::memcpy(&value, whole.data() + i, sizeof(value));
        if (value == kCountdownTimerHash) {
            logger::info("tocprobe:     at 0x{:016X}", region + i);
            ++hashes;
        }
    }
    if (hashes == 0) {
        logger::info("tocprobe:     not present -- the name is not stored beside its hash here");
    }
}

void neighbourhood(std::uintptr_t hit) {
    constexpr std::size_t kBefore = 160;
    constexpr std::size_t kAfter = 320;
    char window[kBefore + kAfter]{};
    if (!copy_window(hit - kBefore, window, sizeof(window))) {
        logger::info("tocprobe:     (unreadable around the hit)");
        return;
    }
    std::string run;
    int printed = 0;
    for (char c : window) {
        if (c >= 0x20 && c < 0x7f) {
            run.push_back(c);
            continue;
        }
        if (run.size() >= 4 && printed < 12) {
            logger::info("tocprobe:     \"{}\"", run);
            ++printed;
        }
        run.clear();
    }
}

// One pass over the region, every needle tested at each position. Cheaper than
// one pass per name, and the first-byte test keeps the common case to a compare.
bool scan_region(std::uintptr_t base, SIZE_T size, std::uintptr_t& hit, int& which) {
    const std::vector<std::string>& list = needles();
    std::size_t shortest = size;
    for (const std::string& n : list) {
        shortest = n.size() < shortest ? n.size() : shortest;
    }
    __try {
        const char* first = reinterpret_cast<const char*>(base);
        const char* last = first + (size - shortest);
        for (const char* p = first; p <= last; ++p) {
            for (std::size_t i = 0; i < list.size(); ++i) {
                const std::string& n = list[i];
                if (*p != n[0] || static_cast<SIZE_T>(p - first) + n.size() > size) {
                    continue;
                }
                if (std::memcmp(p, n.c_str(), n.size()) == 0) {
                    hit = reinterpret_cast<std::uintptr_t>(p);
                    which = static_cast<int>(i);
                    return true;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

// Waits for a key rather than for a clock.
//
// The widget is parsed when the game first needs it, and a timed scan finished
// four minutes before the player managed to get a countdown on screen. A key
// puts the moment in the hands of whoever can see the screen.
bool wait_for_key() {
    constexpr int kKey = VK_F10;
    constexpr DWORD kGiveUpMs = 30u * 60u * 1000u;
    logger::info("tocprobe: press F10 with the timer on screen to scan");
    const DWORD started = GetTickCount();
    while (GetTickCount() - started < kGiveUpMs) {
        if ((GetAsyncKeyState(kKey) & 0x8000) != 0) {
            return true;
        }
        Sleep(100);
    }
    logger::info("tocprobe: no key in half an hour, giving up");
    return false;
}

DWORD WINAPI thread(LPVOID parameter) {
    const auto delay_ms = static_cast<DWORD>(reinterpret_cast<std::uintptr_t>(parameter));
    Sleep(delay_ms);
    if (!wait_for_key()) {
        return 0;
    }

    logger::info("=== tocprobe: scanning for {} names ===", needles().size());
    const std::size_t len = 4;

    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    auto address = reinterpret_cast<std::uintptr_t>(si.lpMinimumApplicationAddress);
    const auto limit = reinterpret_cast<std::uintptr_t>(si.lpMaximumApplicationAddress);

    const DWORD started = GetTickCount();
    std::size_t looked_at = 0;
    unsigned long long bytes = 0;
    std::size_t hits = 0;

    while (address < limit) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &info, sizeof(info)) == 0) {
            break;
        }
        const auto region = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        const SIZE_T size = info.RegionSize;
        if (size == 0) {
            break;
        }

        if (GetTickCount() - started > kBudgetMs) {
            logger::info("tocprobe: budget spent at 0x{:016X}", region);
            break;
        }

        if (readable(info) && size >= len && size <= kMaxRegion) {
            ++looked_at;
            bytes += size;
            std::uintptr_t hit = 0;
            int which = -1;
            if (scan_region(region, size, hit, which)) {
                // Our own log buffer holds every name this plugin has printed.
                if (ours(hit)) {
                    address = region + size;
                    continue;
                }
                ++hits;
                const bool first = hits == 1;
                logger::info("tocprobe: \"{}\" at 0x{:016X}  (region 0x{:016X}, {} KB,"
                             " protect 0x{:X})",
                             needles()[static_cast<std::size_t>(which)], hit, region, size / 1024,
                             info.Protect);
                neighbourhood(hit);
                if (first) {
                    dissect(hit, region, size);
                }
            }
        }
        address = region + size;
    }

    logger::info("tocprobe: {} hit(s); {} regions, {:.1f} MB, {:.1f} s", hits, looked_at,
                 static_cast<double>(bytes) / (1024.0 * 1024.0),
                 static_cast<double>(GetTickCount() - started) / 1000.0);
    if (hits == 0) {
        logger::info("tocprobe: nothing. Either the archive is not mounted yet, or its names are"
                     " not kept as text once the table is built.");
    }
    return 0;
}

}  // namespace

void run(unsigned int delay_ms) {
    if (HANDLE handle = CreateThread(nullptr, 0, thread,
                                     reinterpret_cast<LPVOID>(
                                         static_cast<std::uintptr_t>(delay_ms)),
                                     0, nullptr)) {
        CloseHandle(handle);
    }
}

}  // namespace tocprobe
