#pragma once

#include <cstddef>
#include <cstdint>

// How much of a packfile does the streaming code actually use?
//
// The question decides whether this project -- or RageOpenRDR2, which has the
// same problem and is open source -- can present a folder of loose files to the
// game as though it were a mounted archive.
//
// Assets inside an archive are never asked for by path. The chain is
//
//     name -> joaat -> the store's hash map -> slot -> (image << 16) | index
//
// and `index` is a position in the archive's table of contents, handed out by
// the mount loop at +0x2B3DED8. So the file device layer -- where a redirect is
// one string substitution -- sees an archive once, at mount, and never sees the
// assets inside it. That is why mounting a folder over `platform:/` cannot
// shadow an asset that lives inside an archive.
//
// Which leaves being an archive. This counts what that would cost: how many
// distinct virtuals the game calls on a real packfile, and which. Four or five
// and a custom packfile is a weekend; twenty and it is a project, and better
// known before than after.
//
// It works by giving one instance its own copy of its vtable, with every entry
// pointing at a counting stub that falls through to the original. Only that
// instance is affected -- packfiles share a vtable, and patching the shared one
// would count every archive in the game at once.
//
// Counts only. The stubs increment and jump; nothing is redirected, refused or
// changed.
//
// Compiles to nothing without RDR2FF_PROBES.
namespace packprobe {

// One counting stub, written into `stub`, which will live at `stub_address`.
//
//     F0 48 FF 05 <rel32>    lock inc qword ptr [rip+rel32]   -> counter
//     FF 25 <rel32>          jmp  qword ptr [rip+rel32]       -> *original_slot
//
// LOCK because streaming runs on more than one thread and a plain increment
// would quietly undercount. Flags are dead across the jump: the increment
// clobbers them and no calling convention carries flags into a call.
//
// Out of line, and taking the addresses rather than deriving them, for one
// reason: a wrong displacement here is not a wrong number in a log, it is the
// game jumping into nothing on the next frame. This way the self-test can build
// one against invented addresses and decode it back.
inline constexpr std::size_t kStubSize = 16;

inline void write_stub(unsigned char* stub, std::uintptr_t stub_address,
                       std::uintptr_t counter, std::uintptr_t original_slot) {
    stub[0] = 0xF0;
    stub[1] = 0x48;
    stub[2] = 0xFF;
    stub[3] = 0x05;
    const auto to_counter = static_cast<std::int32_t>(static_cast<std::intptr_t>(counter) -
                                                      static_cast<std::intptr_t>(stub_address + 8));
    stub[4] = static_cast<unsigned char>(to_counter & 0xFF);
    stub[5] = static_cast<unsigned char>((to_counter >> 8) & 0xFF);
    stub[6] = static_cast<unsigned char>((to_counter >> 16) & 0xFF);
    stub[7] = static_cast<unsigned char>((to_counter >> 24) & 0xFF);

    stub[8] = 0xFF;
    stub[9] = 0x25;
    const auto to_original = static_cast<std::int32_t>(
        static_cast<std::intptr_t>(original_slot) - static_cast<std::intptr_t>(stub_address + 14));
    stub[10] = static_cast<unsigned char>(to_original & 0xFF);
    stub[11] = static_cast<unsigned char>((to_original >> 8) & 0xFF);
    stub[12] = static_cast<unsigned char>((to_original >> 16) & 0xFF);
    stub[13] = static_cast<unsigned char>((to_original >> 24) & 0xFF);
    stub[14] = 0xCC;
    stub[15] = 0xCC;
}

void init(std::uintptr_t module_base);

}  // namespace packprobe
