// Test-only Aurie priority module. Not part of the normal multiplayer build.
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <ShlObj.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <cstdio>
#include "Aurie/shared.hpp"

namespace {
std::wstring localAppData, roamingAppData;
std::wstring crashLog;
volatile LONG recordingException = 0;
using FolderPath = HRESULT(WINAPI*)(HWND, int, HANDLE, DWORD, LPWSTR);
using KnownFolder = HRESULT(WINAPI*)(REFKNOWNFOLDERID, DWORD, HANDLE, PWSTR*);
FolderPath originalFolderPath = nullptr;
KnownFolder originalKnownFolder = nullptr;

// Diagnostic only: first-chance events may be handled later by the game.
LONG CALLBACK recordException(EXCEPTION_POINTERS* exception) {
    if (!exception || !exception->ExceptionRecord || crashLog.empty() ||
        exception->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION ||
        InterlockedCompareExchange(&recordingException, 1, 0)) return EXCEPTION_CONTINUE_SEARCH;
    const HANDLE file = CreateFileW(crashLog.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        char line[1024]{};
        auto write = [&](int count) {
            if (count > 0) { DWORD written = 0; WriteFile(file, line, static_cast<DWORD>(count), &written, nullptr); }
        };
        write(_snprintf_s(line, sizeof(line), _TRUNCATE,
            "first_chance pid=%lu thread=%lu code=%08lx address=%p access=%llu target=%llx\n",
            GetCurrentProcessId(), GetCurrentThreadId(), exception->ExceptionRecord->ExceptionCode,
            exception->ExceptionRecord->ExceptionAddress,
            static_cast<unsigned long long>(exception->ExceptionRecord->ExceptionInformation[0]),
            static_cast<unsigned long long>(exception->ExceptionRecord->ExceptionInformation[1])));
        void* frames[32]{};
        const auto count = CaptureStackBackTrace(0, 32, frames, nullptr);
        for (USHORT i = 0; i < count; ++i) {
            HMODULE module = nullptr;
            wchar_t modulePath[32768]{};
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(frames[i]), &module)) GetModuleFileNameW(module, modulePath, 32768);
            const wchar_t* name = wcsrchr(modulePath, L'\\');
            name = name ? name + 1 : modulePath;
            write(_snprintf_s(line, sizeof(line), _TRUNCATE, "  %p %ls+0x%llx\n", frames[i], name,
                static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(frames[i]) - reinterpret_cast<UINT_PTR>(module))));
        }
        FlushFileBuffers(file);
        CloseHandle(file);
    }
    InterlockedExchange(&recordingException, 0);
    return EXCEPTION_CONTINUE_SEARCH;
}

[[noreturn]] void fail() {
    // Returning a failed plugin status would let the unprotected game continue.
    TerminateProcess(GetCurrentProcess(), 94);
    __assume(false);
}

HRESULT WINAPI folderPath(HWND window, int folder, HANDLE token, DWORD flags, LPWSTR output) {
    const auto id = folder & 0xff;
    const std::wstring* destination = id == CSIDL_LOCAL_APPDATA ? &localAppData :
        id == CSIDL_APPDATA ? &roamingAppData : nullptr;
    if (!destination) return originalFolderPath(window, folder, token, flags, output);
    if (!output || destination->size() >= MAX_PATH) return E_INVALIDARG;
    wcscpy_s(output, MAX_PATH, destination->c_str());
    return S_OK;
}

HRESULT WINAPI knownFolder(REFKNOWNFOLDERID id, DWORD flags, HANDLE token, PWSTR* output) {
    const std::wstring* destination = IsEqualGUID(id, FOLDERID_LocalAppData) ? &localAppData :
        IsEqualGUID(id, FOLDERID_RoamingAppData) ? &roamingAppData : nullptr;
    if (!destination) return originalKnownFolder(id, flags, token, output);
    if (!output) return E_INVALIDARG;
    const auto bytes = (destination->size() + 1) * sizeof(wchar_t);
    *output = static_cast<PWSTR>(CoTaskMemAlloc(bytes));
    if (!*output) return E_OUTOFMEMORY;
    memcpy(*output, destination->c_str(), bytes);
    return S_OK;
}

std::wstring environment(const wchar_t* name) {
    wchar_t value[32768]{};
    const DWORD length = GetEnvironmentVariableW(name, value, 32768);
    if (!length || length >= 32768) fail();
    return {value, length};
}
}

EXPORTED Aurie::AurieStatus ModuleEntrypoint(Aurie::AurieModule* module, const std::filesystem::path&) {
    namespace fs = std::filesystem;
    try {
        wchar_t executable[32768]{};
        const auto size = GetModuleFileNameW(nullptr, executable, 32768);
        if (!size || size >= 32768) fail();
        const fs::path root = fs::canonical(environment(L"COOP_TEST_ROOT"));
        if (fs::canonical(fs::path(executable).parent_path()) != root) fail();
        std::ifstream marker(root / ".coop-test-instance");
        std::string markerValue;
        std::getline(marker, markerValue);
        if (markerValue != "HoloCureCoop-Test-v1") fail();
        crashLog = (root / "native-first-chance.log").wstring();
        if (!AddVectoredExceptionHandler(0, recordException)) fail();

        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) fail();
        const bool restricted = IsTokenRestricted(token) != FALSE;
        CloseHandle(token);
        if (!restricted) fail();

        // Resolve only the private DLL. The real Steam implementation is never loaded here.
        const fs::path steamPath = root / "steam_api64.dll";
        HMODULE steam = LoadLibraryExW(steamPath.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!steam) fail();
        using Version = unsigned int(*)();
        const auto version = reinterpret_cast<Version>(GetProcAddress(steam, "HoloCureCoopOfflineStubVersion"));
        if (!version || version() != 1) fail();

        localAppData = (root / "profile/AppData/Local").wstring();
        roamingAppData = (root / "profile/AppData/Roaming").wstring();
        const auto temp = (root / "profile/Temp").wstring();
        if (!fs::is_directory(localAppData) || !fs::is_directory(roamingAppData) || !fs::is_directory(temp)) fail();
        if (!SetEnvironmentVariableW(L"LOCALAPPDATA", localAppData.c_str()) ||
            !SetEnvironmentVariableW(L"APPDATA", roamingAppData.c_str()) ||
            !SetEnvironmentVariableW(L"USERPROFILE", (root / "profile").c_str()) ||
            !SetEnvironmentVariableW(L"TEMP", temp.c_str()) ||
            !SetEnvironmentVariableW(L"TMP", temp.c_str())) fail();

        const auto shell = LoadLibraryExW(L"shell32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!shell) fail();
        if (!Aurie::AurieSuccess(Aurie::MmCreateHook(module, "coop-test-folder-path",
            reinterpret_cast<void*>(GetProcAddress(shell, "SHGetFolderPathW")),
            reinterpret_cast<void*>(folderPath), reinterpret_cast<void**>(&originalFolderPath)))) fail();
        if (!Aurie::AurieSuccess(Aurie::MmCreateHook(module, "coop-test-known-folder",
            reinterpret_cast<void*>(GetProcAddress(shell, "SHGetKnownFolderPath")),
            reinterpret_cast<void*>(knownFolder), reinterpret_cast<void**>(&originalKnownFolder)))) fail();
        if (!originalFolderPath || !originalKnownFolder) fail();

        wchar_t actual[MAX_PATH]{};
        PWSTR known = nullptr;
        if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, actual)) || actual != localAppData) fail();
        if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &known)) || !known) fail();
        const bool matches = known == roamingAppData;
        CoTaskMemFree(known);
        if (!matches) fail();
        // Never accept a marker left by a previous boot as current readiness.
        const auto ready = root / "guard-ready.json";
        const HANDLE file = CreateFileW(ready.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) fail();
        const std::string data = "{\"pid\":" + std::to_string(GetCurrentProcessId()) +
            ",\"restricted\":true,\"offline_stub\":1,\"native_folders_checked\":true}\n";
        DWORD written = 0;
        const bool saved = WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) && written == data.size();
        CloseHandle(file);
        if (!saved) fail();
        return Aurie::AURIE_SUCCESS;
    } catch (...) { fail(); }
}

EXPORTED Aurie::AurieStatus ModulePreinitialize(Aurie::AurieModule*, const std::filesystem::path&) {
    return Aurie::AURIE_SUCCESS;
}
