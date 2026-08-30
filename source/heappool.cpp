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

}  // namespace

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
#ifdef RDR2FF_PROBES
    const Finding late = scan();
    describe("after Arxan decrypted", late);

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
