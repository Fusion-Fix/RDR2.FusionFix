#include "detours.h"

#include <windows.h>

#include <psapi.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "log.h"
#include "mem.h"

namespace detours {
namespace {

// Every module in the process, so a jump target can be given a name.
struct Module {
    std::uintptr_t base;
    std::size_t size;
    std::string name;

    [[nodiscard]] bool contains(std::uintptr_t address) const {
        return address >= base && address < base + size;
    }
};

std::vector<Module> loaded_modules() {
    std::vector<Module> out;
    HMODULE handles[512]{};
    DWORD needed = 0;
    if (EnumProcessModules(GetCurrentProcess(), handles, sizeof(handles), &needed) == 0) {
        return out;
    }
    const std::size_t count = needed / sizeof(HMODULE);
    for (std::size_t i = 0; i < count && i < 512; ++i) {
        MODULEINFO info{};
        char name[MAX_PATH]{};
        if (GetModuleInformation(GetCurrentProcess(), handles[i], &info, sizeof(info)) == 0) {
            continue;
        }
        GetModuleBaseNameA(GetCurrentProcess(), handles[i], name, sizeof(name));
        out.push_back({reinterpret_cast<std::uintptr_t>(info.lpBaseOfDll),
                       static_cast<std::size_t>(info.SizeOfImage), name});
    }
    return out;
}

const Module* owner_of(const std::vector<Module>& modules, std::uintptr_t address) {
    for (const Module& m : modules) {
        if (m.contains(address)) {
            return &m;
        }
    }
    return nullptr;
}

bool read_guarded(std::uintptr_t from, std::uint8_t* to, std::size_t count) {
    __try {
        std::memcpy(to, reinterpret_cast<const void*>(from), count);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Where does a redirect at `at` land?
//
// Three shapes cover what hooking libraries write. A relative jump is the common
// one; MinHook writes exactly that. The other two appear when the target is too
// far for a rel32, which in a 121 MB module happens.
bool jump_target(std::uintptr_t at, const std::uint8_t* code, std::uintptr_t* out) {
    if (code[0] == 0xE9) {
        std::int32_t rel = 0;
        std::memcpy(&rel, code + 1, sizeof(rel));
        *out = at + 5 + static_cast<std::intptr_t>(rel);
        return true;
    }
    // jmp qword ptr [rip+disp32]
    if (code[0] == 0xFF && code[1] == 0x25) {
        std::int32_t disp = 0;
        std::memcpy(&disp, code + 2, sizeof(disp));
        std::uintptr_t slot = at + 6 + static_cast<std::intptr_t>(disp);
        std::uintptr_t target = 0;
        if (!read_guarded(slot, reinterpret_cast<std::uint8_t*>(&target), sizeof(target))) {
            return false;
        }
        *out = target;
        return true;
    }
    // mov rax, imm64 ; jmp rax
    if (code[0] == 0x48 && code[1] == 0xB8 && code[10] == 0xFF && code[11] == 0xE0) {
        std::memcpy(out, code + 2, sizeof(*out));
        return true;
    }
    return false;
}

// The game's own list of where its functions begin.
//
// A blind scan for E9 was tried on 2026-08-23 and produced 272,296 hits, because
// E9 is an ordinary byte in ordinary code. The exception directory is the
// difference between that and an answer: it names the first byte of every
// function in the image, so a jump found there is a redirect and not a
// coincidence.
struct RuntimeFunction {
    std::uint32_t begin;
    std::uint32_t end;
    std::uint32_t unwind;
};

void report_now(std::uintptr_t module_base) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module_base);
    const auto* nt =
        reinterpret_cast<const IMAGE_NT_HEADERS64*>(module_base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dir =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (dir.VirtualAddress == 0 || dir.Size == 0) {
        logger::info("detours: RDR2.exe has no exception directory to walk");
        return;
    }

    const auto* functions =
        reinterpret_cast<const RuntimeFunction*>(module_base + dir.VirtualAddress);
    const std::size_t count = dir.Size / sizeof(RuntimeFunction);
    const std::vector<Module> modules = loaded_modules();

    logger::info("detours: walking {} function starts in RDR2.exe", count);

    // Counted per module, because the interesting output is not a list of
    // addresses but "who hooked how many, and which".
    struct Hit {
        std::uintptr_t at;
        std::uintptr_t to;
        std::string owner;
    };
    std::vector<Hit> hits;

    for (std::size_t i = 0; i < count; ++i) {
        RuntimeFunction entry{};
        if (!read_guarded(reinterpret_cast<std::uintptr_t>(functions + i),
                          reinterpret_cast<std::uint8_t*>(&entry), sizeof(entry))) {
            break;
        }
        if (entry.begin == 0) {
            continue;
        }
        const std::uintptr_t at = module_base + entry.begin;
        std::uint8_t code[16]{};
        if (!read_guarded(at, code, sizeof(code))) {
            continue;
        }
        std::uintptr_t target = 0;
        if (!jump_target(at, code, &target)) {
            continue;
        }

        // A jump that stays inside the game is a tail call the compiler wrote,
        // not somebody's hook. Only a jump that leaves the module is a redirect.
        // A target belonging to no module is a hooking library's trampoline,
        // which MinHook allocates near the function it detours rather than
        // inside any image.
        //
        // These used to be labelled "probably RDR2.FusionFix.asi", which was true
        // while this plugin was the only thing here using MinHook and becomes a
        // lie the moment anything else is. Lenny's Mod Loader uses it too, and a
        // run with that installed is the one this tool was built for.
        //
        // There is no way to tell two MinHook trampolines apart by address, so
        // they are not labelled at all. What separates them is the baseline: a
        // run without the other loader lists exactly this plugin's hooks, and
        // anything beyond that list on a later run belongs to whoever else is
        // here. The baseline as of 2026-08-31 is seventeen and is written down in
        // docs/research/README.md.
        const Module* owner = owner_of(modules, target);
        if (owner == nullptr) {
            hits.push_back({at, target, "trampoline (unmapped -- diff against the baseline)"});
            continue;
        }
        if (owner->contains(module_base)) {
            continue;
        }
        hits.push_back({at, target, owner->name});
    }

    if (hits.empty()) {
        logger::info("detours: no function in RDR2.exe is redirected out of the module");
        return;
    }

    std::sort(hits.begin(), hits.end(),
              [](const Hit& a, const Hit& b) { return a.owner < b.owner; });

    std::string current;
    std::size_t in_group = 0;
    for (const Hit& hit : hits) {
        if (hit.owner != current) {
            if (!current.empty()) {
                logger::info("detours:   -- {} function(s) redirected into {}", in_group, current);
            }
            current = hit.owner;
            in_group = 0;
            logger::info("detours: {}", current);
        }
        ++in_group;
        if (in_group <= 200) {
            logger::info("detours:   RDR2.exe +0x{:X}  ->  0x{:016X}", hit.at - module_base,
                         hit.to);
        }
    }
    logger::info("detours:   -- {} function(s) redirected into {}", in_group, current);
    logger::info("detours: {} redirect(s) in total", hits.size());
}

DWORD WINAPI run(LPVOID parameter) {
    const auto module_base = reinterpret_cast<std::uintptr_t>(parameter);

    // Three times, because there is no moment that is certainly late enough.
    // Another plugin hooks at load; a mod loader may hook when the thing it
    // redirects is first touched, which can be minutes in.
    const int when[] = {20, 60, 180};
    for (int seconds : when) {
        Sleep(seconds * 1000);
        logger::info("");
        logger::info("--- detours, {} s in ---", seconds);
        report_now(module_base);
    }
    return 0;
}

}  // namespace

void init(std::uintptr_t module_base) {
#ifndef RDR2FF_PROBES
    (void)module_base;
#else
    if (HANDLE handle =
            CreateThread(nullptr, 0, run, reinterpret_cast<LPVOID>(module_base), 0, nullptr)) {
        CloseHandle(handle);
    }
#endif
}

}  // namespace detours
