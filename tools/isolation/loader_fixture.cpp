// Harmless loader fixture: exercise the native redirection before any real game.
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <ShlObj.h>
#include <filesystem>
#include <fstream>
#include <string>

int wmain() {
    wchar_t rootText[32768]{};
    if (!GetEnvironmentVariableW(L"COOP_TEST_ROOT", rootText, 32768)) return 70;
    const std::filesystem::path root(rootText);
    const auto local = (root / "profile/AppData/Local").wstring();
    const auto roaming = (root / "profile/AppData/Roaming").wstring();
    wchar_t path[MAX_PATH]{};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, path)) || path != local) return 71;
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, path)) || path != roaming) return 72;
    PWSTR known = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &known)) || !known) return 73;
    const bool correct = known == local;
    CoTaskMemFree(known);
    if (!correct || !std::filesystem::exists(root / "guard-ready.json")) return 74;
    // The extension must link to the private offline stub, even when dynamically loaded.
    const auto extension = LoadLibraryExW((root / "Steamworks_x64.dll").c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!extension) return 75;
    const auto steam = GetModuleHandleW(L"steam_api64.dll");
    if (!steam) return 76;
    using Version = unsigned int(*)();
    const auto version = reinterpret_cast<Version>(GetProcAddress(steam, "HoloCureCoopOfflineStubVersion"));
    if (!version || version() != 1) return 76;
    wchar_t modulePath[32768]{};
    const auto length = GetModuleFileNameW(steam, modulePath, 32768);
    if (!length || length >= 32768 ||
        std::filesystem::canonical(modulePath) != std::filesystem::canonical(root / "steam_api64.dll")) return 78;
    std::ofstream result(root / "fixture-result.json", std::ios::out | std::ios::trunc);
    result << "{\"native_folders_match\":true,\"guard_precedes_main\":true,\"steam_extension_loads_offline\":true,\"steam_stub_path_and_version_checked\":true}\n";
    result.close();
    if (!result) return 77;
    return 0;
}
