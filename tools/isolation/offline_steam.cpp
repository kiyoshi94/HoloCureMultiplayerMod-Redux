// Test copies only. This is an offline failure stub, not a Steam implementation.
// No imports, initialization, account access, callbacks, or network operations.
// Covers named imports of the pinned game's Steamworks extension and mod wrapper.
#define EXPORT extern "C" __declspec(dllexport)

EXPORT bool SteamAPI_Init() { return false; }
EXPORT bool SteamAPI_RestartAppIfNecessary(unsigned int) { return false; }
EXPORT int SteamAPI_GetHSteamPipe() { return 0; }
EXPORT int SteamAPI_GetHSteamUser() { return 0; }
EXPORT void SteamAPI_Shutdown() {}
EXPORT void SteamAPI_RunCallbacks() {}
EXPORT void SteamAPI_RegisterCallback(void*, int) {}
EXPORT void SteamAPI_UnregisterCallback(void*) {}
EXPORT void SteamAPI_RegisterCallResult(void*, unsigned long long) {}
EXPORT void SteamAPI_UnregisterCallResult(void*, unsigned long long) {}
EXPORT void* SteamInternal_ContextInit(void*) {
    // steam_api_internal.h accessors dereference the returned context slot.
    // An unavailable interface is a null slot, not a null context-slot address.
    static void* unavailableInterface = nullptr;
    return &unavailableInterface;
}
EXPORT void* SteamInternal_CreateInterface(const char*) { return nullptr; }
EXPORT void* SteamInternal_FindOrCreateUserInterface(int, const char*) { return nullptr; }
EXPORT void* SteamInternal_FindOrCreateGameServerInterface(int, const char*) { return nullptr; }
EXPORT unsigned int HoloCureCoopOfflineStubVersion() { return 1; }
