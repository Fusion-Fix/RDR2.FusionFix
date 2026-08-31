// Self-test for the pattern scanner and the framing maths.
//
// The scanner runs inside a packed process where a wrong result is either an
// access violation or a silently bogus address, so it gets checked here against
// buffers we control.

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <string>
#include <system_error>
#include <vector>

#include "dump.h"
#include "framelimit.h"
#include "framing.h"
#include "hunt.h"
#include "instance.h"
#include "log.h"
#include "mem.h"
#include "packprobe.h"
#include "provider.h"
#include "rpf8.h"

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        std::printf("  FAIL  %s\n", what);
        ++g_failures;
    } else {
        std::printf("  ok    %s\n", what);
    }
}

void check_near(double actual, double expected, double tolerance, const char* what) {
    const bool ok = std::fabs(actual - expected) <= tolerance;
    if (!ok) {
        std::printf("  FAIL  %s (got %.6f, expected %.6f)\n", what, actual, expected);
        ++g_failures;
    } else {
        std::printf("  ok    %s (%.6f)\n", what, actual);
    }
}

mem::Region region_of(const std::vector<std::uint8_t>& buffer) {
    return {reinterpret_cast<std::uintptr_t>(buffer.data()), buffer.size()};
}

void test_pattern_parsing() {
    std::puts("pattern parsing");

    const auto simple = mem::parse_pattern("C6 05 ? ? ? ? FF");
    check(simple.has_value(), "parses a signature with wildcards");
    check(simple && simple->bytes.size() == 7, "token count");
    check(simple && simple->mask[0] && !simple->mask[2] && simple->mask[6], "wildcard mask");

    check(mem::parse_pattern("  48   8B\tC4 ").has_value(), "tolerates extra whitespace");
    check(mem::parse_pattern("??").has_value(), "'??' is a wildcard too");
    check(!mem::parse_pattern("").has_value(), "rejects an empty signature");
    check(!mem::parse_pattern("ZZ").has_value(), "rejects non-hex");
    check(!mem::parse_pattern("C6 5").has_value(), "rejects a half byte");
}

void test_scanning() {
    std::puts("scanning");

    // Two matches of "C6 05 ?? ?? ?? ?? FF", at offsets 3 and 16.
    std::vector<std::uint8_t> buffer = {
        0x90, 0x90, 0x90,                                      // 0
        0xC6, 0x05, 0x11, 0x22, 0x33, 0x44, 0xFF,              // 3  match
        0xC6, 0x05, 0xAA, 0xBB, 0xCC, 0xDD, 0x00,              // 10 near miss (last byte)
        0xC6, 0x05, 0xDE, 0xAD, 0xBE, 0xEF, 0xFF,              // 17 match
        0x90, 0x90,                                            // 24
    };

    const auto pattern = mem::parse_pattern("C6 05 ? ? ? ? FF");
    const auto hits = mem::find_all(region_of(buffer), *pattern);

    check(hits.size() == 2, "finds exactly the two real matches");
    if (hits.size() == 2) {
        const auto base = reinterpret_cast<std::uintptr_t>(buffer.data());
        check(hits[0] - base == 3, "first hit offset");
        check(hits[1] - base == 17, "second hit offset");
        check(hits[0] < hits[1], "hits are in ascending order");
    }

    // A pattern starting with a wildcard must not take the memchr fast path.
    const auto leading_wildcard = mem::parse_pattern("? 05 ? ? ? ? FF");
    check(mem::find_all(region_of(buffer), *leading_wildcard).size() == 2,
          "handles a leading wildcard");

    // Nothing to find.
    const auto absent = mem::parse_pattern("DE AD C0 DE FA CE");
    check(mem::find_all(region_of(buffer), *absent).empty(), "reports no hits for an absent pattern");

    // A pattern longer than the region must not read past the end.
    std::vector<std::uint8_t> tiny = {0xC6, 0x05};
    check(mem::find_all(region_of(tiny), *pattern).empty(), "pattern longer than the region");

    // Appending overload accumulates.
    std::vector<std::uintptr_t> accumulated;
    mem::find_all(region_of(buffer), *pattern, accumulated);
    mem::find_all(region_of(buffer), *pattern, accumulated);
    check(accumulated.size() == 4, "the appending overload accumulates across calls");
}

void test_unreadable_pages() {
    std::puts("unreadable pages");

    const SIZE_T page = 0x1000;
    auto* base = static_cast<std::uint8_t*>(
        VirtualAlloc(nullptr, page * 3, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(base != nullptr, "allocated a three page scratch region");
    if (base == nullptr) {
        return;
    }

    // Put a match in page 0 and another in page 2, then make page 1 poison.
    const std::uint8_t needle[] = {0xC6, 0x05, 0x11, 0x22, 0x33, 0x44, 0xFF};
    std::memcpy(base, needle, sizeof(needle));
    std::memcpy(base + page * 2, needle, sizeof(needle));

    DWORD old = 0;
    check(VirtualProtect(base + page, page, PAGE_NOACCESS, &old) != 0, "made the middle page NOACCESS");

    const auto pattern = mem::parse_pattern("C6 05 ? ? ? ? FF");
    const mem::Region region{reinterpret_cast<std::uintptr_t>(base), page * 3};
    const auto hits = mem::find_all(region, *pattern);

    // If the scanner ignored page protection this would have crashed instead.
    check(hits.size() == 2, "scans around an unreadable page without faulting");

    VirtualFree(base, 0, MEM_RELEASE);
}

void test_rip_relative() {
    std::puts("RIP-relative resolution");

    // C6 05 <disp32> FF  ->  mov byte ptr [rip+disp], 0FFh, 7 bytes long.
    std::vector<std::uint8_t> buffer(64, 0x90);
    buffer[0] = 0xC6;
    buffer[1] = 0x05;
    const std::int32_t displacement = 0x20;
    std::memcpy(buffer.data() + 2, &displacement, sizeof(displacement));
    buffer[6] = 0xFF;

    const auto insn = reinterpret_cast<std::uintptr_t>(buffer.data());
    const auto target = mem::resolve_rip_relative(insn, 2, 7);
    check(target == insn + 7 + 0x20, "forward displacement");

    const std::int32_t backwards = -0x10;
    std::memcpy(buffer.data() + 2, &backwards, sizeof(backwards));
    check(mem::resolve_rip_relative(insn, 2, 7) == insn + 7 - 0x10, "negative displacement");

    check(mem::resolve_rip_relative(0, 2, 7) == 0, "a null instruction resolves to null");
}

void test_module_introspection() {
    std::puts("module introspection");

    const mem::Region module = mem::main_module();
    check(static_cast<bool>(module), "reads its own module headers");
    check(module.contains(reinterpret_cast<std::uintptr_t>(&test_module_introspection)),
          "the module region contains our own code");

    const mem::Region text = mem::section(module, ".text");
    check(static_cast<bool>(text), "finds .text");
    check(text.contains(reinterpret_cast<std::uintptr_t>(&test_module_introspection)),
          ".text contains our own code");
    check(mem::section(module, ".nope").base == 0, "a missing section yields an empty region");

    const auto executables = mem::executable_sections(module);
    check(!executables.empty(), "enumerates executable sections");

    // This test executable carries no VERSIONINFO resource, so the only thing
    // worth asserting here is that the absence is handled rather than crashed
    // on. The real check is the version line the plugin logs from RDR2.exe.
    const std::string version = mem::main_module_version();
    check(version.empty() || version.find('.') != std::string::npos,
          "version lookup returns either nothing or a dotted version");
    std::printf("        version string: \"%s\"\n", version.c_str());
}

void test_framing() {
    std::puts("framing maths");

    const double k = framing::correction_factor(3440, 1440);
    check_near(k, (16.0 / 9.0) / (3440.0 / 1440.0), 1e-9, "k at 3440x1440");
    check_near(k, 0.744186, 1e-5, "k matches the value from the design notes");

    check_near(framing::correction_factor(1920, 1080), 1.0, 1e-12, "16:9 needs no correction");
    check_near(framing::correction_factor(1600, 1200), 1.0, 1e-12, "4:3 is left alone");
    check(framing::correction_factor(0, 0) == 1.0, "degenerate resolution is a no-op");

    // 32:9 must clamp to the 2.4 aspect, not scale all the way down.
    const double super = framing::correction_factor(5120, 1440);
    check_near(super, (16.0 / 9.0) / framing::kMaxCorrectedAspect, 1e-9, "32:9 clamps");
    check(super > (16.0 / 9.0) / (5120.0 / 1440.0), "the clamp is less aggressive than the raw ratio");

    // The correction is in tangent space: scaling the angle directly would give
    // 60 * 0.744186 = 44.65 degrees, which is a different (wrong) number.
    const double corrected = framing::corrected_vfov_deg(60.0, k);
    check_near(corrected, 2.0 * std::atan(k * std::tan(30.0 * std::numbers::pi / 180.0)) * 180.0 /
                              std::numbers::pi,
               1e-9, "60 deg vFOV corrected");
    check(std::fabs(corrected - 60.0 * k) > 1.0, "tangent space differs from naive angle scaling");
    check_near(framing::corrected_vfov_deg(60.0, 1.0), 60.0, 1e-9, "k = 1 is the identity");

    // Undoing a correction, which is what the stale-echo refresh does.
    //
    // The plugin gets its own output back ten to fifteen frames late, recognises
    // it, and has to recover the value the game authored before it can redo the
    // correction for the current weight. Dividing by the same factor is that
    // inverse, exactly, because the whole correction is one multiplication in
    // tangent space.
    for (const double f : {0.744186, 0.9, 0.93761, 1.0}) {
        const double there = framing::corrected_vfov_deg(54.3021, f);
        check_near(framing::corrected_vfov_deg(there, 1.0 / f), 54.3021, 1e-9,
                   "correcting and uncorrecting returns the authored value");
    }

    // The two flashes measured on 2026-08-21, reproduced from the log.
    //
    // Both are a value this plugin wrote at one weight and was handed back at
    // another. If these numbers ever stop matching, the refresh is computing a
    // different correction than the one that produced the flash.
    check_near(framing::corrected_vfov_deg(49.4566, framing::blended_factor(k, 0.3688)), 45.2818,
               1e-3, "the 11:30:36 flash is our own output from weight 0.3688");
    check_near(framing::corrected_vfov_deg(54.3021, framing::blended_factor(k, 0.3498)), 50.0612,
               1e-3, "the 11:33:58 flash is our own output from weight 0.3498");

    // Deriving k from the game's own bar fraction. The constants are the values
    // measured in the running game, see docs/messungen.md.
    constexpr double kBarPerWeight = 0.127907;  // = (1 - k)/2 at 3440x1440
    check_near(framing::correction_factor_from_bars(kBarPerWeight * 1.0, 1.0), k, 1e-5,
               "k recovered from the fully letterboxed frame");
    check_near(framing::correction_factor_from_bars(kBarPerWeight * 0.25, 0.25), k, 1e-5,
               "k recovered mid-ramp, weight cancels out");
    check_near(framing::correction_factor_from_bars(0.0, 0.0), 1.0, 1e-12,
               "no letterbox on screen -> no answer, returns identity");
    check_near(framing::correction_factor_from_bars(0.0001, 0.0001), 1.0, 1e-12,
               "a weight too small to divide by is rejected rather than amplified");

    // Blending: gameplay untouched, full letterbox fully corrected.
    check_near(framing::blended_factor(k, 0.0), 1.0, 1e-12, "no letterbox -> no correction");
    check_near(framing::blended_factor(k, 1.0), k, 1e-12, "full letterbox -> full correction");
    check_near(framing::blended_factor(k, 0.5), 1.0 + (k - 1.0) * 0.5, 1e-12, "half way");
    check_near(framing::blended_factor(k, 5.0), k, 1e-12, "out of range input is clamped");
    check_near(framing::blended_factor(k, -1.0), 1.0, 1e-12, "negative input is clamped");
}

void test_logger_fallback() {
    std::puts("logger fallback");

    // A module handle that was never loaded makes GetModuleFileNameW fail, so
    // the "beside the .asi" candidate drops out and the fallback has to carry
    // it. That is exactly the situation in the game folder, which grants the
    // user ReadAndExecute only: existing files may be written, new ones may not
    // be created.
    const auto bogus = reinterpret_cast<HMODULE>(static_cast<std::uintptr_t>(0xDEAD0000));

    check(logger::open(bogus), "opens a log even when the module path is unusable");
    const std::wstring path = logger::path();
    check(!path.empty(), "reports where it ended up");

    logger::info("self-test wrote this line");
    logger::close();

    if (!path.empty()) {
        std::printf("        fell back to: %s\n", std::filesystem::path(path).string().c_str());
        check(std::filesystem::exists(path), "the fallback log really exists on disk");
        check(std::filesystem::file_size(path) > 0, "and it has content");

        wchar_t local[MAX_PATH]{};
        const DWORD written = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
        check(written > 0 && written < MAX_PATH && path.find(local) == 0,
              "the fallback is under %LOCALAPPDATA%");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
}

void test_hunt() {
    std::puts("value hunt");

    // A scratch page playing the part of .data.
    constexpr std::size_t kFloats = 64;
    auto* page = static_cast<float*>(
        VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(page != nullptr, "allocated a scratch page");
    if (page == nullptr) {
        return;
    }
    for (std::size_t i = 0; i < kFloats; ++i) {
        page[i] = 1000.0f;  // out of every window we search
    }

    const mem::Region region{reinterpret_cast<std::uintptr_t>(page), kFloats * sizeof(float)};

    // Three plants inside the degree window, one just outside it.
    page[4] = 50.0f;   // will change and keep changing  -> per-frame
    page[9] = 55.0f;   // will change once, then hold    -> stable
    page[14] = 60.0f;  // will not change at all         -> dropped
    page[20] = 95.0f;  // outside [10..90]               -> never collected

    auto candidates = hunt::collect(region, 10.0f, 90.0f);
    check(candidates.size() == 3, "collects exactly the in-range floats");
    check(std::none_of(candidates.begin(), candidates.end(),
                       [&](const hunt::Candidate& c) {
                           return c.address == reinterpret_cast<std::uintptr_t>(&page[20]);
                       }),
          "a value outside the window is not collected");
    check(std::all_of(candidates.begin(), candidates.end(),
                      [](const hunt::Candidate& c) { return c.address % 4 == 0; }),
          "every candidate is 4-byte aligned");

    // "Cutscene": two of them move.
    page[4] = 35.0f;
    page[9] = 42.0f;
    hunt::keep_changed(candidates, 10.0f, 90.0f, 0.01f);
    check(candidates.size() == 2, "unchanged values are dropped");

    // A frame later only one keeps moving.
    page[4] = 35.5f;
    hunt::resample(candidates);

    int per_frame = 0;
    int stable = 0;
    for (const auto& c : candidates) {
        if (std::fabs(c.later - c.cutscene) > 1e-6f) {
            ++per_frame;
        } else {
            ++stable;
        }
    }
    check(per_frame == 1, "one candidate is rewritten every frame");
    check(stable == 1, "one candidate is stable during the cutscene");

    // A value that leaves the window between passes must be dropped by the
    // range check. It changed by a lot, so min_change alone would keep it --
    // this pins down which rule does the work.
    auto leaving = hunt::collect(region, 10.0f, 90.0f);
    const auto addr9 = reinterpret_cast<std::uintptr_t>(&page[9]);
    check(std::any_of(leaving.begin(), leaving.end(),
                      [&](const hunt::Candidate& c) { return c.address == addr9; }),
          "the value is a candidate before it leaves the window");
    page[9] = 500.0f;
    hunt::keep_changed(leaving, 10.0f, 90.0f, 0.01f);
    check(std::none_of(leaving.begin(), leaving.end(),
                       [&](const hunt::Candidate& c) { return c.address == addr9; }),
          "a value that left the window is dropped, not kept as a wild reading");

    VirtualFree(page, 0, MEM_RELEASE);
}

void test_image_dump() {
    std::puts("image dump");

    const mem::Region module = mem::main_module();
    const auto out = std::filesystem::temp_directory_path() / "scanner_test_selfdump.exe";

    std::error_code ec;
    std::filesystem::remove(out, ec);

    const dump::Result result = dump::write_image(module, out);
    check(result.ok, "dumps its own image");
    if (!result.ok) {
        return;
    }
    std::printf("        %zu bytes in %.2f s, %zu unreadable\n", result.bytes_written,
                result.seconds, result.unreadable_bytes);

    check(result.bytes_written == module.size, "the dump covers the whole image");
    check(std::filesystem::file_size(out, ec) == module.size, "file size matches SizeOfImage");

    // Re-read it and verify it is a PE whose file offsets equal RVAs.
    std::vector<std::uint8_t> file(module.size);
    {
        std::ifstream in(out, std::ios::binary);
        check(static_cast<bool>(in), "the dump can be reopened");
        in.read(reinterpret_cast<char*>(file.data()), static_cast<std::streamsize>(module.size));
    }

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(file.data());
    check(dos->e_magic == IMAGE_DOS_SIGNATURE, "the dump starts with MZ");

    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(file.data() + dos->e_lfanew);
    check(nt->Signature == IMAGE_NT_SIGNATURE, "PE signature survived");
    check(nt->OptionalHeader.SizeOfImage == module.size, "SizeOfImage is unchanged");
    check(nt->OptionalHeader.FileAlignment == nt->OptionalHeader.SectionAlignment,
          "FileAlignment was raised to SectionAlignment");

    const auto* section = IMAGE_FIRST_SECTION(nt);
    bool offsets_match = true;
    bool within_file = true;
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (section[i].PointerToRawData != section[i].VirtualAddress) {
            offsets_match = false;
        }
        const std::size_t end = static_cast<std::size_t>(section[i].PointerToRawData) +
                                section[i].SizeOfRawData;
        if (end > module.size) {
            within_file = false;
            std::printf("        section %u claims up to 0x%zX, file ends at 0x%zX\n", i, end,
                        module.size);
        }
    }
    check(offsets_match, "every section's file offset equals its RVA");
    // SizeOfImage need not be section-aligned, so rounding the last section up
    // can claim bytes that were never written. Ghidra rejects such a file.
    check(within_file, "no section claims bytes past the end of the dump");

    // The decisive property: an address the plugin logs as "module +X" must be
    // at file offset X. Compare a chunk of our own code through both paths.
    const auto probe = reinterpret_cast<std::uintptr_t>(&test_pattern_parsing);
    const std::size_t rva = probe - module.base;
    check(rva + 32 < module.size, "the probe function lies inside the image");
    check(std::memcmp(file.data() + rva, reinterpret_cast<const void*>(probe), 32) == 0,
          "code at file offset X matches memory at base+X");

    std::filesystem::remove(out, ec);
}

// The frame limiter's schedule, which is the only arithmetic in it.
//
// Checked here rather than in a play session because the failure it guards
// against is not visible: a cap that drifts to 59.4 fps instead of 60 looks
// exactly like a cap that works.
void test_frame_limit_schedule() {
    std::printf("frame limit schedule\n");

    // A period of 1000 for readability -- ticks, not milliseconds.
    constexpr long long period = 1000;

    // Early: wait for the slot, and the slot after it is exactly one period on.
    const auto early = framelimit::schedule(4700, 5000, period);
    check(early.deadline == 5000, "an early frame waits for its slot");
    check(early.next == 6000, "and the slot after it is exactly one period on");

    // The drift this is here to prevent: waiting overshoots, and the next slot
    // must still be measured from the slot, not from when we woke up.
    const auto woke_late = framelimit::schedule(5040, 6000, period);
    check(woke_late.next == 7000, "an overshot wait does not push the schedule out");

    // Ten frames of overshooting must not add up.
    long long next = 1000;
    long long now = 0;
    for (int i = 0; i < 10; ++i) {
        const auto slot = framelimit::schedule(now, next, period);
        now = slot.deadline + 40;  // woke 40 ticks late, every time
        next = slot.next;
    }
    check(next == 11000, "ten overshot frames still land on the tenth slot");

    // A little late: no wait, and the next frame gets the remainder.
    const auto late = framelimit::schedule(5300, 5000, period);
    check(late.deadline == 5300, "a late frame does not wait");
    check(late.next == 6000, "and the next slot is unchanged, so the average holds");

    // Exactly one period late is still "a little" -- the boundary, spelled out
    // because it is the one an off-by-one lands on.
    const auto boundary = framelimit::schedule(6000, 5000, period);
    check(boundary.next == 6000, "exactly one period late keeps the schedule");

    // More than a period late: start again from here rather than running
    // uncapped to catch up.
    const auto adrift = framelimit::schedule(20000, 5000, period);
    check(adrift.deadline == 20000, "a frame far behind does not wait");
    check(adrift.next == 21000, "and the schedule restarts from now");
}

// The duplicate-install guard.
//
// Two copies of this plugin in one process fought over the camera on 2026-08-30
// and the log said nothing about it. The claim is what stops that, so it is
// worth one check that it actually refuses the second caller -- the failure mode
// being a guard that returns true to everybody and looks installed.
void test_single_instance() {
    std::printf("single instance guard\n");

    check(instance::claim(), "the first copy in a process claims it");
    check(!instance::claim(), "a second copy in the same process is refused");
    check(!instance::claim(), "and a third, so the claim is held rather than consumed");
}

// The counting stub the packfile census writes.
//
// Everything else in that probe fails as a wrong number in a log. This fails as
// the game jumping into nothing on the next frame, so the two displacements are
// decoded back here against invented addresses rather than trusted.
void test_counting_stub() {
    std::printf("packfile census stub\n");

    constexpr std::uintptr_t stub_at = 0x0000000140001000ULL;
    constexpr std::uintptr_t counter = 0x0000000140002000ULL;
    constexpr std::uintptr_t slot = 0x0000000140000800ULL;

    unsigned char stub[packprobe::kStubSize]{};
    packprobe::write_stub(stub, stub_at, counter, slot);

    check(stub[0] == 0xF0 && stub[1] == 0x48 && stub[2] == 0xFF && stub[3] == 0x05,
          "lock inc qword ptr [rip+disp32]");
    check(stub[8] == 0xFF && stub[9] == 0x25, "jmp qword ptr [rip+disp32]");

    // The increment is 8 bytes long, so its displacement is measured from there.
    std::int32_t to_counter = 0;
    std::memcpy(&to_counter, stub + 4, sizeof(to_counter));
    check(stub_at + 8 + to_counter == counter, "the increment reaches the counter");

    // The jump is 6 bytes and starts at +8, so its displacement is measured
    // from +14 -- the off-by-one this check exists for.
    std::int32_t to_slot = 0;
    std::memcpy(&to_slot, stub + 10, sizeof(to_slot));
    check(stub_at + 14 + to_slot == slot, "the jump reaches the pointer slot");

    // Backwards as well as forwards: the counters sit below the stubs in the
    // block, so negative displacements are the normal case, not the exception.
    packprobe::write_stub(stub, stub_at, stub_at - 0x4000, stub_at - 0x8000);
    std::memcpy(&to_counter, stub + 4, sizeof(to_counter));
    std::memcpy(&to_slot, stub + 10, sizeof(to_slot));
    check(to_counter < 0 && stub_at + 8 + to_counter == stub_at - 0x4000,
          "a counter below the stub gives a negative displacement");
    check(to_slot < 0 && stub_at + 14 + to_slot == stub_at - 0x8000,
          "and so does a slot below it");
}

// The RPF8 writer, checked against the one real archive we could decode.
//
// A wrong bit here produces a file the game silently declines, which in a test
// that is about "does the game accept it" is the worst possible failure: it
// would look like an answer. So the packing is checked both ways, and against
// real numbers taken out of shaders_x64.rpf.
void test_rpf8_writer() {
    std::printf("rpf8 writer\n");

    // shaders_x64.rpf entry 3, read off disk: qword 0x17071B886, which the
    // game's own accessors decode to offset 368 and size 119,244,896.
    constexpr std::uint64_t real = 0x17071B886ull;
    check(rpf8::unpack_offset(real) == 368, "the offset of a real entry");
    check(rpf8::unpack_size(real) == 119244896, "the size of a real entry");
    check(rpf8::pack_location(368, 119244896) == real, "and packing them gives the bytes back");

    check(rpf8::align16(0) == 0 && rpf8::align16(1) == 16 && rpf8::align16(16) == 16 &&
              rpf8::align16(17) == 32,
          "sizes round up to the 16-byte unit everything is measured in");

    // A built archive has to decode with the same formulas the game uses.
    const char payload[] = "not a real asset, just something to point an entry at";
    unsigned char built[rpf8::size_for(sizeof(payload))]{};
    const std::size_t written = rpf8::build_single(built, payload, sizeof(payload), 0xDEADBEEF);

    check(written == rpf8::size_for(sizeof(payload)), "writes what it said it would");

    std::uint32_t magic = 0;
    std::memcpy(&magic, built, sizeof(magic));
    check(magic == rpf8::kMagic, "magic");

    std::uint32_t count = 0;
    std::memcpy(&count, built + 4, sizeof(count));
    check(count == 1, "one entry");

    std::uint16_t key = 0;
    std::memcpy(&key, built + 0x0C, sizeof(key));
    check(key == 0x00FF, "header key id is the no-encryption sentinel");

    const unsigned char* entry = built + rpf8::kHeaderSize;
    check(entry[0x05] == 0xFF, "the entry is not encrypted either");
    check((entry[0x07] & 1) == 0, "and its signature bit is clear");

    std::uint64_t packed = 0;
    std::memcpy(&packed, entry + 8, sizeof(packed));
    const std::uint64_t off = rpf8::unpack_offset(packed);
    const std::uint64_t sz = rpf8::unpack_size(packed);
    check(off == rpf8::data_offset(1), "the data starts on the first 16-byte boundary after");
    check(off % 16 == 0, "which is what makes the offset representable at all");
    check(off + sz == written, "and the entry covers the file to its end");
    check(std::memcmp(built + off, payload, sizeof(payload)) == 0, "the payload is where the"
                                                                  " entry says it is");

    std::uint64_t real_size = 0;
    std::memcpy(&real_size, entry + 0x10, sizeof(real_size));
    check(real_size == sizeof(payload), "the unpadded size is kept at +0x10");
    check(real_size <= sz, "which is never larger than the padded one");
}

// Several entries in one archive, which is what a folder of fixes needs.
//
// The single-entry case only ever exercises the first payload, and the first is
// the one whose alignment is guaranteed by the header. Everything that can go
// wrong with offsets goes wrong at the second and third.
void test_rpf8_multiple() {
    std::printf("rpf8 with several entries\n");

    const char a[] = "first";
    const char b[] = "the second one, which is longer than the first";
    const char c[] = "third";
    const rpf8::Item items[] = {
        {a, sizeof(a), 0x11111111},
        {b, sizeof(b), 0x22222222},
        {c, sizeof(c), 0x33333333},
    };
    constexpr std::size_t count = sizeof(items) / sizeof(items[0]);

    std::vector<unsigned char> built(rpf8::size_for_all(items, count));
    const std::size_t written = rpf8::build(built.data(), items, count);
    check(written == built.size(), "writes what size_for_all promised");

    std::uint32_t entries = 0;
    std::memcpy(&entries, built.data() + 4, sizeof(entries));
    check(entries == count, "the header counts them");

    std::uint64_t end_of_previous = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const unsigned char* entry = built.data() + rpf8::kHeaderSize + rpf8::kEntrySize * i;

        std::uint32_t hash = 0;
        std::memcpy(&hash, entry, sizeof(hash));
        check(hash == items[i].name_hash, "each entry keeps its own name hash");

        std::uint64_t packed = 0;
        std::memcpy(&packed, entry + 8, sizeof(packed));
        const std::uint64_t off = rpf8::unpack_offset(packed);
        const std::uint64_t sz = rpf8::unpack_size(packed);

        check(off % 16 == 0, "every payload starts on a 16-byte boundary");
        check(off >= rpf8::data_offset(count), "and after the last entry, not inside one");
        check(off >= end_of_previous, "payloads do not overlap");
        check(off + sz <= written, "and none runs past the end");
        check(std::memcmp(built.data() + off, items[i].payload, items[i].size) == 0,
              "each payload is where its entry says");

        std::uint64_t real = 0;
        std::memcpy(&real, entry + 0x10, sizeof(real));
        check(real == items[i].size, "the unpadded size is the file's own");

        end_of_previous = off + sz;
    }
}

// A resource entry, which differs from an ordinary one in three places.
//
// Measured on 2026-08-31 against ui_startup_textures: byte 7 bit 0 set, byte 6
// carrying the file type, and the qword at +0x10 holding page flags instead of a
// size. A texture written with any of those wrong is a texture the game either
// refuses or reads as garbage, and neither failure names itself.
void test_rpf8_resource() {
    std::printf("rpf8 resource entry\n");

    const char pixels[] = "pretend this is a texture";
    constexpr std::uint64_t flags = 0x0017000200000300ull;  // from a real .ytd header

    const rpf8::Item items[] = {
        {pixels, sizeof(pixels), 0xAABBCCDD, 0x05, true, flags},
        {pixels, sizeof(pixels), 0x11223344, 0x0B, false, 0},
    };
    std::vector<unsigned char> built(rpf8::size_for_all(items, 2));
    rpf8::build(built.data(), items, 2);

    const unsigned char* resource = built.data() + rpf8::kHeaderSize;
    const unsigned char* ordinary = resource + rpf8::kEntrySize;

    check(resource[0x06] == 0x05, "a texture is filed under its own type id");
    check((resource[0x07] & 1) == 1, "and its resource bit is set");
    check(ordinary[0x06] == 0x0B, "a widget under its");
    check((ordinary[0x07] & 1) == 0, "with the bit clear");

    std::uint64_t tail = 0;
    std::memcpy(&tail, resource + 0x10, sizeof(tail));
    check(tail == flags, "a resource carries page flags at +0x10");

    std::memcpy(&tail, ordinary + 0x10, sizeof(tail));
    check(tail == sizeof(pixels), "an ordinary file carries its size there instead");

    // The offset and size fields must not care which kind it is.
    std::uint64_t packed = 0;
    std::memcpy(&packed, resource + 0x08, sizeof(packed));
    check(rpf8::unpack_size(packed) >= sizeof(pixels), "the payload still fits");
    check(rpf8::unpack_offset(packed) % 16 == 0, "and still starts aligned");
}

// Names that are already hashes.
//
// The two failure modes are asymmetric, which is why this is checked rather than
// eyeballed: a name wrongly hashed is loud -- the asset is in no store and the
// log says so -- while a name wrongly accepted as a hash points a store slot at
// something real and wrong, and nothing announces that.
void test_hash_names() {
    std::printf("names that are already hashes\n");

    std::uint32_t value = 0;
    check(provider::parse_hash_name("0xA5804433", &value) && value == 0xA5804433,
          "a hashed name is taken as its own value");
    value = 0;
    check(provider::parse_hash_name("0xa5804433", &value) && value == 0xA5804433,
          "in either case");
    value = 0;
    check(provider::parse_hash_name("0X0000000F", &value) && value == 0x0000000F,
          "leading zeroes and an upper-case prefix");

    check(!provider::parse_hash_name("core/countdown_timer", &value), "an ordinary name is not");
    check(!provider::parse_hash_name("0xA580443", &value), "seven digits is not eight");
    check(!provider::parse_hash_name("0xA58044333", &value), "and nor is nine");
    check(!provider::parse_hash_name("0xA580443G", &value), "a non-hex digit is refused");
    check(!provider::parse_hash_name("0x", &value), "and so is nothing at all");
    check(!provider::parse_hash_name("", &value), "an empty name does not fault");
    check(!provider::parse_hash_name(nullptr, &value), "and neither does none");

    // The one that would be silent: a file called 0xDEADBEEF_backup.ytd is a
    // person's note to themselves, not a hash.
    check(!provider::parse_hash_name("0xDEADBEEF_backup", &value),
          "a hash with something appended is a name, not a hash");
}

}  // namespace

int main() {
    test_pattern_parsing();
    test_scanning();
    test_unreadable_pages();
    test_rip_relative();
    test_module_introspection();
    test_framing();
    test_frame_limit_schedule();
    test_single_instance();
    test_counting_stub();
    test_rpf8_writer();
    test_rpf8_multiple();
    test_rpf8_resource();
    test_hash_names();
    test_logger_fallback();
    test_hunt();
    test_image_dump();

    std::printf("\n%s\n", g_failures == 0 ? "all checks passed" : "THERE WERE FAILURES");
    return g_failures == 0 ? 0 : 1;
}
