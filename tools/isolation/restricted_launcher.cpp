// Test-only Windows launcher. Game mode is limited to the two private test copies.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <aclapi.h>
#include <algorithm>
#include <sddl.h>
#include <objbase.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <cctype>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "dbghelp.lib")

namespace fs = std::filesystem;

struct Handle {
    HANDLE h = nullptr;
    Handle() = default;
    explicit Handle(HANDLE value) : h(value) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : h(other.h) { other.h = nullptr; }
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) { reset(); h = other.h; other.h = nullptr; }
        return *this;
    }
    ~Handle() { reset(); }
    void reset() { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); h = nullptr; }
};

static void require(bool ok, const char* operation) {
    if (!ok) throw std::runtime_error(std::string(operation) + " (Windows error " + std::to_string(GetLastError()) + ")");
}

static std::wstring executable() {
    std::vector<wchar_t> result(32768);
    DWORD n = GetModuleFileNameW(nullptr, result.data(), static_cast<DWORD>(result.size()));
    require(n && n < result.size(), "GetModuleFileNameW");
    return {result.data(), n};
}

// Windows command-line quoting, including trailing backslashes before closing quote.
static std::wstring quote(const std::wstring& input) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : input) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(c == L'\"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L"\"";
}

static void writeFile(const fs::path& path, const std::string& value) {
    Handle file(CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    require(file.h != INVALID_HANDLE_VALUE, "create fixture file");
    DWORD written = 0;
    require(WriteFile(file.h, value.data(), static_cast<DWORD>(value.size()), &written, nullptr) && written == value.size(), "write fixture file");
}

static std::string readFile(const fs::path& path) {
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    require(file.h != INVALID_HANDLE_VALUE, "read fixture file");
    char buffer[4096];
    DWORD n = 0;
    require(ReadFile(file.h, buffer, sizeof(buffer), &n, nullptr), "read fixture bytes");
    return {buffer, n};
}

static bool readinessHasPid(std::string text, DWORD pid) {
    text.erase(std::remove_if(text.begin(), text.end(), [](unsigned char c) { return std::isspace(c) != 0; }), text.end());
    const std::string field = "\"pid\":" + std::to_string(pid);
    return text.find(field + ",") != std::string::npos || text.find(field + "}") != std::string::npos;
}

static std::wstring environmentValue(const wchar_t* name) {
    DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    require(n != 0, "missing required environment variable");
    std::wstring value(n, L'\0');
    DWORD copied = GetEnvironmentVariableW(name, value.data(), n);
    require(copied && copied < n, "read environment variable");
    value.resize(copied);
    return value;
}

static std::vector<wchar_t> privateEnvironment(const fs::path& allowed) {
    // Deliberately do not forward tokens, Steam variables, or developer shell state.
    std::wstring systemRoot = environmentValue(L"SystemRoot");
    std::map<std::wstring, std::wstring> values {
        {L"APPDATA", (allowed / L"profile" / L"AppData" / L"Roaming").wstring()},
        {L"COOP_TEST_ROOT", allowed.wstring()},
        {L"HOLOCURE_ISOLATION_PROBE", L"1"},
        {L"LOCALAPPDATA", (allowed / L"profile" / L"AppData" / L"Local").wstring()},
        {L"PATH", systemRoot + L"\\System32"},
        {L"SystemRoot", systemRoot},
        {L"TEMP", (allowed / L"profile" / L"Temp").wstring()},
        {L"TMP", (allowed / L"profile" / L"Temp").wstring()},
        {L"USERPROFILE", (allowed / L"profile").wstring()},
        {L"WINDIR", systemRoot},
    };
    std::vector<wchar_t> block;
    for (const auto& [key, value] : values) {
        std::wstring line = key + L"=" + value;
        block.insert(block.end(), line.begin(), line.end());
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

static Handle makeJob() {
    Handle job(CreateJobObjectW(nullptr, nullptr));
    require(job.h != nullptr, "CreateJobObjectW");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    require(SetInformationJobObject(job.h, JobObjectExtendedLimitInformation, &limit, sizeof(limit)), "set job kill-on-close");
    return job;
}

struct Child {
    Handle process;
    DWORD pid = 0;
};

static Child spawn(const std::vector<std::wstring>& arguments, HANDLE token, HANDLE job,
                   const fs::path& working, std::vector<wchar_t>* environment,
                   const std::wstring& desktop = L"", const std::wstring& application = L"",
                   DWORD extraFlags = 0) {
    const std::wstring app = application.empty() ? executable() : application;
    std::wstring command = quote(app);
    for (const auto& arg : arguments) command += L" " + quote(arg);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_SHOWMINNOACTIVE;
    startup.lpDesktop = desktop.empty() ? nullptr : const_cast<LPWSTR>(desktop.c_str());
    PROCESS_INFORMATION info{};
    const DWORD flags = CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW | extraFlags;
    BOOL ok = token
        ? CreateProcessAsUserW(token, app.c_str(), command.data(), nullptr, nullptr, FALSE, flags,
                               environment ? environment->data() : nullptr, working.c_str(), &startup, &info)
        : CreateProcessW(app.c_str(), command.data(), nullptr, nullptr, FALSE, flags,
                          environment ? environment->data() : nullptr, working.c_str(), &startup, &info);
    require(ok, "create owned child");
    Handle thread(info.hThread);
    Child child {Handle(info.hProcess), info.dwProcessId};
    if (job && !AssignProcessToJobObject(job, child.process.h)) {
        DWORD error = GetLastError();
        TerminateProcess(child.process.h, 99);
        WaitForSingleObject(child.process.h, 5000);
        SetLastError(error);
        require(false, "assign suspended child to job");
    }
    if (ResumeThread(thread.h) == static_cast<DWORD>(-1)) {
        DWORD error = GetLastError();
        TerminateProcess(child.process.h, 99);
        WaitForSingleObject(child.process.h, 5000);
        SetLastError(error);
        require(false, "resume owned child");
    }
    return child;
}

struct DebugModule {
    uintptr_t base = 0;
    DWORD size = 0;
    std::wstring path;
};

static std::string utf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    require(bytes > 0, "encode debug module path");
    std::string result(bytes, '\0');
    require(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), bytes, nullptr, nullptr) == bytes, "encode debug module path bytes");
    return result;
}

static DebugModule debugModule(HANDLE process, LPVOID base, HANDLE file) {
    DebugModule module;
    module.base = reinterpret_cast<uintptr_t>(base);
    if (file && file != INVALID_HANDLE_VALUE) {
        std::vector<wchar_t> path(32768);
        const DWORD length = GetFinalPathNameByHandleW(file, path.data(), static_cast<DWORD>(path.size()), FILE_NAME_NORMALIZED);
        if (length && length < path.size()) module.path.assign(path.data(), length);
    }
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 pe{};
    SIZE_T bytes = 0;
    if (ReadProcessMemory(process, base, &dos, sizeof(dos), &bytes) && bytes == sizeof(dos) &&
        dos.e_magic == IMAGE_DOS_SIGNATURE && dos.e_lfanew > 0 && dos.e_lfanew < 1024 * 1024 &&
        ReadProcessMemory(process, reinterpret_cast<LPCVOID>(module.base + dos.e_lfanew), &pe, sizeof(pe), &bytes) &&
        bytes == sizeof(pe) && pe.Signature == IMAGE_NT_SIGNATURE)
        module.size = pe.OptionalHeader.SizeOfImage;
    return module;
}

static void saveDebugCrash(const Child& child, const DEBUG_EVENT& event, const fs::path& root,
                           const std::map<uintptr_t, DebugModule>& modules) {
    const auto& exception = event.u.Exception;
    const uintptr_t address = reinterpret_cast<uintptr_t>(exception.ExceptionRecord.ExceptionAddress);
    std::ostringstream report;
    report << "pid=" << child.pid << "\nthread_id=" << event.dwThreadId << "\nfirst_chance=" << exception.dwFirstChance
           << "\nexception_code=0x" << std::hex << exception.ExceptionRecord.ExceptionCode
           << "\nexception_address=0x" << address << "\n";
    bool found = false;
    for (const auto& [base, module] : modules) {
        if (address >= base && address - base < module.size) {
            report << "module_path=" << (module.path.empty() ? "unknown" : utf8(module.path))
                   << "\nmodule_base=0x" << base << "\nmodule_offset=0x" << address - base
                   << "\nmodule_size=0x" << module.size << "\n";
            found = true;
            break;
        }
    }
    if (!found) report << "module_path=unknown\nmodule_base=unknown\nmodule_offset=unknown\n";
    for (DWORD i = 0; i < exception.ExceptionRecord.NumberParameters && i < EXCEPTION_MAXIMUM_PARAMETERS; ++i)
        report << "exception_parameter_" << std::dec << i << "=0x" << std::hex << exception.ExceptionRecord.ExceptionInformation[i] << "\n";

    Handle thread(OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, event.dwThreadId));
    CONTEXT context{};
    context.ContextFlags = CONTEXT_ALL;
    const BOOL haveContext = thread.h && GetThreadContext(thread.h, &context);
    if (haveContext) report << "rip=0x" << context.Rip << "\nrsp=0x" << context.Rsp << "\nrbp=0x" << context.Rbp << "\n";
    else report << "context_error=" << std::dec << GetLastError() << "\n";
    const std::wstring stem = L"debug-crash-" + std::to_wstring(child.pid) + L"-" + std::to_wstring(GetTickCount64());
    Handle dump(CreateFileW((root / (stem + L".dmp")).c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                            nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    BOOL dumped = FALSE;
    DWORD dumpError = GetLastError();
    if (dump.h != INVALID_HANDLE_VALUE) {
        EXCEPTION_RECORD record = exception.ExceptionRecord;
        EXCEPTION_POINTERS pointers {&record, &context};
        MINIDUMP_EXCEPTION_INFORMATION info {event.dwThreadId, &pointers, FALSE};
        dumped = MiniDumpWriteDump(child.process.h, child.pid, dump.h,
                                  static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo),
                                  haveContext ? &info : nullptr, nullptr, nullptr);
        dumpError = dumped ? ERROR_SUCCESS : GetLastError();
    }
    dump.reset();
    report << "dump_written=" << (dumped ? "true" : "false") << "\ndump_error=" << std::dec << dumpError << "\n";
    writeFile(root / (stem + L".txt"), report.str());
    std::cout << "SECOND-CHANCE EXCEPTION\n" << report.str() << std::flush;
    std::wcout << L"Debug evidence: " << root / stem << std::endl;
}

struct DebugResult { DWORD exitCode = STILL_ACTIVE; bool timedOut = false; unsigned crashes = 0; };

static DebugResult waitDebugChild(const Child& child, Handle& job, const fs::path& root, DWORD lifetimeMs) {
    // Only the thread that created the debuggee waits and continues its events.
    // No symbol initialization/downloads: module images and DbgHelp minidumps only.
    std::map<uintptr_t, DebugModule> modules;
    DebugResult result;
    bool initialBreakpoint = false;
    ULONGLONG until = GetTickCount64() + lifetimeMs;
    while (true) {
        if (GetTickCount64() >= until) {
            if (result.timedOut) require(false, "debug child did not terminate after owned-job cleanup");
            result.timedOut = true;
            job.reset();
            until = GetTickCount64() + 5000;
        }
        DEBUG_EVENT event{};
        if (!WaitForDebugEvent(&event, 100)) {
            const DWORD error = GetLastError();
            require(error == ERROR_SEM_TIMEOUT, "WaitForDebugEvent");
            continue;
        }
        require(event.dwProcessId == child.pid, "debug event belongs to exact owned child");
        DWORD continuation = DBG_CONTINUE;
        bool exited = false;
        switch (event.dwDebugEventCode) {
        case CREATE_PROCESS_DEBUG_EVENT: {
            Handle file(event.u.CreateProcessInfo.hFile);
            auto module = debugModule(child.process.h, event.u.CreateProcessInfo.lpBaseOfImage, file.h);
            modules[module.base] = std::move(module);
            break;
        }
        case LOAD_DLL_DEBUG_EVENT: {
            Handle file(event.u.LoadDll.hFile);
            auto module = debugModule(child.process.h, event.u.LoadDll.lpBaseOfDll, file.h);
            modules[module.base] = std::move(module);
            break;
        }
        case UNLOAD_DLL_DEBUG_EVENT:
            modules.erase(reinterpret_cast<uintptr_t>(event.u.UnloadDll.lpBaseOfDll));
            break;
        case EXCEPTION_DEBUG_EVENT:
            continuation = DBG_EXCEPTION_NOT_HANDLED;
            if (!initialBreakpoint && event.u.Exception.dwFirstChance && event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_BREAKPOINT) {
                initialBreakpoint = true;
                continuation = DBG_CONTINUE;
            } else if (!event.u.Exception.dwFirstChance) {
                ++result.crashes;
                // Preserve normal exception dispatch/termination after recording.
                try { saveDebugCrash(child, event, root, modules); }
                catch (const std::exception& error) { std::cerr << "Debug recording failed: " << error.what() << std::endl; }
            }
            break;
        case EXIT_PROCESS_DEBUG_EVENT:
            result.exitCode = event.u.ExitProcess.dwExitCode;
            exited = true;
            break;
        default:
            break;
        }
        require(ContinueDebugEvent(event.dwProcessId, event.dwThreadId, continuation), "ContinueDebugEvent");
        if (exited) return result;
    }
}

struct Restriction {
    PSID sid = nullptr;
    Handle token;
    std::wstring sidText;
    Restriction() {
        GUID guid{};
        require(SUCCEEDED(CoCreateGuid(&guid)), "generate restriction identity");
        DWORD words[4];
        memcpy(words, &guid, sizeof(words));
        SID_IDENTIFIER_AUTHORITY authority = SECURITY_NT_AUTHORITY;
        require(AllocateAndInitializeSid(&authority, 5, SECURITY_NT_NON_UNIQUE,
                                        words[0], words[1], words[2], words[3], 0, 0, 0, &sid), "allocate unique restricting SID");
        LPWSTR text = nullptr;
        require(ConvertSidToStringSidW(sid, &text), "format restricting SID");
        sidText = text;
        LocalFree(text);
        Handle source;
        require(OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT, &source.h), "open current primary token");
        // Existing restricted tokens intersect their restriction lists. Refuse rather
        // than accidentally testing an empty restriction or an unrelated policy.
        require(!IsTokenRestricted(source.h), "launcher must have an unrestricted primary token");
        BYTE everyone[SECURITY_MAX_SID_SIZE];
        DWORD everyoneBytes = sizeof(everyone);
        require(CreateWellKnownSid(WinWorldSid, nullptr, everyone, &everyoneBytes), "create Everyone restricting SID");
        BYTE users[SECURITY_MAX_SID_SIZE];
        DWORD usersBytes = sizeof(users);
        require(CreateWellKnownSid(WinBuiltinUsersSid, nullptr, users, &usersBytes), "create Users restricting SID");
        DWORD sourceGroupBytes = 0;
        GetTokenInformation(source.h, TokenGroups, nullptr, 0, &sourceGroupBytes);
        std::vector<BYTE> sourceGroupStorage(sourceGroupBytes);
        require(GetTokenInformation(source.h, TokenGroups, sourceGroupStorage.data(), sourceGroupBytes, &sourceGroupBytes), "read exact source logon SID");
        const auto sourceGroups = reinterpret_cast<TOKEN_GROUPS*>(sourceGroupStorage.data());
        PSID logonSid = nullptr;
        for (DWORD i = 0; i < sourceGroups->GroupCount; ++i)
            if ((sourceGroups->Groups[i].Attributes & SE_GROUP_LOGON_ID) == SE_GROUP_LOGON_ID)
                logonSid = sourceGroups->Groups[i].Sid;
        require(logonSid != nullptr, "source token contains a logon SID");
        // Compatibility experiment: access is also possible where Everyone or this
        // exact logon SID has write access. This is NOT a universal write boundary.
        SID_AND_ATTRIBUTES restrictions[] {{sid, 0}, {everyone, 0}, {logonSid, 0}, {users, 0}};
        // Full restriction is required: WRITE_RESTRICTED alone did not deny
        // FILE_DELETE_CHILD on the original save directory in the real probe.
        // Users allows Windows DLL read/execute; its write grants are not isolated.
        require(CreateRestrictedToken(source.h, DISABLE_MAX_PRIVILEGE,
                                      0, nullptr, 0, nullptr, 4, restrictions, &token.h), "CreateRestrictedToken");
        require(IsTokenRestricted(token.h), "verify token is restricted");
        DWORD bytes = 0;
        GetTokenInformation(token.h, TokenRestrictedSids, nullptr, 0, &bytes);
        require(bytes != 0, "query restricted SID storage");
        std::vector<BYTE> storage(bytes);
        require(GetTokenInformation(token.h, TokenRestrictedSids, storage.data(), bytes, &bytes), "read restricted SIDs");
        auto groups = reinterpret_cast<TOKEN_GROUPS*>(storage.data());
        bool foundUnique = false, foundEveryone = false, foundLogon = false, foundUsers = false;
        for (DWORD i = 0; i < groups->GroupCount; ++i) {
            foundUnique |= EqualSid(groups->Groups[i].Sid, sid) != FALSE;
            foundEveryone |= EqualSid(groups->Groups[i].Sid, everyone) != FALSE;
            foundLogon |= EqualSid(groups->Groups[i].Sid, logonSid) != FALSE;
            foundUsers |= EqualSid(groups->Groups[i].Sid, users) != FALSE;
        }
        require(groups->GroupCount == 4 && foundUnique && foundEveryone && foundLogon && foundUsers, "verify exact four restricting SIDs");
        DWORD daclBytes = 0;
        GetTokenInformation(token.h, TokenDefaultDacl, nullptr, 0, &daclBytes);
        std::vector<BYTE> daclStorage(daclBytes);
        require(GetTokenInformation(token.h, TokenDefaultDacl, daclStorage.data(), daclBytes, &daclBytes), "read child default object DACL");
        EXPLICIT_ACCESSW ace{};
        ace.grfAccessPermissions = GENERIC_ALL;
        ace.grfAccessMode = GRANT_ACCESS;
        ace.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ace.Trustee.ptstrName = static_cast<LPWSTR>(sid);
        PACL newAcl = nullptr;
        DWORD status = SetEntriesInAclW(1, &ace, reinterpret_cast<TOKEN_DEFAULT_DACL*>(daclStorage.data())->DefaultDacl, &newAcl);
        require(status == ERROR_SUCCESS, "extend default DACL for new child objects");
        TOKEN_DEFAULT_DACL dacl {newAcl};
        BOOL changed = SetTokenInformation(token.h, TokenDefaultDacl, &dacl, sizeof(dacl));
        DWORD error = GetLastError();
        LocalFree(newAcl);
        SetLastError(error);
        require(changed, "set child default object DACL");
    }
    Restriction(const Restriction&) = delete;
    ~Restriction() { if (sid) FreeSid(sid); }
};

struct PrivateDesktop {
    HWINSTA station = nullptr;
    HDESK desktop = nullptr;
    std::wstring path;
    explicit PrivateDesktop(const Restriction& restriction) {
        Handle token;
        require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.h), "query UI owner token");
        DWORD bytes = 0;
        GetTokenInformation(token.h, TokenUser, nullptr, 0, &bytes);
        std::vector<BYTE> storage(bytes);
        require(GetTokenInformation(token.h, TokenUser, storage.data(), bytes, &bytes), "query UI owner SID");
        LPWSTR user = nullptr;
        require(ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(storage.data())->User.Sid, &user), "format UI owner SID");
        std::wstring sddl = L"D:P(A;;GA;;;SY)(A;;GA;;;" + std::wstring(user) + L")(A;;GA;;;" + restriction.sidText + L")";
        LocalFree(user);
        PSECURITY_DESCRIPTOR sd = nullptr;
        require(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr), "create private UI security descriptor");
        SECURITY_ATTRIBUTES sa {sizeof(sa), sd, FALSE};
        std::wstring name = L"CoopIsolation-" + restriction.sidText;
        DWORD nameBytes = 0;
        GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, nullptr, 0, &nameBytes);
        std::vector<wchar_t> stationName(nameBytes / sizeof(wchar_t) + 1);
        require(GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, stationName.data(), nameBytes, &nameBytes), "get existing station name");
        // Create only a new owned desktop; never modify the current station ACL.
        desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, &sa);
        DWORD error = GetLastError();
        LocalFree(sd);
        SetLastError(error);
        require(desktop != nullptr, "create owned private desktop");
        path = std::wstring(stationName.data()) + L"\\" + name;
    }
    PrivateDesktop(const PrivateDesktop&) = delete;
    ~PrivateDesktop() { if (desktop) CloseDesktop(desktop); if (station) CloseWindowStation(station); }
};

static void grantFixture(const fs::path& allowed, PSID sid) {
    PACL oldAcl = nullptr, newAcl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    DWORD status = GetNamedSecurityInfoW(allowed.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                         nullptr, nullptr, &oldAcl, nullptr, &descriptor);
    require(status == ERROR_SUCCESS, "read newly created fixture ACL");
    EXPLICIT_ACCESSW ace{};
    ace.grfAccessPermissions = FILE_ALL_ACCESS;
    ace.grfAccessMode = GRANT_ACCESS;
    ace.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    ace.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ace.Trustee.TrusteeType = TRUSTEE_IS_UNKNOWN;
    ace.Trustee.ptstrName = static_cast<LPWSTR>(sid);
    status = SetEntriesInAclW(1, &ace, oldAcl, &newAcl);
    if (status == ERROR_SUCCESS)
        status = SetNamedSecurityInfoW(const_cast<LPWSTR>(allowed.c_str()), SE_FILE_OBJECT,
                                       DACL_SECURITY_INFORMATION, nullptr, nullptr, newAcl, nullptr);
    if (newAcl) LocalFree(newAcl);
    if (descriptor) LocalFree(descriptor);
    SetLastError(status);
    require(status == ERROR_SUCCESS, "grant restricting SID only on new allowed fixture");
}

static void deniedOpen(const fs::path& file, DWORD access, DWORD creation) {
    Handle result(CreateFileW(file.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, creation, FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD error = GetLastError();
    require(result.h == INVALID_HANDLE_VALUE && error == ERROR_ACCESS_DENIED, "outside-fixture open must be access denied");
}

static int probe(const fs::path& allowed, const fs::path& denied) {
    try {
        Handle token;
        require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.h) && IsTokenRestricted(token.h), "child restriction active");
        require(environmentValue(L"LOCALAPPDATA") == (allowed / L"profile" / L"AppData" / L"Local").wstring(), "private LOCALAPPDATA");
        require(environmentValue(L"TEMP") == (allowed / L"profile" / L"Temp").wstring(), "private TEMP");
        require(GetEnvironmentVariableW(L"SteamAppId", nullptr, 0) == 0, "SteamAppId not inherited");
        require(readFile(denied / L"sentinel.txt") == "unchanged", "outside-fixture read still permitted");
        writeFile(allowed / L"created.txt", "allowed");
        writeFile(allowed / L"existing.txt", "modified");
        require(CreateDirectoryW((allowed / L"nested").c_str(), nullptr), "allowed directory create");
        writeFile(allowed / L"nested" / L"inherited.txt", "inherited ACL");
        require(MoveFileW((allowed / L"created.txt").c_str(), (allowed / L"renamed.txt").c_str()), "allowed rename");
        writeFile(allowed / L"delete.txt", "delete");
        require(DeleteFileW((allowed / L"delete.txt").c_str()), "allowed delete");

        deniedOpen(denied / L"new.txt", GENERIC_WRITE, CREATE_NEW);
        deniedOpen(denied / L"sentinel.txt", GENERIC_WRITE, OPEN_EXISTING);
        deniedOpen(denied / L"sentinel.txt", FILE_APPEND_DATA, OPEN_EXISTING);
        deniedOpen(denied / L"sentinel.txt", DELETE, OPEN_EXISTING);
        deniedOpen(denied / L"sentinel.txt", WRITE_DAC, OPEN_EXISTING);
        deniedOpen(denied / L"sentinel.txt", WRITE_OWNER, OPEN_EXISTING);
        require(!DeleteFileW((denied / L"sentinel.txt").c_str()) && GetLastError() == ERROR_ACCESS_DENIED, "outside delete denied");
        require(!MoveFileW((denied / L"sentinel.txt").c_str(), (denied / L"moved.txt").c_str()) && GetLastError() == ERROR_ACCESS_DENIED, "outside rename denied");
        require(!CreateDirectoryW((denied / L"newdir").c_str(), nullptr) && GetLastError() == ERROR_ACCESS_DENIED, "outside directory create denied");
        require(!SetFileAttributesW((denied / L"sentinel.txt").c_str(), FILE_ATTRIBUTE_HIDDEN) && GetLastError() == ERROR_ACCESS_DENIED, "outside metadata write denied");
        writeFile(allowed / L"probe-result.txt", "PASS: allowed create/modify/rename/delete/inheritance; denied create/write/append/delete/rename/mkdir/metadata/WRITE_DAC/WRITE_OWNER; private environment; outside read\n");
        return 0;
    } catch (const std::exception& error) {
        try { writeFile(allowed / L"probe-result.txt", std::string("FAIL: ") + error.what() + "\n"); } catch (...) {}
        return 1;
    }
}

static void waitMarker(const fs::path& path, HANDLE process) {
    const ULONGLONG until = GetTickCount64() + 10000;
    while (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        require(WaitForSingleObject(process, 0) == WAIT_TIMEOUT, "child exited before ready marker");
        require(GetTickCount64() < until, "timed out waiting for owned child readiness");
        Sleep(20);
    }
}

static int protectedProbe(const fs::path& allowed, const fs::path& list) {
    try {
        Handle token;
        require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.h) && IsTokenRestricted(token.h), "protected probe restricted token");
        std::string text = readFile(list);
        if (text.compare(0, 3, "\xef\xbb\xbf") == 0) text.erase(0, 3);
        std::istringstream lines(text);
        std::string line;
        unsigned entries = 0, checks = 0;
        while (std::getline(lines, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            require(line.size() > 3 && line[1] == '|' && (line[0] == 'D' || line[0] == 'F'), "protected path list format");
            int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line.data() + 2, static_cast<int>(line.size() - 2), nullptr, 0);
            require(count > 0, "protected path UTF-8");
            std::wstring wide(count, L'\0');
            require(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line.data() + 2, static_cast<int>(line.size() - 2), wide.data(), count) == count, "decode protected path");
            fs::path path(wide);
            require(path.is_absolute(), "protected path must be absolute");
            DWORD attributes = GetFileAttributesW(path.c_str());
            const bool directory = line[0] == 'D';
            if (attributes == INVALID_FILE_ATTRIBUTES)
                require(GetLastError() == ERROR_ACCESS_DENIED, "protected path metadata must exist or be access denied");
            else require(((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory, "protected path type matches");
            const std::vector<DWORD> rights = directory
                ? std::vector<DWORD>{FILE_ADD_FILE, FILE_ADD_SUBDIRECTORY, FILE_DELETE_CHILD, DELETE, WRITE_DAC, WRITE_OWNER, FILE_WRITE_ATTRIBUTES}
                : std::vector<DWORD>{GENERIC_WRITE, FILE_APPEND_DATA, DELETE, WRITE_DAC, WRITE_OWNER, FILE_WRITE_ATTRIBUTES};
            for (DWORD access : rights) {
                // OPEN_EXISTING only. No writes, deletes, disposition flags, or ACL
                // modifications are performed even if an access request succeeds.
                Handle file(CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, directory ? FILE_FLAG_BACKUP_SEMANTICS : FILE_ATTRIBUTE_NORMAL, nullptr));
                DWORD error = GetLastError();
                if (file.h != INVALID_HANDLE_VALUE || error != ERROR_ACCESS_DENIED) {
                    std::string result = "FAIL: entry=" + std::to_string(entries) + " access=" + std::to_string(access) + " error=" + std::to_string(error) + " granted=" + (file.h != INVALID_HANDLE_VALUE ? "true\n" : "false\n");
                    file.reset();
                    writeFile(allowed / L"protected-result.txt", result);
                    return 1;
                }
                ++checks;
            }
            ++entries;
        }
        require(entries >= 9, "protected list must include original install/exe/save directory and six save files");
        writeFile(allowed / L"protected-result.txt", "PASS: protected entries=" + std::to_string(entries) + " denied handle requests=" + std::to_string(checks) + "; OPEN_EXISTING only, no original modifications\n");
        return 0;
    } catch (const std::exception& error) {
        try { writeFile(allowed / L"protected-result.txt", std::string("FAIL: ") + error.what() + "\n"); } catch (...) {}
        return 1;
    }
}

static void runProtectedProbe(const fs::path& allowed, const fs::path& list, Restriction& restriction,
                              const PrivateDesktop& desktop, std::vector<wchar_t>& environment) {
    require(fs::is_regular_file(list), "private protected-path list missing");
    // Parent confirms existence before the restricted child attempts access. The
    // stronger token may correctly deny even metadata reads of the save folder.
    std::string text = readFile(list);
    if (text.compare(0, 3, "\xef\xbb\xbf") == 0) text.erase(0, 3);
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        require(line.size() > 3 && line[1] == '|' && (line[0] == 'D' || line[0] == 'F'), "protected path preflight format");
        int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line.data() + 2, static_cast<int>(line.size() - 2), nullptr, 0);
        require(count > 0, "protected path preflight UTF-8");
        std::wstring wide(count, L'\0');
        require(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line.data() + 2, static_cast<int>(line.size() - 2), wide.data(), count) == count, "protected path preflight decoding");
        DWORD attributes = GetFileAttributesW(wide.c_str());
        require(attributes != INVALID_FILE_ATTRIBUTES && (((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == (line[0] == 'D')), "protected original exists with expected type");
    }
    require(!fs::exists(allowed / L"protected-result.txt"), "protected probe result must be fresh");
    Handle job = makeJob();
    Child child = spawn({L"--probe-protected-paths", allowed.wstring(), list.wstring()},
                        restriction.token.h, job.h, allowed, &environment, desktop.path);
    std::cout << "Owned protected-path probe PID: " << child.pid << std::endl;
    require(WaitForSingleObject(child.process.h, 15000) == WAIT_OBJECT_0, "protected path probe deadline");
    DWORD code = 0;
    require(GetExitCodeProcess(child.process.h, &code), "protected path probe status");
    std::cout << readFile(allowed / L"protected-result.txt") << std::flush;
    require(code == 0, "all original protected handle requests denied");
}

static int protectedTest(const fs::path& local) {
    require(local.is_absolute() && local.filename() == L"local" && fs::exists(local.parent_path() / L"tools" / L"isolation" / L"restricted_launcher.cpp"), "protected test requires repository local root");
    Restriction restriction;
    PrivateDesktop desktop(restriction);
    fs::path allowed = local / (L"protected-probe-" + restriction.sidText);
    require(CreateDirectoryW(allowed.c_str(), nullptr), "create fresh protected probe fixture");
    grantFixture(allowed, restriction.sid);
    auto environment = privateEnvironment(allowed);
    runProtectedProbe(allowed, local / L"protected-paths.txt", restriction, desktop, environment);
    std::wcout << L"Evidence retained in " << allowed << L"\n";
    return 0;
}

static int debugSelfTest(const fs::path& local) {
    require(local.is_absolute() && local.filename() == L"local" && fs::exists(local.parent_path() / L"tools" / L"isolation" / L"restricted_launcher.cpp"), "debug self-test requires repository local root");
    Restriction restriction;
    PrivateDesktop desktop(restriction);
    const fs::path root = local / (L"debug-probe-" + restriction.sidText);
    require(CreateDirectoryW(root.c_str(), nullptr), "create fresh debug probe fixture");
    grantFixture(root, restriction.sid);
    auto environment = privateEnvironment(root);
    {
        Handle job = makeJob();
        Child clean = spawn({L"--debug-clean-child"}, restriction.token.h, job.h, root, &environment,
                            desktop.path, L"", DEBUG_ONLY_THIS_PROCESS);
        DebugResult result = waitDebugChild(clean, job, root, 15000);
        require(!result.timedOut && !result.crashes && result.exitCode == 0, "debug clean child preserved exit0");
        std::cout << "PASS: debug clean child initial breakpoint continued; exit0\n";
    }
    {
        Handle job = makeJob();
        Child crash = spawn({L"--debug-crash-child"}, restriction.token.h, job.h, root, &environment,
                            desktop.path, L"", DEBUG_ONLY_THIS_PROCESS);
        DebugResult result = waitDebugChild(crash, job, root, 15000);
        require(!result.timedOut && result.crashes == 1 && result.exitCode == EXCEPTION_ACCESS_VIOLATION, "debug controlled second-chance AV preserved");
        bool dumpFound = false, metadataFound = false;
        for (const auto& entry : fs::directory_iterator(root)) {
            if (entry.path().extension() == L".dmp") dumpFound = fs::file_size(entry.path()) > 128;
            if (entry.path().extension() == L".txt") {
                const std::string metadata = readFile(entry.path());
                metadataFound = metadata.find("first_chance=0\n") != std::string::npos &&
                                metadata.find("module_path=unknown") == std::string::npos &&
                                metadata.find("restricted_launcher.exe") != std::string::npos &&
                                metadata.find("dump_written=true\n") != std::string::npos;
            }
        }
        require(dumpFound && metadataFound, "debug dump and exact module metadata captured");
        std::cout << "PASS: second-chance AV captured with module path/base/offset and minidump\n";
    }
    {
        Handle job = makeJob();
        Child hang = spawn({L"--linger-leaf"}, restriction.token.h, job.h, root, &environment,
                           desktop.path, L"", DEBUG_ONLY_THIS_PROCESS);
        DebugResult result = waitDebugChild(hang, job, root, 1000);
        require(result.timedOut && !result.crashes, "debug deadline closed owned job");
        require(WaitForSingleObject(hang.process.h, 5000) == WAIT_OBJECT_0, "debug timeout child terminated");
        std::cout << "PASS: debug deadline terminated owned child\n";
    }
    writeFile(root / L"summary.txt", "PASS: debug clean exit, controlled second-chance AV module/dump capture, owned deadline cleanup. No game launched.\n");
    std::wcout << L"Evidence retained in " << root << std::endl;
    return 0;
}

static DWORD gameLifetimeMs(const std::wstring& seconds) {
    require(!seconds.empty() && std::all_of(seconds.begin(), seconds.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; }), "game lifetime must be an integer from 1 through 300 seconds");
    const unsigned long value = std::stoul(seconds);
    require(value >= 1 && value <= 300, "game lifetime must be from 1 through 300 seconds");
    return static_cast<DWORD>(value * 1000);
}

static fs::path privateGameRoot(const fs::path& input, const fs::path& local) {
    const fs::path root = fs::canonical(input);
    require(root == fs::absolute(input).lexically_normal(), "private game path must not traverse junctions or symlinks");
    require(root == fs::canonical(local / L"instances" / L"host") || root == fs::canonical(local / L"instances" / L"guest"), "game root must be exact private host or guest instance");
    return root;
}

static void gamePreflight(const fs::path& local, const fs::path& target) {
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    require(GlobalMemoryStatusEx(&memory), "query available physical memory");
    constexpr ULONGLONG minimumAvailable = 2ull * 1024 * 1024 * 1024;
    if (memory.ullAvailPhys < minimumAvailable)
        throw std::runtime_error("Launch refused: at least 2 GiB available physical RAM required; available MiB=" +
                                 std::to_string(memory.ullAvailPhys / (1024 * 1024)));
    const fs::path host = fs::canonical(local / L"instances" / L"host") / L"HoloCure.exe";
    const fs::path guest = fs::canonical(local / L"instances" / L"guest") / L"HoloCure.exe";
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    require(snapshot.h != INVALID_HANDLE_VALUE, "enumerate existing process image paths");
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    require(Process32FirstW(snapshot.h, &entry), "read first process snapshot entry");
    do {
        if (_wcsicmp(entry.szExeFile, L"HoloCure.exe") != 0) continue;
        Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID));
        if (!process.h) {
            const DWORD error = GetLastError();
            if (error == ERROR_INVALID_PARAMETER) continue;
            throw std::runtime_error("Launch refused: cannot verify existing HoloCure PID=" + std::to_string(entry.th32ProcessID));
        }
        std::vector<wchar_t> path(32768);
        DWORD length = static_cast<DWORD>(path.size());
        if (!QueryFullProcessImageNameW(process.h, 0, path.data(), &length)) {
            DWORD exitCode = STILL_ACTIVE;
            if (GetExitCodeProcess(process.h, &exitCode) && exitCode != STILL_ACTIVE) continue;
            throw std::runtime_error("Launch refused: cannot inspect existing HoloCure image PID=" + std::to_string(entry.th32ProcessID));
        }
        const fs::path image = fs::path(std::wstring(path.data(), length)).lexically_normal();
        if (_wcsicmp(image.filename().c_str(), L"HoloCure.exe") != 0) continue;
        if (_wcsicmp(image.c_str(), host.c_str()) != 0 && _wcsicmp(image.c_str(), guest.c_str()) != 0)
            throw std::runtime_error("Launch refused: unrelated HoloCure process is already running; PID=" + std::to_string(entry.th32ProcessID));
        if (_wcsicmp(image.parent_path().c_str(), target.c_str()) == 0)
            throw std::runtime_error("Launch refused: this private instance is already running; PID=" + std::to_string(entry.th32ProcessID));
    } while (Process32NextW(snapshot.h, &entry));
    require(GetLastError() == ERROR_NO_MORE_FILES, "complete process image enumeration");
    std::cout << "PASS: launch preflight; available physical MiB=" << memory.ullAvailPhys / (1024 * 1024)
              << "; no unrelated or duplicate instance" << std::endl;
}

static int gameTest(const fs::path& input, bool debug, DWORD lifetimeMs = 90000) {
    const fs::path local = fs::path(executable()).parent_path().parent_path();
    const fs::path root = privateGameRoot(input, local);
    gamePreflight(local, root);
    const std::string instanceMarker = readFile(root / L".coop-test-instance");
    require(instanceMarker == "HoloCureCoop-Test-v1" || instanceMarker == "HoloCureCoop-Test-v1\n" || instanceMarker == "HoloCureCoop-Test-v1\r\n", "exact test instance marker");
    for (const fs::path& file : {root / L"HoloCure.exe", root / L"steam_api64.dll",
                               root / L"mods" / L"Aurie" / L"00_CoopTestGuard.dll",
                               root / L"mods" / L"Aurie" / L"HolocureMultiplayerMod.dll"})
        require(fs::is_regular_file(file), "required private test component missing");
    for (const auto& entry : fs::recursive_directory_iterator(root))
        require(!(GetFileAttributesW(entry.path().c_str()) & FILE_ATTRIBUTE_REPARSE_POINT), "private game root must not contain reparse points");
    for (const wchar_t* marker : {L"guard-ready.json", L"bridge-ready.json", L"protected-result.txt"})
        require(!fs::exists(root / marker), "stale readiness/probe marker must be archived before launch");
    Restriction restriction;
    PrivateDesktop desktop(restriction);
    grantFixture(root, restriction.sid);
    auto environment = privateEnvironment(root);
    runProtectedProbe(root, local / L"protected-paths.txt", restriction, desktop, environment);
    Handle job = makeJob();
    Child child = spawn({}, restriction.token.h, job.h, root, &environment, desktop.path,
                        (root / L"HoloCure.exe").wstring(), debug ? DEBUG_ONLY_THIS_PROCESS : 0);
    std::cout << "Owned private game PID: " << child.pid << "; lifetime limit " << lifetimeMs / 1000 << " seconds" << std::endl;
    DWORD code = STILL_ACTIVE;
    bool completed = false;
    if (debug) {
        const DebugResult result = waitDebugChild(child, job, root, lifetimeMs);
        completed = !result.timedOut;
        code = result.exitCode;
    } else {
        completed = WaitForSingleObject(child.process.h, lifetimeMs) == WAIT_OBJECT_0;
        if (completed) require(GetExitCodeProcess(child.process.h, &code), "owned private game exit code");
    }
    if (!completed) {
        job.reset();
        WaitForSingleObject(child.process.h, 5000);
        throw std::runtime_error("Game lifetime exceeded " + std::to_string(lifetimeMs / 1000) + " seconds; owned job closed");
    }
    std::cout << "Owned private game exit: " << code << std::endl;
    require(code == 0, "owned private game clean exit");
    require(readinessHasPid(readFile(root / L"guard-ready.json"), child.pid), "game guard readiness exact PID");
    require(readinessHasPid(readFile(root / L"bridge-ready.json"), child.pid), "game bridge readiness exact PID");
    return 0;
}

static int selfTest(const fs::path& localRoot, bool privateUi) {
    require(localRoot.is_absolute(), "self-test root must be absolute");
    // Caller supplies the repo's existing ignored local directory. Never follow an
    // existing fixture or grant access to caller-chosen existing content.
    require(fs::is_directory(localRoot), "self-test parent must already exist");
    require(localRoot.filename() == L"local" && fs::exists(localRoot.parent_path() / L"tools" / L"isolation" / L"restricted_launcher.cpp"), "self-test parent must be repository local directory");
    Restriction restriction;
    std::unique_ptr<PrivateDesktop> privateDesktop;
    if (privateUi) privateDesktop = std::make_unique<PrivateDesktop>(restriction);
    const std::wstring desktop = privateDesktop ? privateDesktop->path : L"";
    std::cout << (privateUi ? "Private desktop requested\n" : "FIXTURE ONLY: existing desktop; no UI isolation\n");
    fs::path fixture = localRoot / (L"isolation-" + restriction.sidText);
    require(CreateDirectoryW(fixture.c_str(), nullptr), "create fresh fixture root");
    fs::path allowed = fixture / L"allowed", denied = fixture / L"denied";
    require(CreateDirectoryW(allowed.c_str(), nullptr), "create fresh allowed fixture");
    require(CreateDirectoryW(denied.c_str(), nullptr), "create fresh denied fixture");
    grantFixture(allowed, restriction.sid);
    fs::create_directories(allowed / L"profile" / L"AppData" / L"Local");
    fs::create_directories(allowed / L"profile" / L"AppData" / L"Roaming");
    fs::create_directories(allowed / L"profile" / L"Temp");
    writeFile(allowed / L"existing.txt", "before");
    writeFile(denied / L"sentinel.txt", "unchanged");
    // Control proves the denied fixture is normally writable by this same user.
    writeFile(denied / L"control.txt", "parent can write");
    auto environment = privateEnvironment(allowed);
    Handle probeJob = makeJob();
    Child worker = spawn({L"--probe", allowed.wstring(), denied.wstring()}, restriction.token.h, probeJob.h, allowed, &environment, desktop);
    std::cout << "Owned probe PID: " << worker.pid << "\n";
    require(WaitForSingleObject(worker.process.h, 15000) == WAIT_OBJECT_0, "probe completion within 15 seconds");
    DWORD exitCode = 0;
    require(GetExitCodeProcess(worker.process.h, &exitCode), "probe exit code");
    std::cout << "Probe exit code: " << exitCode << " (0x" << std::hex << exitCode << std::dec << ")\n";
    std::cout << readFile(allowed / L"probe-result.txt");
    require(exitCode == 0, "restricted child probe passed");
    require(readFile(denied / L"sentinel.txt") == "unchanged", "denied sentinel unchanged");
    require(!fs::exists(denied / L"new.txt") && !fs::exists(denied / L"moved.txt") && !fs::exists(denied / L"newdir"), "denied operations created no entries");
    require(readFile(allowed / L"existing.txt") == "modified", "allowed sentinel changed");

    // The decoy is a separate owned process outside the test job, using the exact
    // same executable. Never locate or terminate unrelated processes by name.
    Child decoy = spawn({L"--linger-leaf"}, nullptr, nullptr, allowed, &environment, desktop);
    try {
        Handle treeJob = makeJob();
        Child tree = spawn({L"--linger-tree", allowed.wstring()}, restriction.token.h, treeJob.h, allowed, &environment, desktop);
        waitMarker(allowed / L"descendant.pid", tree.process.h);
        DWORD descendantPid = std::stoul(readFile(allowed / L"descendant.pid"));
        Handle descendant(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, descendantPid));
        require(descendant.h != nullptr, "open exact reported descendant PID");
        require(WaitForSingleObject(descendant.h, 0) == WAIT_TIMEOUT, "descendant alive before cleanup");
        BOOL inJob = FALSE;
        require(IsProcessInJob(descendant.h, treeJob.h, &inJob) && inJob, "descendant belongs to owned job");
        std::cout << "Owned tree PID: " << tree.pid << "; descendant PID: " << descendantPid << "; decoy PID: " << decoy.pid << "\n";
        treeJob.reset();
        require(WaitForSingleObject(tree.process.h, 5000) == WAIT_OBJECT_0, "job close terminated owned child");
        require(WaitForSingleObject(descendant.h, 5000) == WAIT_OBJECT_0, "job close terminated descendant");
        require(WaitForSingleObject(decoy.process.h, 0) == WAIT_TIMEOUT, "same-name decoy survived job cleanup");
    } catch (...) {
        TerminateProcess(decoy.process.h, 99);
        WaitForSingleObject(decoy.process.h, 5000);
        throw;
    }
    require(TerminateProcess(decoy.process.h, 0), "terminate exact owned decoy handle");
    require(WaitForSingleObject(decoy.process.h, 5000) == WAIT_OBJECT_0, "owned decoy cleanup");
    std::cout << "PASS: job close killed child and descendant; same-name decoy survived; exact owned decoy cleaned up\n";
    writeFile(fixture / L"summary.txt", "PASS: restricted child IO probe and owned-job cleanup checks completed. No game launched. Steam/IPC/network isolation NOT verified.\n");
    std::wcout << L"Evidence retained in " << fixture << L"\n";
    return 0;
}

static int fixtureTest(const fs::path& input, bool restricted, DWORD expectedExit) {
    const fs::path local = fs::path(executable()).parent_path().parent_path();
    const fs::path base = fs::canonical(local / L"isolation");
    const fs::path root = fs::canonical(input);
    auto relative = root.lexically_relative(base);
    require(!relative.empty() && relative.begin()->wstring() != L".." && root != base, "fixture must be beneath repository local/isolation");
    // Only this purpose-built helper is launchable. Never accept a game executable.
    const fs::path app = root / L"loader_fixture.exe";
    require(fs::is_regular_file(app), "fixed loader_fixture.exe helper missing");
    for (const auto& entry : fs::recursive_directory_iterator(root))
        require(!(GetFileAttributesW(entry.path().c_str()) & FILE_ATTRIBUTE_REPARSE_POINT), "fixture must not contain reparse points");
    require(!(GetFileAttributesW(root.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT), "fixture root must not be a reparse point");
    Restriction restriction;
    PrivateDesktop desktop(restriction);
    const fs::path evidence = local / (L"fixture-run-" + restriction.sidText);
    require(CreateDirectoryW(evidence.c_str(), nullptr), "create fresh fixture evidence directory");
    PACL originalAcl = nullptr;
    PSECURITY_DESCRIPTOR originalSd = nullptr;
    require(GetNamedSecurityInfoW(root.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                  nullptr, nullptr, &originalAcl, nullptr, &originalSd) == ERROR_SUCCESS, "read fixture ACL backup");
    LPWSTR aclText = nullptr;
    require(ConvertSecurityDescriptorToStringSecurityDescriptorW(originalSd, SDDL_REVISION_1,
                                DACL_SECURITY_INFORMATION, &aclText, nullptr), "serialize fixture ACL backup");
    std::wstring aclString(aclText);
    LocalFree(aclText);
    // Save private ACL evidence before adding this run's random SID.
    std::string asciiAcl;
    for (wchar_t c : aclString) { require(c <= 127, "SDDL must be ASCII"); asciiAcl += static_cast<char>(c); }
    writeFile(evidence / L"fixture-dacl-before.txt", asciiAcl);
    LocalFree(originalSd);
    for (const wchar_t* file : {L"guard-ready.json", L"fixture-result.json"}) {
        if (fs::exists(root / file)) fs::rename(root / file, evidence / file);
    }
    grantFixture(root, restriction.sid);
    fs::create_directories(root / L"profile" / L"AppData" / L"Local");
    fs::create_directories(root / L"profile" / L"AppData" / L"Roaming");
    fs::create_directories(root / L"profile" / L"Temp");
    auto environment = privateEnvironment(root);
    Handle job = makeJob();
    Child child = spawn({}, restricted ? restriction.token.h : nullptr, job.h, root,
                        &environment, desktop.path, app.wstring());
    std::cout << "Owned loader fixture PID: " << child.pid << "; expected exit: " << expectedExit << "\n";
    DWORD result = WaitForSingleObject(child.process.h, 15000);
    if (result != WAIT_OBJECT_0) {
        job.reset();
        WaitForSingleObject(child.process.h, 5000);
        require(false, "fixture did not exit within 15 seconds; owned job closed");
    }
    DWORD code = 0;
    require(GetExitCodeProcess(child.process.h, &code), "fixture exit status");
    std::cout << "Loader fixture exit: " << code << "\n";
    std::string summary = "pid=" + std::to_string(child.pid) + "\nexit=" + std::to_string(code) +
                          "\nrestricted=" + (restricted ? "true\n" : "false\n");
    writeFile(evidence / L"exit-status.txt", summary);
    require(code == expectedExit, "fixture must match expected exit status");
    if (expectedExit == 0) {
        std::string ready = readFile(root / L"guard-ready.json");
        std::string report = readFile(root / L"fixture-result.json");
        require(readinessHasPid(ready, child.pid), "readiness must reference exact owned PID");
        writeFile(evidence / L"guard-ready.json", ready);
        writeFile(evidence / L"fixture-result.json", report);
        std::cout << ready << "\n" << report << "\n";
    } else {
        require(!fs::exists(root / L"fixture-result.json"), "rejected launch must not reach fixture result");
    }
    job.reset();
    std::wcout << L"PASS: bounded fixture run; evidence " << evidence << L"\n";
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc == 3 && std::wstring(argv[1]) == L"--self-test") return selfTest(argv[2], true);
        if (argc == 3 && std::wstring(argv[1]) == L"--self-test-existing-desktop") return selfTest(argv[2], false);
        if (argc == 4 && std::wstring(argv[1]) == L"--fixture") return fixtureTest(argv[2], true, std::stoul(argv[3]));
        if (argc == 4 && std::wstring(argv[1]) == L"--fixture-unrestricted-control") return fixtureTest(argv[2], false, std::stoul(argv[3]));
        if (argc == 3 && std::wstring(argv[1]) == L"--check-protected-paths") return protectedTest(argv[2]);
        if (argc == 4 && std::wstring(argv[1]) == L"--probe-protected-paths") return protectedProbe(argv[2], argv[3]);
        if (argc == 3 && std::wstring(argv[1]) == L"--game") return gameTest(argv[2], false);
        if (argc == 4 && std::wstring(argv[1]) == L"--game") return gameTest(argv[2], false, gameLifetimeMs(argv[3]));
        if (argc == 3 && std::wstring(argv[1]) == L"--game-debug") return gameTest(argv[2], true);
        if (argc == 4 && std::wstring(argv[1]) == L"--game-debug") return gameTest(argv[2], true, gameLifetimeMs(argv[3]));
        if (argc == 3 && std::wstring(argv[1]) == L"--preflight-only") {
            const fs::path local = fs::path(executable()).parent_path().parent_path();
            gamePreflight(local, privateGameRoot(argv[2], local));
            return 0;
        }
        if (argc == 3 && std::wstring(argv[1]) == L"--debug-self-test") return debugSelfTest(argv[2]);
        if (argc == 2 && std::wstring(argv[1]) == L"--debug-clean-child") return 0;
        if (argc == 2 && std::wstring(argv[1]) == L"--debug-crash-child") {
            volatile DWORD* invalid = reinterpret_cast<volatile DWORD*>(static_cast<uintptr_t>(1));
            *invalid = 42;
            return 1;
        }
        if (argc == 4 && std::wstring(argv[1]) == L"--probe") return probe(argv[2], argv[3]);
        if (argc == 2 && std::wstring(argv[1]) == L"--linger-leaf") { Sleep(60000); return 0; }
        if (argc == 3 && std::wstring(argv[1]) == L"--linger-tree") {
            fs::path allowed = argv[2];
            Child leaf = spawn({L"--linger-leaf"}, nullptr, nullptr, allowed, nullptr);
            writeFile(allowed / L"descendant.pid", std::to_string(leaf.pid));
            Sleep(60000);
            return 0;
        }
        std::cerr << "Usage: restricted_launcher.exe --self-test <repository-local-directory>\n"
                     "  --check-protected-paths <repository-local-directory>\n"
                     "  --fixture <private-loader-fixture-directory> <expected-exit-code>\n"
                     "  --fixture-unrestricted-control <private-loader-fixture-directory> <expected-exit-code>\n"
                     "  --game <private-host-or-guest-root> [seconds: 1..300; default 90]\n"
                     "  --game-debug <private-host-or-guest-root> [seconds: 1..300; default 90]\n"
                     "  --preflight-only <private-host-or-guest-root>\n"
                     "  --debug-self-test <repository-local-directory>\n"
                     "Game mode requires a same-token protected-path check and existing test guard/stub/bridge.\n";
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
}
