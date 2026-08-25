#include "timermessage.h"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <string>
#include <vector>

#include "log.h"
#include "mem.h"

namespace timermessage {
namespace {

constexpr const char* kKnownVersion = "1.0.1491.50";

// The countdown widget's message field shows its design-time placeholder.
//
// `core/countdown_timer.ymt` gained a second text node in a patch. It binds its
// text to `timerMessageString`, and when that yields nothing the widget keeps
// what the file authored -- the literal word "Message" -- and draws it over the
// timer.
//
// The literal is in memory, but not where three earlier searches looked. It is
// not inside the loaded asset or anywhere a pointer from the asset reaches: it
// sits in a private allocation of its own, in a region that reads like the .ymt
// with its element and value names intact:
//
//     Font....$title.........Message.... ....rage__LayoutParamInstanceAsset
//     ........RawText.........timerMessageString.........PATH_RELATIVE
//
// So the fix is one byte -- provided the right "Message" is found, and there are
// several wrong ones.
constexpr const char* kAnchor = "timerMessageString";
constexpr const char* kPlaceholder = "Message";

// What the widget might have turned the literal into.
//
// Writing to all three ASCII candidates while the countdown was on screen
// changed nothing, and that is the first clean negative in this whole line --
// the timing was right for once. Which leaves the possibility that the drawn
// copy is not this byte sequence at all:
//
//   the search has been ASCII throughout, and RAGE draws UI text as UTF-16
//   rschi has written MESSAGE in capitals every single time, which is either
//   the style uppercasing at draw time or the widget doing it when it builds
//
// Both are cheap to look for and neither has been looked for.
struct Needle {
    const char* text;
    bool wide;
};

constexpr Needle kNeedles[] = {
    {"Message", false},
    {"Message", true},
    {"MESSAGE", false},
    {"MESSAGE", true},
};

// The anchor is what makes this safe.
//
// `Message` on its own occurs in at least five places, among them
// `fwuiInputMessageAccept` and two copies in mapped regions that have nothing to
// do with this widget. `timerMessageString` occurs where this widget's binding
// is, and the placeholder sat 0x100 bytes in front of it. Anchoring on the rare
// string and walking back a bounded distance picks the one and refuses the rest.
constexpr std::size_t kLookBack = 0x400;

// The instance, as opposed to the template.
//
// Writing to the block that reads like the .ymt changed nothing on screen, three
// times, and the differential says why. Listing every standalone "Message" in
// the process, with and without a countdown up, gives five constant ones and one
// that appears with the widget:
//
//   0x…6469B189   ...UI_EVENT_CHANNEL_STARTUP....Message....fwuiInputMessageAccept
//   0x…6469C665   ...tile_selected...............Message....fwuiInputMessageAccept
//   0x…67925208   ...BuyPrompt..................Message....fwuiInputMessageAccept
//   0x…67926660   ...back.......................Message....fwuiInputMessageBack
//   0x…67928F54   ...back.......................Message....fwuiInputMessageBack
//   0x…63527B4C   ..............................Message.?...GKc?...p..c?      <- new
//
// The five are input hints and are constant. The sixth has no element names
// around it at all -- just the string and then bytes that look like floats -- so
// it is a live UI object holding its text beside its layout numbers, which is
// what gets drawn. The widget copies the literal out of the template when it is
// built, and that is why editing the template afterwards could never work.
//
// There is no rare string to anchor on here, so the rule is exclusion: a
// standalone "Message" that is not one of the input hints, found while the
// countdown widget is resident.
// Which one to write to is a difference, not a description.
//
// Deciding it from the surrounding bytes went wrong immediately: the first run
// wrote to something that merely lacked an input-hint marker, seventeen seconds
// before the widget was even resident. The context of the real one -- a string
// followed by floats -- is not a signature, it is what one example looked like.
//
// What actually identified it was comparing two lists. So that is what this
// does: one pass while the countdown widget is unloaded records every standalone
// placeholder in the process, and the pass taken while it is loaded writes only
// to addresses that were not there before.
std::vector<std::uintptr_t> g_baseline;
bool g_have_baseline = false;

bool in_baseline(std::uintptr_t at) {
    for (std::uintptr_t known : g_baseline) {
        if (known == at) {
            return true;
        }
    }
    return false;
}

// Budgets, so a sweep that finds nothing ends rather than runs.
constexpr std::size_t kMaxBytes = 8ull * 1024 * 1024 * 1024;
// A pass that stops at 60 seconds covered 3.2 GB of about nine, so the region
// holding the answer was a matter of luck. Passes are rare now -- one baseline,
// then one when the widget loads -- so they can afford to finish.
constexpr DWORD kMaxMilliseconds = 240 * 1000;

// Is the whole region readable? Touching one byte per page answers it, and a
// region that faults is skipped rather than taking the pass with it.
bool readable_through(const std::uint8_t* data, std::size_t size) {
    __try {
        for (std::size_t offset = 0; offset < size; offset += 4096) {
            volatile std::uint8_t probe = data[offset];
            (void)probe;
        }
        volatile std::uint8_t last = data[size - 1];
        (void)last;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool copy_guarded(std::uintptr_t from, std::uint8_t* to, std::size_t count) {
    __try {
        std::memcpy(to, reinterpret_cast<const void*>(from), count);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// What to write over the placeholder.
//
// Emptying it is the fix. Emptying it is also a bad experiment: "the word is
// gone" and "the word was never drawn from here" and "we were too late" all look
// the same on screen, and the first run managed to be ambiguous in exactly that
// way -- it wrote nine seconds after the countdown was already up.
//
// A research build therefore writes seven Zs instead. Same length, same
// terminator, and the outcome is no longer a matter of interpretation: ZZZZZZZ
// on screen proves this block is what gets drawn, and Message still on screen
// proves it is not.
#ifdef RDR2FF_PROBES
constexpr const char* kReplacement = "ZZZZZZZ";
#else
constexpr const char* kReplacement = "";
#endif

// The marker in the same width as what it replaces.
bool write_guarded_wide(std::uintptr_t at, const char* text, bool wide) {
    __try {
        auto* out = reinterpret_cast<std::uint8_t*>(at);
        std::size_t i = 0;
        for (; text[i] != 0; ++i) {
            out[i * (wide ? 2 : 1)] = static_cast<std::uint8_t>(text[i]);
            if (wide) {
                out[i * 2 + 1] = 0;
            }
        }
        out[i * (wide ? 2 : 1)] = 0;
        if (wide) {
            out[i * 2 + 1] = 0;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool write_guarded(std::uintptr_t at, const char* text) {
    __try {
        std::size_t i = 0;
        for (; text[i] != 0; ++i) {
            reinterpret_cast<char*>(at)[i] = text[i];
        }
        reinterpret_cast<char*>(at)[i] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// memchr on the first byte, then compare.
//
// The first version called a comparison helper at every offset of every region
// and took 54 seconds over about a gigabyte -- long enough that it missed the
// window it was built to catch. This is the same search with the inner loop
// handed to the C library.
std::size_t find_standalone(const std::uint8_t* data, std::size_t size, std::size_t from,
                            const Needle& needle) {
    const std::size_t chars = std::strlen(needle.text);
    const std::size_t stride = needle.wide ? 2 : 1;
    const std::size_t span = chars * stride;
    if (size < span + stride + 1) {
        return SIZE_MAX;
    }
    std::size_t i = from < stride ? stride : from;
    while (i + span + stride <= size) {
        const auto* hit = static_cast<const std::uint8_t*>(
            std::memchr(data + i, needle.text[0], size - span - stride - i));
        if (hit == nullptr) {
            return SIZE_MAX;
        }
        i = static_cast<std::size_t>(hit - data);
        bool matches = i >= stride;
        for (std::size_t k = 0; matches && k < chars; ++k) {
            matches = data[i + k * stride] == static_cast<std::uint8_t>(needle.text[k]);
            if (matches && needle.wide) {
                matches = data[i + k * stride + 1] == 0;
            }
        }
        // A terminator on both sides, in the needle's own width.
        for (std::size_t k = 0; matches && k < stride; ++k) {
            matches = data[i - stride + k] == 0 && data[i + span + k] == 0;
        }
        if (matches) {
            return i;
        }
        ++i;
    }
    return SIZE_MAX;
}

bool standalone_at(const std::vector<std::uint8_t>& block, std::size_t offset, const char* text) {
    const std::size_t length = std::strlen(text);
    if (offset == 0 || offset + length + 1 > block.size()) {
        return false;
    }
    return block[offset - 1] == 0 && block[offset + length] == 0 &&
           std::memcmp(block.data() + offset, text, length) == 0;
}

// Blanking a string the game is going to read again.
//
// The page is private and already writable in every observation so far, but a
// resource block can be mapped read-only, and failing that quietly would look
// exactly like the fix not working.
bool make_writable(std::uintptr_t at, std::size_t span, DWORD* previous) {
    return VirtualProtect(reinterpret_cast<LPVOID>(at), span, PAGE_READWRITE, previous) != 0;
}

std::size_t apply(bool write, std::size_t* candidates_out) {
    const DWORD started = GetTickCount();
    std::size_t scanned = 0;
    std::size_t candidates = 0;
    std::size_t blanked = 0;
    std::size_t seen = 0;

    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    auto address = reinterpret_cast<std::uintptr_t>(info.lpMinimumApplicationAddress);
    const auto limit = reinterpret_cast<std::uintptr_t>(info.lpMaximumApplicationAddress);

    while (address < limit && scanned < kMaxBytes) {
        if (GetTickCount() - started > kMaxMilliseconds) {
            logger::info("timer: gave up after {} MB", scanned / (1024 * 1024));
            break;
        }
        MEMORY_BASIC_INFORMATION region{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &region, sizeof(region)) == 0) {
            break;
        }
        address = reinterpret_cast<std::uintptr_t>(region.BaseAddress) + region.RegionSize;

        // Private only. The widget's block was private, and the two false
        // positives that are not this widget were in mapped regions.
        const bool worth_reading =
            region.State == MEM_COMMIT && region.Type == MEM_PRIVATE &&
            (region.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY)) != 0 &&
            (region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0;
        if (!worth_reading || region.RegionSize == 0 || region.RegionSize > 512ull * 1024 * 1024) {
            continue;
        }

        // In place. Copying every region into a buffer is what made a pass take
        // 47 seconds over 7 GB -- the comparison was never the cost, the memory
        // bandwidth was. A fault takes the region with it and nothing else.
        const auto* data = static_cast<const std::uint8_t*>(region.BaseAddress);
        const std::size_t size = region.RegionSize;
        if (!readable_through(data, size)) {
            continue;
        }
        scanned += size;

        // Every standalone placeholder in the region, whether or not it belongs
        // to this widget.
        //
        // The point is no longer only to write. Writing to the template while a
        // countdown was on screen changed nothing, which says the widget reads
        // the string once when it is built and keeps its own copy -- so what is
        // wanted is the address that *appears* when a countdown does. Listing
        // them all, run after run, is what makes that difference visible.
        for (const Needle& needle : kNeedles)
        for (std::size_t j = 0; (j = find_standalone(data, size, j, needle)) != SIZE_MAX; ++j) {
            const auto base = reinterpret_cast<std::uintptr_t>(region.BaseAddress);
            const std::size_t from = j >= 40 ? j - 40 : 0;
            const std::size_t count = j + 48 < size ? j + 48 - from : 0;
            std::string context;
            for (std::size_t k = 0; k < count; ++k) {
                const std::uint8_t c = data[from + k];
                context.push_back(c >= 0x20 && c < 0x7F ? static_cast<char>(c) : '.');
            }
            const std::uintptr_t at = base + j;
            const bool known = g_have_baseline && in_baseline(at);
            logger::info("timer: \"{}\" ({}) at 0x{:016X}  {}{}", needle.text,
                         needle.wide ? "utf-16" : "ascii", at, context,
                         g_have_baseline ? (known ? "   [was there before]" : "   <-- NEW") : "");
            ++seen;

            if (!write) {
                g_baseline.push_back(at);
                continue;
            }
            if (!g_have_baseline || known) {
                continue;
            }
            ++candidates;

            DWORD before = 0;
            const std::size_t stride = needle.wide ? 2 : 1;
            const std::size_t span = (std::strlen(needle.text) + 1) * stride;
            const bool protection = make_writable(at, span, &before);
            if (!write_guarded_wide(at, kReplacement, needle.wide)) {
                logger::info("timer: writing 0x{:016X} failed", at);
                continue;
            }
            if (protection) {
                DWORD ignored = 0;
                VirtualProtect(reinterpret_cast<LPVOID>(at), span, before, &ignored);
            }
            std::uint8_t proof[32]{};
            if (!copy_guarded(at, proof, sizeof(proof) - 2) || proof[0] != 'Z') {
                logger::info("timer: the write at 0x{:016X} did not take", at);
                continue;
            }
            ++blanked;
            logger::info("timer: the new one at 0x{:016X} is now \"{}\"", at, kReplacement);
        }

        constexpr Needle anchor{kAnchor, false};
        constexpr Needle plain{kPlaceholder, false};
        for (std::size_t i = 1; (i = find_standalone(data, size, i, anchor)) != SIZE_MAX; ++i) {

            // Walk back to the nearest standalone placeholder.
            const std::size_t back = i > kLookBack ? i - kLookBack : 1;
            std::size_t found = 0;
            for (std::size_t j = back; j < i;) {
                const std::size_t hit = find_standalone(data, i, j, plain);
                if (hit == SIZE_MAX) {
                    break;
                }
                found = hit;
                j = hit + 1;
            }
            const auto base = reinterpret_cast<std::uintptr_t>(region.BaseAddress);
            if (found == 0) {
                logger::info("timer: an anchor at 0x{:016X} has no placeholder within 0x{:X} bytes",
                             base + i, kLookBack);
                continue;
            }

            ++candidates;
            logger::info("timer: placeholder at 0x{:016X}, {} bytes before the binding at 0x{:016X}",
                         base + found, i - found, base + i);
            if (!write) {
                continue;
            }

            DWORD previous = 0;
            const std::size_t span = std::strlen(kPlaceholder) + 1;
            const bool protected_ok = make_writable(base + found, span, &previous);
            if (!write_guarded(base + found, kReplacement)) {
                logger::info("timer: writing failed at 0x{:016X}", base + found);
                continue;
            }
            if (protected_ok) {
                DWORD ignored = 0;
                VirtualProtect(reinterpret_cast<LPVOID>(base + found), span, previous, &ignored);
            }

            char check[16]{};
            if (!copy_guarded(base + found, reinterpret_cast<std::uint8_t*>(check),
                              sizeof(check) - 1) ||
                std::strcmp(check, kReplacement) != 0) {
                logger::info("timer: the write at 0x{:016X} did not take", base + found);
                continue;
            }
            ++blanked;
            logger::info("timer: placeholder at 0x{:016X} is now \"{}\"", base + found,
                         kReplacement);
        }
    }

    if (candidates_out != nullptr) {
        *candidates_out = candidates;
    }
    logger::info("timer: {} MB in {} ms, {} standalone hit(s), {} anchored, {} written",
                 scanned / (1024 * 1024), GetTickCount() - started, seen, candidates, blanked);
    return blanked;
}

std::atomic<bool> g_asked{false};

}  // namespace

void sweep_now() {
    g_asked.store(true, std::memory_order_relaxed);
}

namespace {

DWORD WINAPI run(LPVOID) {
    // Early, then on and on.
    //
    // The first version waited a minute before looking, and the one run that
    // found the string blanked it nine seconds after the countdown was already
    // on screen -- the write was right and there was nothing left to watch it
    // change. Looking at fifteen seconds gets there before all but the most
    // determined player.
    //
    // And it keeps looking after a success. Whether the block is a template that
    // survives or something re-parsed per use is not known, and a placeholder
    // that comes back would otherwise be a mystery rather than a log line.
    // One baseline while nothing has asked for a countdown, then one when the
    // widget loads. No cadence: a pass is expensive and there are exactly two
    // moments worth taking one at.
    Sleep(20 * 1000);
    g_baseline.clear();
    apply(false, nullptr);
    g_have_baseline = true;
    logger::info("timer: baseline of {} placeholder(s) recorded -- waiting for the widget",
                 g_baseline.size());

    std::size_t total = 0;
    for (int attempt = 0; attempt < 200; ++attempt) {
        // Wait to be told, rather than looking on a clock.
        while (!g_asked.exchange(false, std::memory_order_relaxed)) {
            Sleep(500);
        }
        std::size_t candidates = 0;
        const std::size_t blanked = apply(true, &candidates);
        total += blanked;
        if (blanked == 0 && candidates == 0 && attempt < 4) {
            logger::info("timer: nothing to blank yet, attempt {}", attempt + 1);
        }
        if (blanked > 0 && total > blanked) {
            logger::info("timer: it came back and was blanked again ({} times now)", total);
        }
    }
    return 0;
}

}  // namespace

void init() {
#ifndef RDR2FF_PROBES
    // Not yet. The search is bounded and the write is one byte, but neither has
    // been seen to change anything on screen, and a fix nobody has watched work
    // is not a fix.
#else
    const std::string version = mem::main_module_version();
    if (version != kKnownVersion) {
        logger::info("timer: RDR2.exe is {} -- not sweeping", version.empty() ? "<unknown>"
                                                                              : version);
        return;
    }
    if (HANDLE handle = CreateThread(nullptr, 0, run, nullptr, 0, nullptr)) {
        CloseHandle(handle);
    }
    logger::info("timer: will look for the countdown placeholder every minute");
#endif
}

}  // namespace timermessage
