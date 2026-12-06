// Standalone host for the shared DSR relationship hooks.
#include "relationshipdiag.h"
#include "profile.h"
#include "log.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "allocate_near.h"
#include "standalone_startup.h"

#include <atomic>
#include <cwchar>
#include <string>

namespace {

uint8_t* game_image = nullptr;
uintptr_t startup_menu = 0;

bool supported_image(const uint8_t* image) {
    if (!image) return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < static_cast<LONG>(sizeof(*dos)) ||
        dos->e_lfanew > static_cast<LONG>(0x1000 - sizeof(IMAGE_NT_HEADERS64))) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image + dos->e_lfanew);
    return nt->Signature == IMAGE_NT_SIGNATURE && nt->FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 &&
           nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
           nt->FileHeader.TimeDateStamp == kBuild.timestamp &&
           nt->OptionalHeader.SizeOfImage == kBuild.image_size && nt->OptionalHeader.CheckSum == kBuild.checksum;
}

void* allocate_relay_page(uint8_t* site) {
    return allocate_near_image(game_image, kBuild.image_size, site);
}

BOOL CALLBACK find_game_window(HWND window, LPARAM parameter) {
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(window) || GetWindow(window, GW_OWNER)) return TRUE;
    *reinterpret_cast<HWND*>(parameter) = window;
    return FALSE;
}

HWND game_window() {
    HWND window = nullptr;
    EnumWindows(find_game_window, reinterpret_cast<LPARAM>(&window));
    return window;
}

const char* startup_rejection(const uint8_t* image) {
    return standalone::install_rejection(image, startup_menu);
}

DWORD WINAPI install_when_initialised(void*) {
    constexpr DWORD window_timeout_ms = 120000;
    constexpr DWORD settle_ms = 1500;
    constexpr DWORD logo_timeout_ms = 10000;
    const auto started = GetTickCount64();
    HWND window = nullptr;
    while (GetTickCount64() - started < window_timeout_ms && !(window = game_window())) Sleep(250);
    if (!window) {
        LOG_INFO("RelationshipFix: game window did not appear within 120 seconds; using stock behaviour");
        return 0;
    }
    LOG_INFO("RelationshipFix: game window visible; waiting 1500 ms before checking the stock startup state");
    Sleep(settle_ms);
    if (game_window() != window || !standalone::stock_logo_path(game_image)) {
        LOG_INFO("RelationshipFix: game window or stock startup logo path unavailable; offline decision cannot be verified");
        return 0;
    }
    const auto settled = GetTickCount64();
    while (GetTickCount64() - settled < logo_timeout_ms) {
        if (game_window() != window) {
            LOG_INFO("RelationshipFix: game window changed during startup; offline decision cannot be verified");
            return 0;
        }
        if ((startup_menu = standalone::active_logo_menu(game_image))) {
            LOG_INFO("RelationshipFix: stock startup logos active; preparing guarded hooks");
            relationship_diagnostics_install(game_image, allocate_relay_page, true, true, startup_rejection);
            return 0;
        }
        Sleep(100);
    }
    LOG_INFO("RelationshipFix: stock startup logos were not observed; offline decision may have passed; using stock behaviour");
    return 0;
}

} // namespace

// Invoke through the loader's normal API-triggered pass outside its DllMain.
extern "C" __declspec(dllexport) void InitializeASI() {
    static std::atomic_flag started = ATOMIC_FLAG_INIT;
    if (started.test_and_set(std::memory_order_relaxed)) return;

    wchar_t exe[MAX_PATH]{};
    const DWORD exe_length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!exe_length || exe_length == MAX_PATH) return;
    const wchar_t* name = std::wcsrchr(exe, L'\\');
    if (_wcsicmp(name ? name + 1 : exe, L"DarkSoulsRemastered.exe") != 0) return;

    HMODULE self = nullptr;
    const auto entry = reinterpret_cast<LPCWSTR>(&InitializeASI);
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            entry, &self)) return;
    wchar_t module[MAX_PATH]{};
    const DWORD module_length = GetModuleFileNameW(self, module, MAX_PATH);
    if (!module_length || module_length == MAX_PATH) return;
    const wchar_t* slash = std::wcsrchr(module, L'\\');
    if (!slash) return;

    log_init(module, L"DSR-RelationshipFix.log");
    game_image = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    if (!supported_image(game_image)) {
        LOG_INFO("RelationshipFix: unsupported Remastered executable; using stock behaviour");
        return;
    }
    const std::wstring ini = std::wstring(module, static_cast<size_t>(slash - module + 1)) + L"DSR-RelationshipFix.ini";
    if (GetPrivateProfileIntW(L"RelationshipFix", L"Enabled", 0, ini.c_str()) != 1) {
        LOG_INFO("RelationshipFix: disabled by configuration");
        return;
    }
    // Installed gateways retain pointers into the plugin for the process lifetime.
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, entry, &self)) {
        LOG_INFO("RelationshipFix: could not pin the standalone module; using stock behaviour");
        return;
    }
    // Return to WinMM immediately. Waiting here can block the game from
    // creating the window that authorises installation.
    const HANDLE worker = CreateThread(nullptr, 0, install_when_initialised, nullptr, 0, nullptr);
    if (!worker) {
        LOG_INFO("RelationshipFix: could not start the one-shot installer; using stock behaviour");
        return;
    }
    CloseHandle(worker);
}
