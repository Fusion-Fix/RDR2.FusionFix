#include "datafiles.h"

#include <windows.h>

#include <cstring>
#include <string>
#include <vector>

#include "log.h"
#include "mem.h"

namespace datafiles {
namespace {

// The literals the content pack code has to compare against.
//
// Only "setup2.xml" is readable in RDR2.exe on disk -- it sits in .rdata at RVA
// 0x3441028, outside anything Arxan encrypts. The rest are looked for at runtime
// because that is when the image is whole. Whichever exist get their references
// resolved; whichever do not are worth knowing about too, since it means the
// game works from hashes there and a name will never be findable as text.
constexpr const char* kLiterals[] = {
    "setup2.xml",
    "content.xml",
    "filesToEnable",
    "changeSetName",
    "contentChangeSets",
    "contentChangeSetGroups",
    "dataFiles",
    "disabledFiles",
    "RPF_FILE",
    "CONTENTS_ANIMATION",
    "CDataFileMgr",
};

// Every offset in `region` where `text` appears, including the terminator so a
// substring of a longer string does not count.
std::vector<std::uintptr_t> find_text(const mem::Region& region, const char* text) {
    std::vector<std::uintptr_t> hits;
    const std::size_t len = std::strlen(text) + 1;  // with the NUL
    for (const mem::Region& part : mem::readable_subranges(region)) {
        if (part.size < len) {
            continue;
        }
        const char* first = reinterpret_cast<const char*>(part.base);
        const char* last = first + (part.size - len);
        for (const char* p = first; p <= last; ++p) {
            if (*p == text[0] && std::memcmp(p, text, len) == 0) {
                hits.push_back(reinterpret_cast<std::uintptr_t>(p));
            }
        }
    }
    return hits;
}

// `lea reg, [rip+disp32]` pointing at `target`.
//
// This is how a string address is handed to a function, and it is the one form
// worth decoding by hand: REX.W, opcode 8D, and a modrm whose mod/rm select
// RIP-relative addressing. Seven bytes, no disassembler needed.
std::vector<std::uintptr_t> find_lea_references(const mem::Region& code, std::uintptr_t target) {
    std::vector<std::uintptr_t> refs;
    for (const mem::Region& part : mem::readable_subranges(code)) {
        if (part.size < 7) {
            continue;
        }
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(part.base);
        for (std::size_t i = 0; i + 7 <= part.size; ++i) {
            if ((bytes[i] & 0xF8) != 0x48 || bytes[i + 1] != 0x8D) {
                continue;
            }
            if ((bytes[i + 2] & 0xC7) != 0x05) {
                continue;
            }
            std::int32_t disp = 0;
            std::memcpy(&disp, bytes + i + 3, sizeof(disp));
            const std::uintptr_t insn = part.base + i;
            if (insn + 7 + static_cast<std::intptr_t>(disp) == target) {
                refs.push_back(insn);
            }
        }
    }
    return refs;
}

DWORD WINAPI thread(LPVOID) {
    logger::info("=== datafiles hunt ===");

    const mem::Region module = mem::main_module();
    if (!module) {
        logger::info("datafiles: no main module");
        return 0;
    }
    const auto sections = mem::executable_sections(module);
    logger::info("datafiles: module at 0x{:016X}, {:.1f} MB, {} executable section(s)",
                 module.base, static_cast<double>(module.size) / (1024.0 * 1024.0),
                 sections.size());

    // Rounds, because Arxan decrypts as the game runs and a literal that is
    // absent now may be present in a minute.
    constexpr int kRounds = 12;
    constexpr DWORD kRoundDelayMs = 10000;

    bool reported[std::size(kLiterals)] = {};

    for (int round = 1; round <= kRounds; ++round) {
        int found_this_round = 0;
        for (std::size_t i = 0; i < std::size(kLiterals); ++i) {
            if (reported[i]) {
                continue;
            }
            const auto hits = find_text(module, kLiterals[i]);
            if (hits.empty()) {
                continue;
            }
            reported[i] = true;
            ++found_this_round;
            logger::info("datafiles: \"{}\" at {} address(es)", kLiterals[i], hits.size());
            for (std::uintptr_t hit : hits) {
                logger::info("datafiles:   string  +0x{:X}", hit - module.base);
                std::size_t total = 0;
                for (const mem::NamedRegion& section : sections) {
                    for (std::uintptr_t ref : find_lea_references(section.region, hit)) {
                        logger::info("datafiles:     lea   +0x{:X}   ({})", ref - module.base,
                                     section.name);
                        ++total;
                    }
                }
                if (total == 0) {
                    logger::info("datafiles:     no lea reaches it yet -- still encrypted, or"
                                 " it is reached some other way");
                }
            }
        }
        if (found_this_round == 0) {
            logger::info("datafiles: round {} added nothing", round);
        }
        Sleep(kRoundDelayMs);
    }

    logger::info("datafiles: missing after {} rounds:", kRounds);
    for (std::size_t i = 0; i < std::size(kLiterals); ++i) {
        if (!reported[i]) {
            logger::info("datafiles:   \"{}\"", kLiterals[i]);
        }
    }
    logger::info("=== datafiles hunt done ===");
    return 0;
}

}  // namespace

void hunt(std::uintptr_t, unsigned int) {
    if (HANDLE handle = CreateThread(nullptr, 0, thread, nullptr, 0, nullptr)) {
        CloseHandle(handle);
    }
}

}  // namespace datafiles
