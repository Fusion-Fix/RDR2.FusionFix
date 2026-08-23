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
        std::string("timerMessage") + "String",  // index 0: the one whose owner we want
        std::string("TXT_") + "Message",
        std::string("isTimerMessage") + "Low",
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

// The placeholder search gets no size cap and a much longer budget.
//
// Every "not found" in this investigation was really "not found in private
// committed regions up to 8 MB", because that cap was introduced to make the
// first scan finish at all. The widget objects could sit in a larger pool, and
// that gap was mine to close before reaching for anything heavier.
constexpr SIZE_T kNoCap = ~static_cast<SIZE_T>(0);
constexpr DWORD kLongBudgetMs = 600u * 1000u;
constexpr DWORD kProgressMs = 30u * 1000u;

// Per region, not per run.
//
// The uncapped scan stopped after 0.9 seconds and 351 MB because its twelve
// slots were all taken by one table -- Windows' own audio driver strings, with
// "mid" and "wdmaud2" around them. A single noisy neighbourhood must not be able
// to end the search; a region contributes a couple of hits and the scan moves
// on.
constexpr std::size_t kPerRegion = 6;
constexpr std::size_t kTotalHits = 400;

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
// What we are trying to reach: the parsed UIText whose name is TXT_Message and
// whose RawText is still the editor's placeholder.
//
// The name lives in its own allocation, so the object is whatever points at it.
// This finds those pointers and shows what sits beside them -- specifically any
// neighbouring pointer that leads to a short readable string, because the text
// member should be one of them.
// The binding path, not the element name.
//
// Nothing in the process points at "TXT_Message" -- the run that looked found
// only this plugin's own vector and its own stack. The binding paths are
// different: they appear twice each in the widget's memory with pointers of
// varying stride leading into them, so something holds them.
//
// And a binding is the better handle anyway. `RawText <- timerMessageString`
// belongs to TXT_Message, so whatever owns that path leads to the text object
// and therefore to the placeholder.
constexpr const char* kOwned = "timerMessageString";
constexpr std::size_t kMaxOwners = 8;
constexpr std::size_t kMaxPointers = 12;
constexpr std::ptrdiff_t kAround = 128;

// A short printable string at `address`, or empty.
std::string text_at(std::uintptr_t address) {
    char buffer[64]{};
    if (address == 0 || !copy_window(address, buffer, sizeof(buffer))) {
        return {};
    }
    std::size_t i = 0;
    while (i + 1 < sizeof(buffer) && buffer[i] >= 0x20 && buffer[i] < 0x7f) {
        ++i;
    }
    if (i < 3 || buffer[i] != 0) {
        return {};
    }
    return std::string(buffer, i);
}

// Does anything reachable from `object` lead to the placeholder?
//
// One level only. The binding record holds the path; the text lives in the
// element the binding belongs to, so the element is behind one of the pointers
// sitting next to it.
std::string peek_for_text(std::uintptr_t object) {
    char block[128]{};
    if (!copy_window(object, block, sizeof(block))) {
        return {};
    }
    for (std::size_t i = 0; i + 8 <= sizeof(block); i += 8) {
        std::uintptr_t value = 0;
        std::memcpy(&value, block + i, sizeof(value));
        const std::string text = text_at(value);
        if (text == "Message" || text == "12:34" || text == "HUD_SCORE_LABEL") {
            return text + " at +" + std::to_string(i);
        }
    }
    return {};
}

// Everything around one pointer, read as qwords -- strings and plain pointers
// alike. The previous run printed only the neighbours that led to text, which
// hid exactly the ones that lead to objects.
// Hex and ASCII, sixteen bytes to the line.
//
// The qword dump missed the thing it was looking for: at +40 it printed
// 0x0000000000656761, which is not an address at all -- it is the bytes "age",
// the tail of "Message" lying inline. A string stored in the record rather than
// behind a pointer is invisible to a scan that only follows pointers.
void raw(std::uintptr_t at) {
    constexpr std::ptrdiff_t kSpan = 128;
    char block[2 * kSpan]{};
    if (!copy_window(static_cast<std::uintptr_t>(static_cast<std::ptrdiff_t>(at) - kSpan), block,
                     sizeof(block))) {
        return;
    }
    logger::info("tocprobe:   --- bytes around it ---");
    for (std::size_t line = 0; line < sizeof(block); line += 16) {
        std::string hex;
        std::string ascii;
        for (std::size_t i = line; i < line + 16; ++i) {
            const auto value = static_cast<unsigned char>(block[i]);
            constexpr char kDigits[] = "0123456789ABCDEF";
            hex.push_back(kDigits[value >> 4]);
            hex.push_back(kDigits[value & 0xF]);
            hex.push_back(' ');
            ascii.push_back(value >= 0x20 && value < 0x7f ? static_cast<char>(value) : '.');
        }
        logger::info("tocprobe:     {:+5}  {} {}", static_cast<long long>(line) - kSpan, hex,
                     ascii);
    }
}

void owner(std::uintptr_t at, std::uintptr_t name) {
    logger::info("tocprobe:   owner candidate: pointer at 0x{:016X}", at);
    raw(at);
    for (std::ptrdiff_t offset = -kAround; offset <= kAround; offset += 8) {
        std::uintptr_t value = 0;
        char raw[8]{};
        if (!copy_window(static_cast<std::uintptr_t>(static_cast<std::ptrdiff_t>(at) + offset), raw,
                         sizeof(raw))) {
            continue;
        }
        std::memcpy(&value, raw, sizeof(value));
        if (value == name) {
            logger::info("tocprobe:     {:+5}  -> the name itself", offset);
            continue;
        }
        if (value == 0) {
            continue;
        }
        const std::string text = text_at(value);
        if (!text.empty()) {
            const bool placeholder = text == "Message" || text == "12:34";
            logger::info("tocprobe:     {:+5}  -> \"{}\"{}", offset, text,
                         placeholder ? "   <-- the placeholder" : "");
            continue;
        }
        // Not text. If it looks like a heap address, follow it one step.
        if (value < 0x10000 || value > 0x7FFFFFFFFFFFull) {
            continue;
        }
        const std::string found = peek_for_text(value);
        logger::info("tocprobe:     {:+5}  -> 0x{:016X}{}", offset, value,
                     found.empty() ? "" : ("   holds " + found));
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

// This thread's stack, and the array the targets live in.
//
// The previous run reported five owners and every one of them was ours: two
// stack slots and three consecutive words of the vector holding the addresses
// being searched for. Third time in this session that a scan found its own
// output, so this time the exclusions are explicit.
struct Ours {
    std::uintptr_t stack_low = 0;
    std::uintptr_t stack_high = 0;
    std::uintptr_t targets_low = 0;
    std::uintptr_t targets_high = 0;

    [[nodiscard]] bool contains(std::uintptr_t address) const {
        return (address >= stack_low && address < stack_high) ||
               (address >= targets_low && address < targets_high);
    }
};

// Every qword in the searchable regions equal to one of `targets`.
void find_pointers(const std::vector<std::uintptr_t>& targets) {
    Ours ours;
    ULONG_PTR low = 0;
    ULONG_PTR high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    ours.stack_low = low;
    ours.stack_high = high;
    ours.targets_low = reinterpret_cast<std::uintptr_t>(targets.data());
    ours.targets_high = ours.targets_low + targets.size() * sizeof(std::uintptr_t);
    logger::info("tocprobe:   ignoring our own stack 0x{:X}..0x{:X} and target list 0x{:X}..0x{:X}",
                 ours.stack_low, ours.stack_high, ours.targets_low, ours.targets_high);

    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    auto address = reinterpret_cast<std::uintptr_t>(si.lpMinimumApplicationAddress);
    const auto limit = reinterpret_cast<std::uintptr_t>(si.lpMaximumApplicationAddress);
    const DWORD started = GetTickCount();
    std::size_t shown = 0;
    static std::vector<char> buffer;

    while (address < limit && shown < kMaxPointers) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &info, sizeof(info)) == 0) {
            break;
        }
        const auto region = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        const SIZE_T size = info.RegionSize;
        if (size == 0 || GetTickCount() - started > kBudgetMs) {
            break;
        }
        if (readable(info) && size <= kMaxRegion) {
            buffer.assign(size, 0);
            if (copy_window(region, buffer.data(), buffer.size())) {
                for (std::size_t i = 0; i + 8 <= buffer.size() && shown < kMaxPointers; i += 8) {
                    std::uintptr_t value = 0;
                    std::memcpy(&value, buffer.data() + i, sizeof(value));
                    const std::uintptr_t at = region + i;
                    if (ours.contains(at)) {
                        continue;
                    }
                    for (std::uintptr_t target : targets) {
                        if (value == target) {
                            owner(at, target);
                            ++shown;
                            break;
                        }
                    }
                }
            }
        }
        address = region + size;
    }
    if (shown == 0) {
        logger::info("tocprobe:   nothing points at the name -- it is copied into the object, not"
                     " referenced");
    }
}

// The placeholder, as a string object rather than as loose text.
//
// The dump settled the layout: a string is a 32-byte record with the text held
// inline when it fits, its length at +16 and its capacity at +24. "TXT_Message"
// sat inline at +32 with 11 and 15 beside it; "timerMessageString", at 18
// characters, had a pointer instead.
//
// "Message" is seven characters, so it is always inline -- which is why five
// runs of looking for pointers to it found nothing. As a record it is exact:
//
//     "Message " ........ len == 7 ........ cap == 15
//
// Nothing else in the process looks like that by accident.
void find_placeholder() {
    logger::info("=== tocprobe: the placeholder as a string record ===");
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    auto address = reinterpret_cast<std::uintptr_t>(si.lpMinimumApplicationAddress);
    const auto limit = reinterpret_cast<std::uintptr_t>(si.lpMaximumApplicationAddress);
    const DWORD started = GetTickCount();
    DWORD reported = started;
    std::size_t found = 0;
    std::size_t looked_at = 0;
    unsigned long long bytes = 0;
    static std::vector<char> buffer;

    while (address < limit && found < kTotalHits) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &info, sizeof(info)) == 0) {
            break;
        }
        const auto region = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        const SIZE_T size = info.RegionSize;
        if (size == 0) {
            break;
        }
        if (GetTickCount() - started > kLongBudgetMs) {
            logger::info("tocprobe:   budget spent at 0x{:016X}", region);
            break;
        }
        if (GetTickCount() - reported > kProgressMs) {
            reported = GetTickCount();
            logger::info("tocprobe:   still going: {} regions, {:.1f} MB, {} s", looked_at,
                         static_cast<double>(bytes) / (1024.0 * 1024.0),
                         (GetTickCount() - started) / 1000);
        }
        if (readable(info) && size <= kNoCap && size > 32) {
            ++looked_at;
            bytes += size;
            buffer.assign(size, 0);
            if (copy_window(region, buffer.data(), buffer.size())) {
                // Two spellings, byte for byte, wherever they sit.
                //
                // The record shape was the wrong question: the hex dump had
                // UTF-16 in it -- "..n.e.l." -- and "Message" as UTF-16 is 16
                // bytes with its terminator, one past the fifteen that fit
                // inline. So it would live behind a pointer after all, as a wide
                // string no ASCII search could ever have found.
                //
                // Both are looked for now, with no assumption about what holds
                // them. If neither is anywhere in reach, the text is not in
                // memory in any form this can see, and that is the end of it.
                // Both hashes of the placeholder, as raw dwords.
                //
                // A complete pass over 10.9 GB found the word "Message" only
                // inside longer identifiers -- BusySpinner.Message, script
                // variable names, TXT_Message -- and in Windows' own audio
                // strings. It is not in memory as a string of its own, so the
                // widget holds it the way this engine holds everything else:
                // hashed. joaat as written and joaat lowercased, since the
                // engine uses both.
                // The sibling's placeholder too.
                //
                // The first hash hit sits at +0 of an object with a vtable at
                // +16 -- a C++ instance, not a data table. The widget has a
                // second text element right beside it, TXT_Timer, whose
                // placeholder is "12:34". If that hash turns up in the same
                // region with the same shape, the reading is settled.
                static const std::uint32_t kHashes[] = {0x8D1DF06Bu, 0x8A478F77u, 0xBB773F46u};
                static const unsigned char kWide[] = {'M', 0, 'e', 0, 's', 0, 's', 0,
                                                      'a', 0, 'g', 0, 'e', 0, 0,   0};
                std::size_t here = 0;
                for (std::size_t i = 0;
                     i + sizeof(kWide) <= buffer.size() && here < kPerRegion && found < kTotalHits;
                     ++i) {
                    const bool wide = std::memcmp(buffer.data() + i, kWide, sizeof(kWide)) == 0;
                    const bool narrow = !wide && std::memcmp(buffer.data() + i, "Message", 8) == 0;
                    bool hashed = false;
                    if (!wide && !narrow && i + 4 <= buffer.size()) {
                        std::uint32_t value = 0;
                        std::memcpy(&value, buffer.data() + i, sizeof(value));
                        for (std::uint32_t hash : kHashes) {
                            if (value == hash) {
                                hashed = true;
                                break;
                            }
                        }
                    }
                    if (!wide && !narrow && !hashed) {
                        continue;
                    }
                    ++found;
                    ++here;
                    logger::info("tocprobe:   {} \"Message\" at 0x{:016X}",
                                 hashed ? "hash" : (wide ? "UTF-16" : "ASCII"), region + i);
                    if (hashed) {
                        std::uint32_t value = 0;
                        std::memcpy(&value, buffer.data() + i, sizeof(value));
                        logger::info("tocprobe:     0x{:08X} = joaat(\"{}\")", value,
                                     value == 0xBB773F46u ? "12:34" : "Message");
                        // Aligned, and with a module pointer sixteen bytes back:
                        // the shape a vtable-bearing object has.
                        if (value != 0xBB773F46u && (region + i) % 16 == 0) {
                            g_candidates.push_back(region + i);
                        }
                    }
                    // Only the first of a region is worth 16 lines of hex.
                    if (here == 1) {
                        raw(region + i);
                    }
                    i += hashed ? 3 : sizeof(kWide);
                }
            }
        }
        address = region + size;
    }
    if (!g_candidates.empty()) {
        if (HANDLE handle = CreateThread(nullptr, 0, clear_thread, nullptr, 0, nullptr)) {
            CloseHandle(handle);
        }
    }
    logger::info("tocprobe:   {} hit(s) across {} regions, {:.1f} MB, {:.1f} s", found, looked_at,
                 static_cast<double>(bytes) / (1024.0 * 1024.0),
                 static_cast<double>(GetTickCount() - started) / 1000.0);
    if (found == 0) {
        logger::info("tocprobe:   the text is nowhere a byte comparison can reach it");
    }
}

// The candidates, and a key that clears them.
//
// Searching has gone as far as it usefully can. Three objects were found with
// the same shape -- a module pointer at +0, a small count at +8, joaat("Message")
// at +16 -- which reads like a vtable and a hashed text value. Whether that is
// really the label's text is answered in one second by writing to it and looking
// at the screen, not by another pass over ten gigabytes.
//
// F11 sets every candidate's hash to zero. If the word disappears, the field is
// found and so is the fix. If nothing happens, these objects are something else
// and no more scanning was going to tell us that.
std::vector<std::uintptr_t> g_candidates;

DWORD WINAPI clear_thread(LPVOID) {
    constexpr DWORD kGiveUpMs = 30u * 60u * 1000u;
    logger::info("tocprobe: press F11 to zero {} candidate(s) and watch the label",
                 g_candidates.size());
    const DWORD started = GetTickCount();
    while (GetTickCount() - started < kGiveUpMs) {
        if ((GetAsyncKeyState(VK_F11) & 0x8000) != 0) {
            for (std::uintptr_t at : g_candidates) {
                const std::uint32_t zero = 0;
                __try {
                    std::memcpy(reinterpret_cast<void*>(at), &zero, sizeof(zero));
                    logger::info("tocprobe:   cleared 0x{:016X}", at);
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    logger::info("tocprobe:   could not write 0x{:016X}", at);
                }
            }
            logger::info("tocprobe: done -- look at the timer");
            return 0;
        }
        Sleep(100);
    }
    return 0;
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

    std::vector<std::uintptr_t> owners;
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
                if (which == 0 && owners.size() < kMaxOwners) {
                    owners.push_back(hit);
                }
                (void)first;
            }
        }
        address = region + size;
    }

    logger::info("tocprobe: {} hit(s); {} regions, {:.1f} MB, {:.1f} s", hits, looked_at,
                 static_cast<double>(bytes) / (1024.0 * 1024.0),
                 static_cast<double>(GetTickCount() - started) / 1000.0);
    find_placeholder();

    if (!owners.empty()) {
        logger::info("=== tocprobe: who points at \"{}\" ({} address(es)) ===", kOwned,
                     owners.size());
        find_pointers(owners);
    }

    if (hits == 0) {
        logger::info("tocprobe: nothing. Either the archive is not mounted yet, or its names are"
                     " not kept as text once the table is built.");
    }
    return 0;
}

}  // namespace

void run(unsigned int delay_ms) {
#ifndef RDR2FF_RESEARCH_TOOLS
    (void)delay_ms;
#else
    if (HANDLE handle = CreateThread(nullptr, 0, thread,
                                     reinterpret_cast<LPVOID>(
                                         static_cast<std::uintptr_t>(delay_ms)),
                                     0, nullptr)) {
        CloseHandle(handle);
    }
#endif
}

}  // namespace tocprobe
