// Optional Aurie companion. Captures local exception stacks without handling
// the exceptions or changing the multiplayer DLL.
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include "Aurie/shared.hpp"

namespace {
HANDLE logFile = INVALID_HANDLE_VALUE;
PVOID captureHandler = nullptr;
volatile LONG recording = 0;
volatile LONG executeCount = 0;
volatile LONG otherCount = 0;

void writeLine(const char* line) {
    DWORD written = 0;
    WriteFile(logFile, line, static_cast<DWORD>(std::strlen(line)), &written, nullptr);
}

bool advanceFrame(CONTEXT& context, ULONG_PTR low, ULONG_PTR high) {
    if (context.Rsp < low || context.Rsp > high - sizeof(DWORD64)) return false;
    const auto previousStack = context.Rsp;
    DWORD64 imageBase = 0;
    const auto entry = context.Rip ? RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr) : nullptr;
    if (entry) {
        void* handlerData = nullptr;
        DWORD64 establisherFrame = 0;
        // An exception may have interrupted a corrupted native frame.
        __try {
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, context.Rip, entry, &context,
                &handlerData, &establisherFrame, nullptr);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    } else {
        // An invalid indirect call has no unwind metadata. The return address
        // is still on the faulting thread's stack on x64.
        SIZE_T read = 0;
        DWORD64 returnAddress = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(context.Rsp),
                &returnAddress, sizeof(returnAddress), &read) || read != sizeof(returnAddress)) return false;
        context.Rip = returnAddress;
        context.Rsp += sizeof(returnAddress);
    }
    return context.Rip != 0 && context.Rsp > previousStack && context.Rsp <= high;
}

LONG CALLBACK recordAccessViolation(EXCEPTION_POINTERS* info) {
    if (!info || !info->ExceptionRecord || !info->ContextRecord ||
        info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION ||
        info->ExceptionRecord->NumberParameters < 2 || logFile == INVALID_HANDLE_VALUE)
        return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedCompareExchange(&recording, 1, 0) != 0) return EXCEPTION_CONTINUE_SEARCH;

    const auto operation = info->ExceptionRecord->ExceptionInformation[0];
    volatile LONG* count = operation == 8 ? &executeCount : &otherCount;
    if (InterlockedIncrement(count) <= (operation == 8 ? 4 : 8)) {
        SYSTEMTIME time{};
        GetLocalTime(&time);
        char line[512]{};
        _snprintf_s(line, sizeof(line), _TRUNCATE,
            "%04u-%02u-%02u %02u:%02u:%02u.%03u thread=%lu code=0xc0000005 operation=%llu target=0x%llx\r\n",
            static_cast<unsigned>(time.wYear), static_cast<unsigned>(time.wMonth),
            static_cast<unsigned>(time.wDay), static_cast<unsigned>(time.wHour),
            static_cast<unsigned>(time.wMinute), static_cast<unsigned>(time.wSecond),
            static_cast<unsigned>(time.wMilliseconds), GetCurrentThreadId(),
            static_cast<unsigned long long>(operation),
            static_cast<unsigned long long>(info->ExceptionRecord->ExceptionInformation[1]));
        writeLine(line);
        CONTEXT context = *info->ContextRecord;
        ULONG_PTR stackLow = 0, stackHigh = 0;
        GetCurrentThreadStackLimits(&stackLow, &stackHigh);
        // A null indirect call sets RIP to zero but still leaves its caller
        // on the stack. Record the fault and attempt that first unwind.
        for (unsigned frame = 0; frame < 24; ++frame) {
            HMODULE module = nullptr;
            char path[MAX_PATH]{};
            const auto address = reinterpret_cast<const char*>(context.Rip);
            if (address && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, address, &module))
                GetModuleFileNameA(module, path, MAX_PATH);
            const char* name = std::strrchr(path, '\\');
            name = name ? name + 1 : path;
            if (*name) {
                _snprintf_s(line, sizeof(line), _TRUNCATE, "  %02u %s+0x%llx\r\n", frame, name,
                    static_cast<unsigned long long>(context.Rip - reinterpret_cast<ULONG_PTR>(module)));
            } else {
                _snprintf_s(line, sizeof(line), _TRUNCATE, "  %02u unknown@0x%llx\r\n", frame,
                    static_cast<unsigned long long>(context.Rip));
            }
            writeLine(line);
            if (!advanceFrame(context, stackLow, stackHigh)) break;
        }
        FlushFileBuffers(logFile);
    }
    InterlockedExchange(&recording, 0);
    return EXCEPTION_CONTINUE_SEARCH;
}
}

EXPORTED Aurie::AurieStatus ModuleInitialize(Aurie::AurieModule*, const std::filesystem::path&) {
    wchar_t exe[32768]{};
    const auto length = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    if (!length || length >= std::size(exe)) return Aurie::AURIE_EXTERNAL_ERROR;
    const auto logs = std::filesystem::path(exe).parent_path() / L"Logs";
    CreateDirectoryW(logs.c_str(), nullptr);
    const auto path = logs / (L"Coop-crash-capture-" + std::to_wstring(GetCurrentProcessId()) + L".log");
    logFile = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (logFile == INVALID_HANDLE_VALUE) return Aurie::AURIE_EXTERNAL_ERROR;
    captureHandler = AddVectoredExceptionHandler(1, recordAccessViolation);
    if (!captureHandler) {
        CloseHandle(logFile);
        logFile = INVALID_HANDLE_VALUE;
        return Aurie::AURIE_EXTERNAL_ERROR;
    }
    writeLine("HoloCure Co-op crash capture active (v2). First-chance access violations follow if detected.\r\n");
    return Aurie::AURIE_SUCCESS;
}

EXPORTED Aurie::AurieStatus ModuleUnload(Aurie::AurieModule*, const std::filesystem::path&) {
    if (captureHandler) RemoveVectoredExceptionHandler(captureHandler);
    if (logFile != INVALID_HANDLE_VALUE) CloseHandle(logFile);
    captureHandler = nullptr;
    logFile = INVALID_HANDLE_VALUE;
    return Aurie::AURIE_SUCCESS;
}
