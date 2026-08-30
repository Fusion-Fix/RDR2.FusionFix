#include "heappool.h"

#include <windows.h>

#include <cstring>
#include <vector>

#include "log.h"
#include "mem.h"
#include "patterns.h"

namespace heappool {
namespace {

struct Finding {
    bool ran = false;
    std::size_t hits = 0;
    std::uintptr_t at = 0;      // absolute address of the match
    std::uintptr_t rva = 0;     // and the same as a module offset, for the docs
    std::uint32_t value = 0;
    bool value_read = false;
    double ms = 0.0;
};

Finding g_early;

// The read has to survive a page that is not there.
//
// Scanning at load means scanning an image Arxan may still be unpacking, and a
// match found at the edge of a readable page can have its immediate on the next
// one. Everything else in this plugin reads guarded; so does this.
bool peek(std::uintptr_t from, void* to, std::size_t count) {
    __try {
        std::memcpy(to, reinterpret_cast<const void*>(from), count);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

Finding scan() {
    Finding out;
    out.ran = true;

    LARGE_INTEGER frequency{};
    LARGE_INTEGER started{};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&started);

    const mem::Region module = mem::main_module();
    if (!module) {
        return out;
    }
    const auto pattern = mem::parse_pattern(patterns::kHeapSize);
    if (!pattern) {
        return out;
    }

    std::vector<std::uintptr_t> hits;
    for (const auto& [name, region] : mem::executable_sections(module)) {
        mem::find_all(region, *pattern, hits);
    }
    out.hits = hits.size();

    if (hits.size() == 1) {
        out.at = hits.front();
        out.rva = out.at - module.base;
        std::uint32_t value = 0;
        if (peek(out.at + patterns::kHeapSizeImmOffset, &value, sizeof(value))) {
            out.value = value;
            out.value_read = true;
        }
    }

    LARGE_INTEGER done{};
    QueryPerformanceCounter(&done);
    if (frequency.QuadPart != 0) {
        out.ms = static_cast<double>(done.QuadPart - started.QuadPart) * 1000.0 /
                 static_cast<double>(frequency.QuadPart);
    }
    return out;
}

void describe(const char* when, const Finding& finding) {
    if (!finding.ran) {
        logger::info("heap: {} -- did not run", when);
        return;
    }
    if (finding.hits != 1) {
        logger::info("heap: {} -- the size instruction matched {} time(s), need 1  ({:.1f} ms)",
                     when, finding.hits, finding.ms);
        return;
    }
    if (!finding.value_read) {
        logger::info("heap: {} -- found at module +0x{:X} but the immediate was not readable",
                     when, finding.rva);
        return;
    }
    logger::info("heap: {} -- module +0x{:X}, size {} bytes ({:.0f} MiB){}  ({:.1f} ms)", when,
                 finding.rva, finding.value,
                 static_cast<double>(finding.value) / (1024.0 * 1024.0),
                 finding.value == patterns::kHeapSizeVanilla ? "  <- the expected vanilla figure"
                                                             : "  <- NOT the expected 692 MiB",
                 finding.ms);
}

// What apply() did, kept until the log exists.
struct Outcome {
    bool attempted = false;
    bool written = false;
    int requested = 0;
    std::uint32_t before = 0;
    std::uint32_t after = 0;
    std::uintptr_t rva = 0;
    const char* refused = nullptr;
};

Outcome g_outcome;

constexpr int kMinimumMb = 692;   // the vanilla figure; below it there is nothing to gain
constexpr int kMaximumMb = 4096;  // the immediate is 32 bits

}  // namespace

void apply(int megabytes) {
    if (megabytes == 0) {
        return;
    }

    g_outcome.attempted = true;
    g_outcome.requested = megabytes;

    if (megabytes < kMinimumMb || megabytes > kMaximumMb) {
        g_outcome.refused = "outside 692..4096 MiB";
        return;
    }

    const Finding found = scan();
    if (found.hits != 1) {
        g_outcome.refused = "the size instruction did not match exactly once";
        return;
    }
    if (!found.value_read) {
        g_outcome.refused = "the immediate could not be read";
        return;
    }

    g_outcome.rva = found.rva;
    g_outcome.before = found.value;
    if (found.value != patterns::kHeapSizeVanilla) {
        g_outcome.refused = "the size is not the vanilla 692 MiB any more -- another mod, or"
                            " another game build";
        return;
    }

    const auto target = static_cast<std::uint32_t>(megabytes) * 1024u * 1024u;
    const std::uintptr_t at = found.at + patterns::kHeapSizeImmOffset;

    DWORD previous = 0;
    if (VirtualProtect(reinterpret_cast<LPVOID>(at), sizeof(target), PAGE_EXECUTE_READWRITE,
                       &previous) == 0) {
        g_outcome.refused = "the page could not be made writable";
        return;
    }
    std::memcpy(reinterpret_cast<void*>(at), &target, sizeof(target));
    DWORD restored = 0;
    VirtualProtect(reinterpret_cast<LPVOID>(at), sizeof(target), previous, &restored);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<LPCVOID>(at), sizeof(target));

    std::uint32_t back = 0;
    if (!peek(at, &back, sizeof(back))) {
        g_outcome.refused = "the value could not be read back";
        return;
    }
    g_outcome.after = back;
    if (back != target) {
        g_outcome.refused = "the value did not stick";
        return;
    }
    g_outcome.written = true;
}

void report() {
    if (!g_outcome.attempted) {
        return;
    }
    if (!g_outcome.written) {
        logger::info("heap: NOT raised to {} MiB -- {}", g_outcome.requested,
                     g_outcome.refused != nullptr ? g_outcome.refused : "unknown reason");
        if (g_outcome.before != 0) {
            logger::info("heap:   the size at module +0x{:X} reads {} bytes ({:.0f} MiB)",
                         g_outcome.rva, g_outcome.before,
                         static_cast<double>(g_outcome.before) / (1024.0 * 1024.0));
        }
        return;
    }
    logger::info("heap: raised from {:.0f} MiB to {:.0f} MiB at module +0x{:X}, read back and"
                 " verified",
                 static_cast<double>(g_outcome.before) / (1024.0 * 1024.0),
                 static_cast<double>(g_outcome.after) / (1024.0 * 1024.0), g_outcome.rva);
}

void probe_early() {
#ifdef RDR2FF_PROBES
    g_early = scan();
#endif
}

void report_early() {
#ifdef RDR2FF_PROBES
    describe("at load, before the worker started", g_early);
#endif
}

void probe_late() {
    // Did our value survive?
    //
    // Unconditional, unlike the measurement below it. Arxan tolerates the
    // detours this plugin installs, but nothing here had patched an immediate in
    // place before, and "the write succeeded" and "the write is still there once
    // the game is running" are different claims. This one costs a scan and
    // settles the second.
    if (g_outcome.written) {
        const Finding now = scan();
        if (now.hits == 1 && now.value_read && now.value == g_outcome.after) {
            logger::info("heap: still {:.0f} MiB now that the game is running -- the patch held",
                         static_cast<double>(now.value) / (1024.0 * 1024.0));
        } else if (now.hits == 1 && now.value_read) {
            logger::info("heap: WARNING the size now reads {} bytes ({:.0f} MiB), not the"
                         " {:.0f} MiB we wrote",
                         now.value, static_cast<double>(now.value) / (1024.0 * 1024.0),
                         static_cast<double>(g_outcome.after) / (1024.0 * 1024.0));
        } else {
            logger::info("heap: WARNING the size instruction can no longer be read back");
        }
    }

#ifdef RDR2FF_PROBES
    const Finding late = scan();
    if (!g_outcome.written) {
        describe("after Arxan decrypted", late);
    }

    if (g_early.ran && g_early.hits == 1 && late.hits == 1) {
        logger::info("heap: so the instruction is readable at load -- a patch can land before the");
        logger::info("heap:   game reads the size, which is the only moment that would work");
    } else if (g_early.ran && g_early.hits != 1 && late.hits == 1) {
        logger::info("heap: so it is NOT readable at load, only later. The size is read once at");
        logger::info("heap:   startup, so patching it needs an earlier foothold than this plugin");
        logger::info("heap:   has -- see the callbacks question in CLAUDE.md");
    }
#endif
}

}  // namespace heappool
