#include "instance.h"

#include <psapi.h>

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "log.h"

namespace instance {
namespace {

// Per process, not per session.
//
// `Local\` is already per logon session rather than machine-wide, which is not
// narrow enough: two copies of the game running at once are two legitimate
// processes and each is entitled to one plugin. The process id makes the claim
// mean what it says.
std::wstring claim_name() {
    wchar_t name[96]{};
    std::swprintf(name, sizeof(name) / sizeof(name[0]), L"Local\\RDR2.FusionFix.instance.%lu",
                  GetCurrentProcessId());
    return name;
}

std::wstring file_name_of(HMODULE module) {
    wchar_t path[MAX_PATH]{};
    if (GetModuleFileNameW(module, path, MAX_PATH) == 0) {
        return {};
    }
    return std::filesystem::path(path).filename().wstring();
}

std::wstring path_of(HMODULE module) {
    wchar_t path[MAX_PATH]{};
    if (GetModuleFileNameW(module, path, MAX_PATH) == 0) {
        return {};
    }
    return path;
}

bool g_reported = false;

}  // namespace

bool claim() {
    const std::wstring name = claim_name();

    // Held for the life of the process on purpose, so the handle is never
    // closed and the claim never lapses.
    const HANDLE mutex = CreateMutexW(nullptr, TRUE, name.c_str());
    if (mutex == nullptr) {
        return true;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return false;
    }
    return true;
}

void report_duplicates(HMODULE self) {
    if (g_reported) {
        return;
    }

    const std::wstring ours = file_name_of(self);
    if (ours.empty()) {
        return;
    }

    HMODULE handles[1024]{};
    DWORD needed = 0;
    if (EnumProcessModules(GetCurrentProcess(), handles, sizeof(handles), &needed) == 0) {
        return;
    }

    std::vector<std::wstring> copies;
    const std::size_t count = needed / sizeof(HMODULE);
    for (std::size_t i = 0; i < count && i < 1024; ++i) {
        if (_wcsicmp(file_name_of(handles[i]).c_str(), ours.c_str()) == 0) {
            if (std::wstring full = path_of(handles[i]); !full.empty()) {
                copies.push_back(std::move(full));
            }
        }
    }

    if (copies.size() < 2) {
        return;
    }
    g_reported = true;

    logger::info("");
    logger::info("WARNING: {} copies of this plugin are loaded in this process:", copies.size());
    for (const std::wstring& copy : copies) {
        logger::info("  {}", std::filesystem::path(copy).string());
    }
    logger::info("Only the first one is doing anything -- the others stood down before hooking");
    logger::info("anything, so nothing is fighting over the camera. Delete the copies you did not");
    logger::info("mean to install: an ASI loader takes every .asi it finds in every folder it");
    logger::info("scans, which is the game folder and plugins\\ both.");
    logger::info("");
}

}  // namespace instance
