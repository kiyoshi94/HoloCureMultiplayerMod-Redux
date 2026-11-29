#include "TestBridge.h"

#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
#include <WS2tcpip.h>
#include <Windows.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <cstdint>
#include <cmath>
#include <thread>
#include <algorithm>
#include "nlohmann/json.hpp"
#include "ModuleMain.h"
#include "NetworkFunctions.h"
#include "ScriptFunctions.h"
#include "CodeEvents.h"
#include "CommonFunctions.h"
#include "StageProbe.h"
#include "TeamOverview.h"
#include "TeamRunStats.h"
#include "TeamSync.h"
#include "GameplayProbe.h"
#include "TeamRevives.h"
#include "DuetSpecials.h"
#include "TeamLoot.h"
#include "SupportItems.h"
#include "CombatFeedback.h"
#include "MovementPrediction.h"

#pragma comment(lib, "advapi32.lib")

extern bool isSteamInitialized;
extern bool hasConnected;
extern bool isHost;
extern SOCKET listenSocket;
extern SOCKET broadcastSocket;
extern std::thread messageHandlerThread;
extern menuGrid lobbyMenuGrid;
extern menuGrid selectingCharacterMenuGrid;
extern menuGrid selectingMapMenuGrid;
extern std::shared_ptr<menuData> lobbyMenuLobbyStart;

namespace CoopTestBridge {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
fs::path root;
bool validated = false, ready = false;
DWORD mainThread = 0;
std::uint64_t frame = 0, lastSequence = 0;
ULONGLONG started = 0;
Json result = {{"status", "ready"}};
bool confirmPending = false, confirmChanged = false;
std::uint64_t confirmFrame = 0, confirmOverrideCount = 0;
Json lastConfirm = {{"status", "none"}, {"override_calls", 0}};
std::string confirmBinding = "enter";
bool movementInputActive = false;
unsigned movementInputBits = 0;
std::uint64_t movementInputExpires = 0;
Json movementResponse = nullptr;
bool movementProbePending = false;
std::uint64_t movementProbeFrame = 0;
double movementProbeX = 0, movementProbeY = 0;
std::uint32_t movementProbeSequence = 0;

[[noreturn]] void abortTest() {
    TerminateProcess(GetCurrentProcess(), 95);
    // Keep a failed termination from returning to unprotected gameplay.
    for (;;) Sleep(INFINITE);
}

void require(bool value) { if (!value) abortTest(); }

struct Handle {
    HANDLE value;
    explicit Handle(HANDLE handle) : value(handle) {}
    ~Handle() { if (value != INVALID_HANDLE_VALUE && value) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

void noRedirect(const fs::path& path) {
    for (auto current = path; !current.empty();) {
        const auto attributes = GetFileAttributesW(current.c_str());
        require(attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT));
        const auto parent = current.parent_path();
        if (parent == current) break;
        current = parent;
    }
}

std::string readPrivate(const fs::path& path) {
    // The caller supplies fixed filenames only, never command-provided paths.
    noRedirect(path.parent_path());
    Handle file(CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    require(file.value != INVALID_HANDLE_VALUE);
    FILE_ATTRIBUTE_TAG_INFO tag{};
    require(GetFileInformationByHandleEx(file.value, FileAttributeTagInfo, &tag, sizeof(tag)) &&
        !(tag.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)));
    LARGE_INTEGER size{};
    require(GetFileSizeEx(file.value, &size) && size.QuadPart >= 0 && size.QuadPart <= 16384);
    std::string data(static_cast<size_t>(size.QuadPart), '\0');
    DWORD count = 0;
    require(ReadFile(file.value, data.data(), static_cast<DWORD>(data.size()), &count, nullptr) &&
        count == data.size());
    return data;
}

void writePrivate(const wchar_t* name, const Json& document) {
    noRedirect(root);
    const auto target = root / name;
    const auto temporary = root / (std::wstring(name) + L".tmp");
    const auto data = document.dump() + "\n";
    {
        Handle file(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        require(file.value != INVALID_HANDLE_VALUE);
        DWORD count = 0;
        require(WriteFile(file.value, data.data(), static_cast<DWORD>(data.size()), &count, nullptr) &&
            count == data.size() && FlushFileBuffers(file.value));
    }
    // Rename replaces a directory entry; it never writes through an old target link.
    for (unsigned attempt=0; attempt<20; ++attempt) {
        if (MoveFileExW(temporary.c_str(), target.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return;
        const auto error=GetLastError();
        if (error!=ERROR_SHARING_VIOLATION && error!=ERROR_ACCESS_DENIED && error!=ERROR_LOCK_VIOLATION) abortTest();
        Sleep(5);
    }
    abortTest();
}

void verifyGuardAndStub() {
    const auto guard = Json::parse(readPrivate(root / "guard-ready.json"));
    require(guard.at("pid") == GetCurrentProcessId() &&
        guard.at("restricted") == true && guard.at("offline_stub") == 1 &&
        guard.at("native_folders_checked") == true);
    Handle token(nullptr);
    require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value) != FALSE);
    require(IsTokenRestricted(token.value) != FALSE);
    // GetModuleHandle cannot initialize or search for a real Steam implementation.
    const auto steam = GetModuleHandleW(L"steam_api64.dll");
    require(steam != nullptr);
    wchar_t path[32768]{};
    const auto length = GetModuleFileNameW(steam, path, 32768);
    require(length > 0 && length < 32768);
    noRedirect(root / "steam_api64.dll");
    require(fs::equivalent(fs::path(path), root / "steam_api64.dll"));
    using Version = unsigned int(*)();
    const auto version = reinterpret_cast<Version>(GetProcAddress(steam, "HoloCureCoopOfflineStubVersion"));
    require(version && version() == 1);
}

bool socketAddress(SOCKET socket, bool peer, sockaddr_in& address) {
    int size = sizeof(address);
    return socket != INVALID_SOCKET &&
        (peer ? getpeername(socket, reinterpret_cast<sockaddr*>(&address), &size) :
                getsockname(socket, reinterpret_cast<sockaddr*>(&address), &size)) == 0 &&
        address.sin_family == AF_INET;
}

Json endpoint(SOCKET socket, bool peer) {
    sockaddr_in address{};
    if (!socketAddress(socket, peer, address)) return nullptr;
    char text[INET_ADDRSTRLEN]{};
    if (!inet_ntop(AF_INET, &address.sin_addr, text, sizeof(text))) return nullptr;
    return {{"address", text}, {"port", ntohs(address.sin_port)}};
}

bool atTitle() {
    YYTK::RValue room;
    return Aurie::AurieSuccess(g_ModuleInterface->GetBuiltin("room", nullptr, NULL_INDEX, room)) &&
        room.ToInt32() == rmTitle &&
        g_ModuleInterface->CallBuiltin("instance_exists", {objTitleScreenIndex}).ToBoolean();
}

void closeDiscoverySockets() {
    // Direct local tests use the ordinary TCP protocol, without LAN broadcasts.
    if (listenSocket != INVALID_SOCKET) closesocket(listenSocket);
    if (broadcastSocket != INVALID_SOCKET) closesocket(broadcastSocket);
    listenSocket = broadcastSocket = INVALID_SOCKET;
}

Json hostLan() {
    if (!atTitle() || hasConnected || isHost || messageHandlerThread.joinable() ||
        connectClientSocket != INVALID_SOCKET || serverSocket != INVALID_SOCKET)
        return {{"status", "rejected"}, {"error", "not_idle_at_title"}};
    // Reuse the real menu transition and host's own lobby initialization.
    clickHostLanSession();
    // The normal handler binds ANY. Replace its listener before the game loop can
    // accept anyone; never retain or accept a connection on that temporary socket.
    if (connectClientSocket != INVALID_SOCKET) closesocket(connectClientSocket);
    connectClientSocket = INVALID_SOCKET;
    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) abortTest();
    const BOOL exclusive = TRUE;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<unsigned short>(std::stoi(GAME_PORT)));
    u_long nonblocking = 1;
    if (setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
            reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) != 0 ||
        bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        listen(listener, 1) != 0 || ioctlsocket(listener, FIONBIO, &nonblocking) != 0) {
        closesocket(listener);
        abortTest();
    }
    connectClientSocket = listener;
    closeDiscoverySockets();
    // Host acceptance, ID allocation, ClientID transmission and receive-thread
    // creation remain in the original TitleScreenStepBefore implementation.
    return {{"status", "accepted"}, {"listener", endpoint(listener, false)}};
}

Json joinLoopback() {
    if (!atTitle() || hasConnected || isHost || messageHandlerThread.joinable() ||
        connectClientSocket != INVALID_SOCKET || serverSocket != INVALID_SOCKET || hasObtainedClientID)
        return {{"status", "rejected"}, {"error", "not_idle_at_title"}};
    const SOCKET connection = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (connection == INVALID_SOCKET)
        return {{"status", "rejected"}, {"error", "socket_failed"}};
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<unsigned short>(std::stoi(GAME_PORT)));
    u_long nonblocking = 1;
    if (ioctlsocket(connection, FIONBIO, &nonblocking) != 0) {
        closesocket(connection);
        return {{"status", "rejected"}, {"error", "nonblocking_failed"}};
    }
    const int connected = connect(connection, reinterpret_cast<sockaddr*>(&address), sizeof(address));
    if (connected == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK) {
        closesocket(connection);
        return {{"status", "rejected"}, {"error", "connect_failed"}};
    }
    if (connected == SOCKET_ERROR) {
        // Bounded loopback connect on the main thread. No other game callback can
        // race the ordinary pending-connect branch before this completes.
        fd_set writable, errors;
        FD_ZERO(&writable); FD_ZERO(&errors);
        FD_SET(connection, &writable); FD_SET(connection, &errors);
        timeval timeout{1, 0};
        if (select(0, nullptr, &writable, &errors, &timeout) <= 0 ||
            !FD_ISSET(connection, &writable) || FD_ISSET(connection, &errors)) {
            closesocket(connection);
            return {{"status", "rejected"}, {"error", "connect_timeout_or_failure"}};
        }
    }
    int error = 0, length = sizeof(error);
    sockaddr_in peer{};
    if (getsockopt(connection, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0 ||
        error != 0 || !socketAddress(connection, true, peer) ||
        peer.sin_addr.s_addr != htonl(INADDR_LOOPBACK) || peer.sin_port != address.sin_port) {
        closesocket(connection);
        return {{"status", "rejected"}, {"error", "connection_not_verified"}};
    }
    clickJoinLanSession();
    closeDiscoverySockets();
    serverSocket = connection;
    hasConnected = true;
    // This is the same final connection setup as the normal discovery path.
    // It does not allocate an ID or add a remote participant to any map.
    messageHandlerThread = std::thread(clientReceiveMessageHandler);
    return {{"status", "accepted"}, {"peer", endpoint(connection, true)}};
}

void stopLan() {
    // During a connected test these maps are stable until a peer disconnects.
    // Capture handles before shutdown can make the receiver remove lobby rows.
    std::vector<SOCKET> sockets;
    if (serverSocket != INVALID_SOCKET) sockets.push_back(serverSocket);
    for (const auto& entry : clientSocketMap) sockets.push_back(entry.second);
    hasConnected = false;
    for (const auto socket : sockets) shutdown(socket, SD_BOTH);
    if (messageHandlerThread.joinable()) messageHandlerThread.join();
    // The normal cleanup now runs with no receiving thread modifying its maps.
    lobbyMenuGridReturn();
    // Any socket removed from an upstream map on disconnect is reclaimed by
    // process exit; do not risk closing a handle the ordinary cleanup closed.
}

bool scalar(const YYTK::RValue& value, Json& output) {
    switch (value.m_Kind) {
    case YYTK::VALUE_BOOL: output = value.ToBoolean(); return true;
    case YYTK::VALUE_INT32: output = value.ToInt32(); return true;
    case YYTK::VALUE_INT64: output = value.ToInt64(); return true;
    case YYTK::VALUE_REAL:
        if (std::isfinite(value.ToDouble())) { output = value.ToDouble(); return true; }
        return false;
    case YYTK::VALUE_STRING: {
        const auto text = std::string(value.ToString());
        if (text.size() > 256) return false;
        output = text; return true;
    }
    default: return false; // Never expand arrays, structs, pointers or references.
    }
}

Json inspectScalars(const YYTK::RValue& instance) {
    Json values = Json::object(), names = Json::array(), absent = Json::array();
    const auto allNames = g_ModuleInterface->CallBuiltin("variable_instance_get_names", {instance});
    const int total = g_ModuleInterface->CallBuiltin("array_length", {allNames}).ToInt32();
    const int count = total < 0 ? 0 : (total > 64 ? 64 : total);
    const auto collect = [&](const std::string& name, bool reportAbsent) {
        if (name.size() > 128 || values.size() >= 64 || values.contains(name)) return;
        if (!g_ModuleInterface->CallBuiltin("variable_instance_exists", {instance, name.c_str()}).ToBoolean()) {
            if (reportAbsent) absent.push_back(name);
            return;
        }
        const auto value = g_ModuleInterface->CallBuiltin("variable_instance_get", {instance, name.c_str()});
        Json converted;
        if (scalar(value, converted)) values[name] = converted;
    };
    // Priority probes stay bounded and can find relevant fields beyond the first
    // 64 names. Missing fields are reported, never created or assumed to exist.
    for (const auto* name : {"CurrentLanguage", "currentLanguage", "readyToStart", "language",
             "languageSelected", "languageSelect", "selectedLanguage", "selectedIndex",
             "selectedOption", "languageOption", "canControl", "controlsFree", "actionOnePressed",
             "enterPressed", "actionOneHeld", "enterHeld", "menu", "option", "selected", "state",
             "step", "timer", "initStep", "langOption", "currentOption", "useName", "hnShow", "nameOkay",
             "initDone", "loading", "initialized"}) collect(name, true);
    for (int index = 0; index < count; ++index) {
        const auto name = std::string(allNames[index].ToString());
        if (name.size() <= 128) names.push_back(name);
        collect(name, false);
    }
    return {{"variable_names", names}, {"variable_total", total}, {"variable_name_cap", 64},
        {"variable_names_truncated", total > count}, {"scalar_cap", 64}, {"scalars", values},
        {"requested_fields_absent", absent}, {"non_scalar_values", "omitted"}};
}

Json inspectScene() {
    YYTK::RValue room;
    if (!Aurie::AurieSuccess(g_ModuleInterface->GetBuiltin("room", nullptr, NULL_INDEX, room)))
        return {{"status", "rejected"}, {"error", "room_unavailable"}};
    const auto roomName = g_ModuleInterface->CallBuiltin("room_get_name", {room});
    const int total = g_ModuleInterface->CallBuiltin("instance_number", {-3}).ToInt32();
    const int count = total < 0 ? 0 : (total > 32 ? 32 : total);
    Json instances = Json::array();
    for (int index = 0; index < count; ++index) {
        // all=-3 is the engine's ordinary instance enumeration; no synthetic rows.
        const auto instance = g_ModuleInterface->CallBuiltin("instance_find", {-3, index});
        if (!g_ModuleInterface->CallBuiltin("instance_exists", {instance}).ToBoolean()) continue;
        const auto object = g_ModuleInterface->CallBuiltin("variable_instance_get", {instance, "object_index"});
        const auto name = g_ModuleInterface->CallBuiltin("object_get_name", {object});
        const auto id = g_ModuleInterface->CallBuiltin("variable_instance_get", {instance, "id"});
        const auto objectName = std::string(name.ToString());
        Json entry = {{"index", index}, {"id", id.ToInt32()}, {"object_name", objectName}};
        if (objectName == "obj_GameManager" || objectName == "obj_InputManager")
            entry["variables"] = inspectScalars(instance);
        instances.push_back(entry);
    }
    return {{"status", "accepted"}, {"room", room.ToInt32()},
        {"room_name", std::string(roomName.ToString())}, {"instance_total", total},
        {"instance_cap", 32}, {"instances", instances}, {"truncated", total > count}};
}

Json screenshot() {
    const auto image = root / "startup.png";
    noRedirect(root);
    if (fs::exists(image) || fs::is_symlink(image))
        return {{"status", "rejected"}, {"error", "startup_image_already_exists"}};
    // Captures this game's own framebuffer, never the desktop or another window.
    // An absolute fixed path leaves the engine no user-supplied path to interpret.
    const YYTK::RValue imagePath{std::u8string_view(image.u8string())};
    g_ModuleInterface->CallBuiltin("screen_save", {imagePath});
    if (!fs::is_regular_file(image))
        return {{"status", "rejected"}, {"error", "screen_save_did_not_create_requested_file"}};
    noRedirect(image);
    std::ifstream input(image, std::ios::binary);
    char header[8]{};
    input.read(header, sizeof(header));
    if (input.gcount() != sizeof(header) || memcmp(header, "\x89PNG\r\n\x1a\n", sizeof(header)) != 0)
        return {{"status", "rejected"}, {"error", "screen_save_output_is_not_png"}};
    return {{"status", "accepted"}, {"image", "startup.png"}, {"bytes", fs::file_size(image)}};
}

bool canConfirm(const std::string& binding = "enter") {
    if (hasConnected || isHost || messageHandlerThread.joinable() ||
        serverSocket != INVALID_SOCKET || connectClientSocket != INVALID_SOCKET) return false;
    YYTK::RValue room;
    if (!Aurie::AurieSuccess(g_ModuleInterface->GetBuiltin("room", nullptr, NULL_INDEX, room))) return false;
    const auto name = std::string(g_ModuleInterface->CallBuiltin("room_get_name", {room}).ToString());
    if (room.ToInt32() == rmTitle || name == "rm_InitRoom") return true;
    // The pinned InputManager routes enterPressed to the live Intro object's
    // normal EnterKey method. Require both scene and object, never just a room ID.
    if (binding != "enter") return false;
    const char* expected = name == "rm_Pre_Intro" ? "obj_Pre_Intro" :
                           name == "rm_Intro" ? "obj_Intro" : nullptr;
    if (!expected) return false;
    const auto object = g_ModuleInterface->CallBuiltin("asset_get_index", {expected});
    return object.ToInt32() >= 0 &&
        g_ModuleInterface->CallBuiltin("instance_exists", {object}).ToBoolean();
}

Json armConfirm(const Json& command) {
    if (command.contains("binding") && !command["binding"].is_string())
        return {{"status", "rejected"}, {"error", "invalid_confirm_binding"}};
    const auto binding = command.value("binding", std::string("enter"));
    if (binding != "enter" && binding != "actionOne")
        return {{"status", "rejected"}, {"error", "invalid_confirm_binding"}};
    if (!canConfirm(binding) || confirmPending)
        return {{"status", "rejected"}, {"error", "confirm_not_allowed_in_current_state"}};
    confirmBinding = binding;
    confirmPending = true;
    confirmFrame = frame;
    lastConfirm = {{"status", "armed"}, {"sequence", lastSequence},
        {"armed_frame", frame}, {"binding", binding}, {"override_calls", 0}};
    return {{"status", "accepted"}, {"pulse", "armed"}, {"binding", binding}};
}

bool findStartupManager(YYTK::RValue& manager) {
    const auto object = g_ModuleInterface->CallBuiltin("asset_get_index", {"obj_GameManager"});
    if (object.ToInt32() < 0 ||
        g_ModuleInterface->CallBuiltin("instance_number", {object}).ToInt32() != 1) return false;
    manager = g_ModuleInterface->CallBuiltin("instance_find", {object, 0});
    return g_ModuleInterface->CallBuiltin("instance_exists", {manager}).ToBoolean();
}

Json startupState(const YYTK::RValue& manager) {
    Json state = {{"init_step", nullptr}, {"lang_option", nullptr}, {"current_option", nullptr}, {"hnShow", nullptr},
                  {"useName", nullptr}, {"name_okay", nullptr}};
    for (const auto& names : {std::pair{"init_step", "initStep"}, {"lang_option", "langOption"},
             {"current_option", "currentOption"},
             {"hnShow", "hnShow"}, {"useName", "useName"}, {"name_okay", "nameOkay"}}) {
        if (!g_ModuleInterface->CallBuiltin("variable_instance_exists", {manager, names.second}).ToBoolean()) continue;
        const auto value = g_ModuleInterface->CallBuiltin("variable_instance_get", {manager, names.second});
        Json converted;
        if (scalar(value, converted)) state[names.first] = converted;
    }
    return state;
}

Json startupNext() {
    if (!canConfirm())
        return {{"status", "rejected"}, {"error", "startup_navigation_not_allowed"}};
    YYTK::RValue room, manager;
    if (!Aurie::AurieSuccess(g_ModuleInterface->GetBuiltin("room", nullptr, NULL_INDEX, room)) ||
        g_ModuleInterface->CallBuiltin("room_get_name", {room}).ToString() != "rm_InitRoom" ||
        !findStartupManager(manager))
        return {{"status", "rejected"}, {"error", "startup_manager_unavailable"}};
    const auto before = startupState(manager);
    // Only the two observed startup preference menus are navigable here. Their
    // pending currentOption is separate from the setting committed by Confirmed.
    if (!before["init_step"].is_number() || !before["current_option"].is_number() ||
        (before["init_step"] != 2 && before["init_step"] != 3) ||
        (before["current_option"] != 0 && before["current_option"] != 1))
        return {{"status", "rejected"}, {"error", "startup_preference_option_unavailable"},
                {"startup_before", before}};
    if (!g_ModuleInterface->CallBuiltin("variable_instance_exists", {manager, "SelectDown"}).ToBoolean())
        return {{"status", "rejected"}, {"error", "normal_selection_method_missing"}};
    const auto selectDown = g_ModuleInterface->CallBuiltin("variable_instance_get", {manager, "SelectDown"});
    if (!g_ModuleInterface->CallBuiltin("is_method", {selectDown}).ToBoolean())
        return {{"status", "rejected"}, {"error", "normal_selection_method_unavailable"}};
    const auto arguments = g_ModuleInterface->CallBuiltin("array_create", {0});
    // Invoke only this active instance's fixed, normal menu-navigation method.
    // It owns option changes; the test bridge never assigns its selection fields.
    g_ModuleInterface->CallBuiltin("method_call", {selectDown, arguments});
    return {{"status", "accepted"}, {"method", "SelectDown"},
        {"startup_before", before}, {"startup_after", startupState(manager)}};
}

std::string menuKind() {
    std::shared_ptr<menuGridData> menu;
    holoCureMenuInterfacePtr->GetCurrentMenuGrid(MODNAME, menu);
    if (!menu) return "none";
    if (menu == lobbyMenuGrid.menuGridPtr) return "lobby";
    if (menu == selectingCharacterMenuGrid.menuGridPtr) return "character";
    if (menu == selectingSupportMenuGrid.menuGridPtr) return "support";
    if (menu == selectingMapMenuGrid.menuGridPtr) return "stage";
    return "other";
}

bool property(const YYTK::RValue& owner, const char* name, YYTK::RValue& value) {
    if (owner.m_Kind != YYTK::VALUE_OBJECT && owner.m_Kind != YYTK::VALUE_REF) {
        // Some runner functions return numeric instance IDs. Resolve an exact
        // live instance ID before accepting one; never treat an asset ID as an instance.
        if (owner.m_Kind != YYTK::VALUE_INT32 && owner.m_Kind != YYTK::VALUE_INT64 && owner.m_Kind != YYTK::VALUE_REAL) return false;
        const auto id = owner.ToDouble();
        YYTK::CInstance* instance = nullptr;
        if (!std::isfinite(id) || id < 0 || id > 2147483647 || std::floor(id) != id ||
            !Aurie::AurieSuccess(g_ModuleInterface->GetInstanceObject(static_cast<int>(id), instance)) || !instance) return false;
    }
    const bool structure = g_ModuleInterface->CallBuiltin("is_struct", {owner}).ToBoolean();
    if (!structure && !g_ModuleInterface->CallBuiltin("instance_exists", {owner}).ToBoolean()) return false;
    if (!g_ModuleInterface->CallBuiltin(structure ? "variable_struct_exists" : "variable_instance_exists",
            {owner, name}).ToBoolean()) return false;
    value = g_ModuleInterface->CallBuiltin(structure ? "variable_struct_get" : "variable_instance_get", {owner, name});
    return true;
}

Json scalarProperty(const YYTK::RValue& owner, const char* name) {
    YYTK::RValue value;
    Json converted;
    return property(owner, name, value) && scalar(value, converted) ? converted : Json(nullptr);
}

Json identifiedValue(const YYTK::RValue& value) {
    Json direct;
    scalar(value, direct);
    return {{"value", direct}, {"id", scalarProperty(value, "id")}};
}

Json stageEntry(const YYTK::RValue& entry) {
    Json result = Json::object();
    for (const auto* field : {"stageIDName", "stageSprite", "stageType", "stage", "id", "name", "unlocked"})
        result[field] = scalarProperty(entry, field);
    YYTK::RValue room;
    result["room"] = nullptr;
    result["room_name"] = nullptr;
    if (property(entry, "room", room) &&
        (room.m_Kind == YYTK::VALUE_REF || room.m_Kind == YYTK::VALUE_INT32 ||
         room.m_Kind == YYTK::VALUE_INT64 || room.m_Kind == YYTK::VALUE_REAL)) {
        const int id = room.ToInt32();
        result["room"] = id;
        if (id >= 0 && g_ModuleInterface->CallBuiltin("room_exists", {id}).ToBoolean())
            result["room_name"] = std::string(g_ModuleInterface->CallBuiltin("room_get_name", {id}).ToString());
    }
    return result;
}

bool findSelector(YYTK::RValue& selector) {
    if (g_ModuleInterface->CallBuiltin("instance_number", {objCharSelectIndex}).ToInt32() != 1) return false;
    selector = g_ModuleInterface->CallBuiltin("instance_find", {objCharSelectIndex, 0});
    return g_ModuleInterface->CallBuiltin("instance_exists", {selector}).ToBoolean();
}

Json selectorState() {
    YYTK::RValue selector;
    if (!findSelector(selector)) return nullptr;
    Json data = {{"id", scalarProperty(selector, "id")}, {"menu_kind", menuKind()}};
    for (const auto* field : {"canControl", "selectingGen", "selectingChar", "modeOption", "selectedStage",
            "choseOutfit", "outfitSelect", "readyToGo", "showingStages", "stage", "stageType", "randomSelect",
            "activateRandom", "prepSelect", "supportSelect", "foodOption"})
        data[field] = scalarProperty(selector, field);
    YYTK::RValue selected, info;
    data["selected_character"] = property(selector, "selectedCharacter", selected) ? identifiedValue(selected) : Json(nullptr);
    data["character_info_id"] = property(selector, "characterInfo", info) ? scalarProperty(info, "id") : Json(nullptr);
    YYTK::RValue generations;
    data["characters_by_gen"] = Json::array();
    if (property(selector, "charListByGen", generations) &&
        g_ModuleInterface->CallBuiltin("is_array", {generations}).ToBoolean()) {
        const int total = g_ModuleInterface->CallBuiltin("array_length", {generations}).ToInt32();
        data["generation_total"] = total;
        data["generation_cap"] = 8;
        for (int gen = 0; gen < total && gen < 8; ++gen) {
            const auto row = generations[gen];
            if (!g_ModuleInterface->CallBuiltin("is_array", {row}).ToBoolean()) continue;
            const int rowLength = g_ModuleInterface->CallBuiltin("array_length", {row}).ToInt32();
            Json characters = Json::array();
            for (int index = 0; index < rowLength && index < 8; ++index)
                characters.push_back({{"index", index}, {"character", identifiedValue(row[index])}});
            data["characters_by_gen"].push_back({{"gen_index", gen}, {"total", rowLength},
                {"character_cap", 8}, {"characters", characters}});
        }
    }
    for (const auto* name : {"availableStages", "availableTimeStages", "availableHouseStages", "availableDungeonStages"}) {
        YYTK::RValue stages;
        if (!property(selector, name, stages) || !g_ModuleInterface->CallBuiltin("is_array", {stages}).ToBoolean()) continue;
        const int total = g_ModuleInterface->CallBuiltin("array_length", {stages}).ToInt32();
        Json entries = Json::array();
        for (int index = 0; index < total && index < 16; ++index)
            entries.push_back({{"index", index}, {"metadata", stageEntry(stages[index])}});
        Json selectedEntry = nullptr;
        if (data["selectedStage"].is_number()) {
            const auto index = data["selectedStage"].get<double>();
            if (std::isfinite(index) && index >= 0 && index < total && std::floor(index) == index)
                selectedEntry = stageEntry(stages[static_cast<int>(index)]);
        }
        data[name] = {{"total", total}, {"cap", 16}, {"entries", entries}, {"selected_entry", selectedEntry}};
    }
    return data;
}

bool liveLobbySeat() {
    if (!hasConnected || !atTitle() || menuKind() != "lobby" ||
        (!isHost && !hasObtainedClientID) || lobbyPlayerDataMap.find(clientID) == lobbyPlayerDataMap.end()) return false;
    if (!isHost) {
        sockaddr_in peer{};
        return socketAddress(serverSocket, true, peer) && peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK);
    }
    if (clientSocketMap.empty()) return false;
    for (const auto& entry : clientSocketMap) {
        sockaddr_in peer{};
        if (!socketAddress(entry.second, true, peer) || peer.sin_addr.s_addr != htonl(INADDR_LOOPBACK)) return false;
    }
    return true;
}

Json lobbyAction(const std::string& verb) {
    if (!liveLobbySeat()) return {{"status", "rejected"}, {"error", "not_live_lan_lobby"}};
    const auto own = lobbyPlayerDataMap.find(clientID);
    if (verb == "ollie_merch_lobby") {
        const auto characters = g_ModuleInterface->CallBuiltin("variable_global_get", {"characterData"});
        if (!g_ModuleInterface->CallBuiltin("ds_map_exists", {characters, "ollie"}).ToBoolean())
            return {{"status", "rejected"}, {"error", "ollie_character_missing"}};
        own->second.charName = "ollie";
        return {{"status", "accepted"}, {"fixture_character", "ollie"}};
    }
    if (verb == "reward_repro_lobby" || verb == "startup_repro_lobby" ||
        verb == "guest_night_lobby" || verb == "guest_pekora_lobby") {
        const bool guestHotfix = verb == "guest_night_lobby" || verb == "guest_pekora_lobby";
        const char* character = guestHotfix ? (isHost ? "ina" : "pekora") :
            verb == "startup_repro_lobby" ? (isHost ? "reine" : "ayame") : (isHost ? "sana" : "flare");
        const auto characters = g_ModuleInterface->CallBuiltin("variable_global_get", {"characterData"});
        if (!g_ModuleInterface->CallBuiltin("ds_map_exists", {characters, character}).ToBoolean())
            return {{"status", "rejected"}, {"error", "repro_character_missing"}};
        own->second.charName = character;
        if (isHost) {
            const char* stage = verb == "guest_night_lobby" ? "rm_GrassPlains_Night" : "rm_IDArena";
            curSelectedMap = g_ModuleInterface->CallBuiltin("asset_get_index", {stage}).ToInt32();
            curSelectedGameMode = 0;
            hasSelectedMap = curSelectedMap >= 0;
            g_ModuleInterface->CallBuiltin("variable_global_set", {"playingStage", curSelectedMap});
            g_ModuleInterface->CallBuiltin("variable_global_set", {"gameMode", 0.0});
        }
        return {{"status", "accepted"}, {"fixture_character", character}, {"fixture_stage", isHost ? curSelectedMap : -1}};
    }
    if (verb == "ready") {
        if (own->second.charName.empty()) return {{"status", "rejected"}, {"error", "character_not_selected"}};
        clickLobbyReady();
        return {{"status", "accepted"}, {"ready", static_cast<int>(own->second.isReady)}};
    }
    if (g_ModuleInterface->CallBuiltin("instance_number", {objCharSelectIndex}).ToInt32() != 0)
        return {{"status", "rejected"}, {"error", "selector_already_present"}};
    if (verb == "open_character") {
        clickLobbyChooseCharacter();
        return {{"status", "accepted"}};
    }
    if (!isHost || own->second.charName.empty())
        return {{"status", "rejected"}, {"error", "host_character_required"}};
    const auto characterData = g_ModuleInterface->CallBuiltin("variable_global_get", {"characterData"});
    if (!g_ModuleInterface->CallBuiltin("ds_map_exists", {characterData, own->second.charName.c_str()}).ToBoolean())
        return {{"status", "rejected"}, {"error", "host_character_data_missing"}};
    if (verb == "open_stage") {
        clickLobbySelectMap();
        return {{"status", "accepted"}};
    }
    if (verb != "start_stage") return {{"status", "rejected"}, {"error", "unknown_lobby_action"}};
    if (!hasSelectedMap || curSelectedMap < 0 || (curSelectedGameMode != 0 && curSelectedGameMode != 1) ||
        !g_ModuleInterface->CallBuiltin("room_exists", {curSelectedMap}).ToBoolean() ||
        lobbyPlayerDataMap.size() < 2 || clientSocketMap.size() + 1 != lobbyPlayerDataMap.size())
        return {{"status", "rejected"}, {"error", "selected_stage_or_party_not_ready"}};
    for (const auto& player : lobbyPlayerDataMap) {
        if (player.second.charName.empty() || !player.second.isReady ||
            !g_ModuleInterface->CallBuiltin("ds_map_exists", {characterData, player.second.charName.c_str()}).ToBoolean() ||
            (player.first != 0 && clientSocketMap.find(player.first) == clientSocketMap.end()))
            return {{"status", "rejected"}, {"error", "player_character_or_readiness_missing"}};
    }
    if (g_ModuleInterface->CallBuiltin("variable_global_get", {"gameMode"}).ToInt32() != curSelectedGameMode ||
        g_ModuleInterface->CallBuiltin("variable_global_get", {"playingStage"}).ToInt32() != curSelectedMap ||
        g_ModuleInterface->CallBuiltin("variable_global_get", {"holoHouseMode"}).ToBoolean() ||
        !lobbyMenuLobbyStart || !lobbyMenuLobbyStart->isVisible)
        return {{"status", "rejected"}, {"error", "normal_start_button_not_available"}};
    const Json details = {{"status", "accepted"}, {"selected_room", curSelectedMap},
        {"selected_room_name", std::string(g_ModuleInterface->CallBuiltin("room_get_name", {curSelectedMap}).ToString())},
        {"mode", curSelectedGameMode}};
    // Only the host invokes the existing Start handler. Guests enter solely from
    // the actual original room message; no test command changes their rooms.
    clickLobbyStart();
    return details;
}

Json selectorAction(const std::string& verb) {
    const auto menu = menuKind();
    YYTK::RValue selector;
    if (!hasConnected || !atTitle() || (menu != "character" && menu != "stage") ||
        (menu == "stage" && !isHost) || !findSelector(selector))
        return {{"status", "rejected"}, {"error", "normal_selector_not_active"}};
    YYTK::RValue control;
    if (!property(selector, "canControl", control) || !control.ToBoolean())
        return {{"status", "rejected"}, {"error", "selector_cannot_control_yet"}};
    const char* name = verb == "selector_select" ? "Select" : verb == "selector_left" ? "Left" :
        verb == "selector_right" ? "Right" : verb == "selector_up" ? "Up" : verb == "selector_down" ? "Down" : nullptr;
    YYTK::RValue method;
    if (!name || !property(selector, name, method) || !g_ModuleInterface->CallBuiltin("is_method", {method}).ToBoolean())
        return {{"status", "rejected"}, {"error", "normal_selector_method_unavailable"}};
    const auto before = selectorState();
    const auto args = g_ModuleInterface->CallBuiltin("array_create", {0});
    g_ModuleInterface->CallBuiltin("method_call", {method, args});
    return {{"status", "accepted"}, {"method", name}, {"selector_before", before},
            {"selector_after", selectorState()}, {"menu_after", menuKind()}};
}

Json stageMenuState() {
    if (atTitle() || !hasConnected || objPlayerManagerIndex < 0 ||
        g_ModuleInterface->CallBuiltin("instance_number", {objPlayerManagerIndex}).ToInt32() != 1) return nullptr;
    const auto manager = g_ModuleInterface->CallBuiltin("instance_find", {objPlayerManagerIndex, 0});
    Json state = Json::object();
    for (const auto* field : {"paused", "canControl", "pauseOption", "quitConfirm", "quitOption", "perksMenu",
            "leveled", "gotBox", "gotAnvil", "gotGoldenAnvil", "gotSticker", "gameOvered", "gameWon", "gameOverTime",
            "boxOpenned", "boxAnimState", "boxItemAmount", "boxCoinGain", "boxCoinRate", "currentBoxItem", "superBox",
            "stickerOption", "stickerAction", "stickerActionSelected", "usedAnvil", "collabDone"})
        state[field] = scalarProperty(manager, field);
    if (state["gotBox"] == true || (state["gotBox"].is_number() && state["gotBox"] != 0)) {
        const auto offers = getInstanceVariable(manager, GML_randomWeapon);
        if (offers.m_Kind == YYTK::VALUE_ARRAY && state["boxItemAmount"].is_number()) {
            state["box_offers"] = Json::array();
            const int count = (std::min)(g_ModuleInterface->CallBuiltin("array_length", {offers}).ToInt32(),
                std::clamp(state["boxItemAmount"].get<int>(), 0, 3));
            for (int index = 0; index < count; ++index) {
                const auto option = offers[index];
                if (option.m_Kind != YYTK::VALUE_OBJECT) break;
                Json offer = Json::object();
                for (const auto* field : {"optionID", "optionName", "optionType", "optionIcon"})
                    offer[field] = scalarProperty(option, field);
                const auto icon = getInstanceVariable(option, GML_optionIcon);
                if (icon.m_Kind == YYTK::VALUE_REF) offer["optionIcon"] = icon.ToInt32();
                const auto description = getInstanceVariable(option, GML_optionDescription);
                offer["description"] = Json::array();
                if (description.m_Kind == YYTK::VALUE_STRING) {
                    offer["description"].push_back(description.ToString());
                } else if (description.m_Kind == YYTK::VALUE_ARRAY) {
                    const int lines = (std::min)(g_ModuleInterface->CallBuiltin("array_length", {description}).ToInt32(), 16);
                    for (int line = 0; line < lines; ++line) {
                        if (description[line].m_Kind == YYTK::VALUE_STRING)
                            offer["description"].push_back(description[line].ToString());
                    }
                }
                state["box_offers"].push_back(std::move(offer));
            }
        }
    }
    return state;
}

Json stageMenuAction(const std::string& verb) {
    const auto before = stageMenuState();
    if (!isHost || before.is_null()) return {{"status", "rejected"}, {"error", "no_host_stage_manager"}};
    const auto active = [&](const char* name) { const auto v = before[name];
        return v == true || (v.is_number() && v.get<double>() != 0); };
    if (!active("canControl")) return {{"status", "rejected"}, {"error", "stage_menu_not_controllable"}};
    for (const auto* field : {"leveled", "gotBox", "gotAnvil", "gotGoldenAnvil", "gotSticker", "gameOvered", "gameWon"})
        if (active(field)) return {{"status", "rejected"}, {"error", "stage_has_other_interaction"}};
    const char* name = nullptr;
    if (verb == "pause_stage" && !active("paused")) name = "PlayerPause";
    if (verb == "pause_down" && active("paused") && !active("quitConfirm")) name = "SelectDown";
    if (verb == "pause_back" && active("paused") && !active("quitConfirm") && !active("perksMenu")) name = "ReturnMenu";
    if (verb == "pause_confirm" && active("paused") &&
        ((active("quitConfirm") && before["quitOption"] == 0) ||
         (!active("quitConfirm") && before["pauseOption"] == 5))) name = "Confirmed";
    if (!name) return {{"status", "rejected"}, {"error", "unexpected_pause_menu_state"}, {"before", before}};
    const auto manager = g_ModuleInterface->CallBuiltin("instance_find", {objPlayerManagerIndex, 0});
    YYTK::RValue method;
    if (!property(manager, name, method) || !g_ModuleInterface->CallBuiltin("is_method", {method}).ToBoolean())
        return {{"status", "rejected"}, {"error", "normal_stage_method_missing"}, {"method", name}};
    g_ModuleInterface->CallBuiltin("method_call", {method, g_ModuleInterface->CallBuiltin("array_create", {0})});
    return {{"status", "accepted"}, {"method", name}, {"before", before}, {"after", stageMenuState()}};
}

bool activeFlag(const Json& data, const char* name) {
    const auto found = data.find(name);
    return found != data.end() && (*found == true || (found->is_number() && found->get<double>() != 0));
}

Json levelUpArity() {
    // Read the runner's own script metadata rather than inferring arity from
    // our Before/After wrappers, which do not need to inspect the arguments.
    // YYC scripts may have no interpreter CCode metadata. Test-only callers
    // then invoke the known bound method with an explicitly logged empty array;
    // actual resulting menu/ability/death state must establish success.
    PVOID routine = nullptr;
    if (!Aurie::AurieSuccess(g_ModuleInterface->GetNamedRoutinePointer(
        "gml_Script_LevelUp@gml_Object_obj_PlayerManager_Create_0", &routine)) || !routine)
        return {{"status", "unavailable"}, {"reason", "named_script_metadata_missing"}};
    const auto* script = static_cast<YYTK::CScript*>(routine);
    if (!script->m_Code) return {{"status", "unavailable"}, {"reason", "code_metadata_missing"}};
    const int count = script->m_Code->m_ArgsCount;
    if (count < 0 || count > 64) return {{"status", "unavailable"}, {"reason", "unsupported_argument_count"}};
    return {{"status", "observed"}, {"argument_count", count}};
}

Json upgradeState() {
    if (atTitle() || !hasConnected || objPlayerManagerIndex < 0 ||
        g_ModuleInterface->CallBuiltin("instance_number", {objPlayerManagerIndex}).ToInt32() != 1) return nullptr;
    const auto manager = g_ModuleInterface->CallBuiltin("instance_find", {objPlayerManagerIndex, 0});
    Json data = {{"options", Json::array()}, {"option_cap", 4}, {"level_up_arity", levelUpArity()}};
    for (const auto* name : {"paused", "leveled", "canControl", "controlsFree", "levelOptionSelect",
            "eliminateMode", "eliminatedThisLevel", "holdMode", "collabListShowing", "collabListSelected",
            "gotBox", "gotAnvil", "gotGoldenAnvil", "gotSticker", "gameOvered", "gameWon", "quitConfirm"})
        data[name] = scalarProperty(manager, name);
    YYTK::RValue options;
    data["options_available"] = property(manager, "options", options) &&
        g_ModuleInterface->CallBuiltin("is_array", {options}).ToBoolean();
    if (data["options_available"] == true) {
        const int count = g_ModuleInterface->CallBuiltin("array_length", {options}).ToInt32();
        data["option_total"] = count;
        for (int index = 0; index < count && index < 4; ++index) {
            Json option = {{"index", index}};
            for (const auto* name : {"optionType", "optionID", "optionName", "attackID", "optionIcon"})
                option[name] = scalarProperty(options[index], name);
            data["options"].push_back(std::move(option));
        }
    }
    return data;
}

bool nativeUpgradeOption(const Json& before, int index) {
    if (index < 0 || index > 3 || !before.contains("options") ||
        before["options"].size() <= static_cast<size_t>(index)) return false;
    const auto& option = before["options"][index];
    return option["optionName"].is_string() && !option["optionName"].get<std::string>().empty() &&
        option["optionType"].is_string() && !option["optionType"].get<std::string>().empty();
}

bool fixtureNumber(const YYTK::RValue& owner, const char* name, double& output);
Json upgradeAction(const std::string& verb) {
    const auto before = upgradeState();
    if (before.is_null() || !activeFlag(before, "canControl"))
        return {{"status", "rejected"}, {"error", "upgrade_manager_not_controllable"}, {"before", before}};
    const auto manager = g_ModuleInterface->CallBuiltin("instance_find", {objPlayerManagerIndex, 0});
    for (const auto* field : {"gotBox", "gotAnvil", "gotGoldenAnvil", "gotSticker", "gameOvered", "gameWon", "quitConfirm"})
        if (activeFlag(before, field)) return {{"status", "rejected"}, {"error", "other_native_interaction_active"}};
    const char* name = nullptr;
    if (verb == "upgrade_fixture" || verb == "upgrade_next_fixture" || verb == "upgrade_repeat_fixture") {
        if (!isHost || playerMap.size() < 2 || playerMap.find(0) == playerMap.end() || curPlayerID != 0 ||
            activeFlag(before, "paused") || activeFlag(before, "leveled"))
            return {{"status", "rejected"}, {"error", "fixture_requires_live_unpaused_host_party"}, {"before", before}};
        if (!g_ModuleInterface->CallBuiltin("variable_global_exists", {"experience"}).ToBoolean())
            return {{"status","rejected"},{"error","native_experience_missing"}};
        const auto experience=g_ModuleInterface->CallBuiltin("variable_global_get", {"experience"});
        const double previous=experience.ToDouble();
        if (!std::isfinite(previous) || previous<0 || previous>1000000)
            return {{"status","rejected"},{"error","native_experience_unsupported"}};
        // Let the native XP/level caller open every player's menu; calling
        // LevelUp alone only generates options and omits that caller's state.
        double threshold=0;
        if (!fixtureNumber(manager,"toNextLevel",threshold) || threshold<=0 || threshold>1000000)
            return {{"status","rejected"},{"error","native_level_threshold_unsupported"}};
        const auto host=playerMap.find(0);
        const auto expObject=g_ModuleInterface->CallBuiltin("asset_get_index",{"obj_EXP"});
        const bool repeatedLevel = verb == "upgrade_repeat_fixture";
        const bool followingLevel = verb == "upgrade_next_fixture";
        if (host == playerMap.end() || expObject.ToInt32() < 0)
            return {{"status","rejected"},{"error","experience_object_unavailable"}};
        const bool needsOrb = g_ModuleInterface->CallBuiltin("instance_number", {expObject}).ToInt32() < 1;
        if (needsOrb && !repeatedLevel)
            return {{"status","rejected"},{"error","requires_native_dropped_experience"}};
        YYTK::RValue orb;
        if (needsOrb) {
            // The native Create event compares expVal immediately.
            YYTK::RValue initial;
            g_RunnerInterface.StructCreate(&initial);
            g_ModuleInterface->CallBuiltin("variable_struct_set", {initial, "expVal", 1.0});
            orb = g_ModuleInterface->CallBuiltin("instance_create_depth", {
                g_ModuleInterface->CallBuiltin("variable_instance_get", {host->second, "x"}),
                g_ModuleInterface->CallBuiltin("variable_instance_get", {host->second, "y"}), 0, expObject, initial});
        } else {
            orb = g_ModuleInterface->CallBuiltin("instance_find", {expObject, 0});
        }
        const double prepared = repeatedLevel ? previous + threshold + 1.0 :
            (std::max)(previous, threshold * (followingLevel ? 2.0 : 1.0) + 1.0);
        g_ModuleInterface->CallBuiltin("variable_global_set", {"experience",prepared});
        for (const auto* name:{"x","y"}) g_ModuleInterface->CallBuiltin("variable_instance_set",{orb,name,
            g_ModuleInterface->CallBuiltin("variable_instance_get",{host->second,name})});
        g_ModuleInterface->CallBuiltin("variable_instance_set",{host->second,"invincible",true});
        g_ModuleInterface->CallBuiltin("variable_instance_set",{host->second,"framesInvincible",900.0});
        if (followingLevel || repeatedLevel)
            for (const auto& actor : playerMap)
                g_ModuleInterface->CallBuiltin("variable_instance_set", {actor.second, "currentHP",
                    g_ModuleInterface->CallBuiltin("variable_instance_get", {actor.second, "HP"})});
        return {{"status","accepted"},{"fixture_mutations",{{"global_experience_before",previous},
            {"global_experience_after",prepared},{"native_threshold",threshold},
            {"restore_fixture_party_hp", followingLevel || repeatedLevel},
            {"orb_created_by_fixture", needsOrb},
            {"orb_at_survivor",g_ModuleInterface->CallBuiltin("variable_instance_get",{orb,"id"}).ToInt32()},
            {"survivor_only_protection_frames",900}}},{"native_levelup_requires_observation",true}};
    } else {
        if (!activeFlag(before, "paused") || !activeFlag(before, "leveled") || !activeFlag(before, "controlsFree"))
            return {{"status", "rejected"}, {"error", "native_upgrade_menu_not_ready"}, {"before", before}};
        for (const auto* flag : {"eliminateMode", "holdMode", "collabListShowing", "collabListSelected"}) {
            const auto& value = before[flag];
            if ((!value.is_boolean() && !value.is_number()) || activeFlag(before, flag))
                return {{"status", "rejected"}, {"error", "upgrade_special_mode_active_or_unknown"}, {"flag", flag}};
        }
        const auto& cursor = before["levelOptionSelect"];
        if (!cursor.is_number() || !std::isfinite(cursor.get<double>()) ||
            std::floor(cursor.get<double>()) != cursor.get<double>() || cursor.get<double>() < 0 || cursor.get<double>() > 3)
            return {{"status", "rejected"}, {"error", "native_upgrade_cursor_not_option_0_to_3"}, {"before", before}};
        const int index = cursor.get<int>();
        if (!nativeUpgradeOption(before, index)) return {{"status", "rejected"}, {"error", "native_upgrade_option_empty"}};
        if (verb == "upgrade_hold_fixture") {
            if (isHost || before["options"][index]["optionType"] == "Consumable")
                return {{"status", "rejected"}, {"error", "requires_guest_holdable_option"}, {"before", before}};
            YYTK::RValue confirm;
            if (!property(manager, "Confirmed", confirm) || !g_ModuleInterface->CallBuiltin("is_method", {confirm}).ToBoolean())
                return {{"status", "rejected"}, {"error", "native_upgrade_method_missing"}};
            // Give this disposable profile one use, then let the native
            // confirmation create its held option and the hook send it.
            g_ModuleInterface->CallBuiltin("variable_global_set", {"holdTimes", 1.0});
            setInstanceVariable(manager, GML_holdMode, true);
            g_ModuleInterface->CallBuiltin("method_call", {confirm, g_ModuleInterface->CallBuiltin("array_create", {0})});
            const auto held = g_ModuleInterface->CallBuiltin("variable_global_get", {"holdingOption"});
            return {{"status", "accepted"}, {"before", before}, {"after", upgradeState()},
                {"held_id", scalarProperty(held, "optionID")}, {"fixture_mutations", {{"holdTimes", 1}, {"holdMode", true}}}};
        } else if (verb == "upgrade_down" || verb == "upgrade_up") {
            const int next = index + (verb == "upgrade_down" ? 1 : -1);
            if (!nativeUpgradeOption(before, next))
                return {{"status", "rejected"}, {"error", "next_native_upgrade_option_not_available"}};
            name = verb == "upgrade_down" ? "SelectDown" : "SelectUp";
        } else if (verb == "upgrade_select") name = "Confirmed";
    }
    YYTK::RValue method;
    if (!name || !property(manager, name, method) || !g_ModuleInterface->CallBuiltin("is_method", {method}).ToBoolean())
        return {{"status", "rejected"}, {"error", "native_upgrade_method_missing"}};
    // Use native generation/navigation/confirmation, including the guest's
    // ordinary choice packet. Never fill options, queues, levels or indexes.
    g_ModuleInterface->CallBuiltin("method_call", {method, g_ModuleInterface->CallBuiltin("array_create", {0})});
    return {{"status", "accepted"}, {"method", name}, {"before", before}, {"after", upgradeState()},
        {"arguments_supplied", 0}, {"fixture_call", "known_bound_method_called_with_empty_argument_array"},
        {"arity", verb == "upgrade_fixture" ? before["level_up_arity"] : Json({{"status", "unavailable"}, {"reason", "navigation_method_not_queried"}})},
        {"arity_unavailable_allowed_in_test_fixture", verb != "upgrade_fixture" || before["level_up_arity"].value("status", "") != "observed"},
        {"native_result_requires_observation", true}};
}

Json boundMethodArity(const YYTK::RValue& method) {
    PVOID lookup = nullptr;
    if (!Aurie::AurieSuccess(g_ModuleInterface->GetNamedRoutinePointer("method_get_index", &lookup)) || !lookup)
        return {{"status", "unavailable"}, {"reason", "method_index_lookup_missing"}};
    const auto index = g_ModuleInterface->CallBuiltin("method_get_index", {method});
    if (index.m_Kind != YYTK::VALUE_REAL && index.m_Kind != YYTK::VALUE_INT32 &&
        index.m_Kind != YYTK::VALUE_INT64 && index.m_Kind != YYTK::VALUE_REF)
        return {{"status", "unavailable"}, {"reason", "method_index_not_numeric"}};
    const int scriptIndex = index.ToInt32();
    YYTK::CScript* script = nullptr;
    if (scriptIndex < 0 || !Aurie::AurieSuccess(g_ModuleInterface->GetScriptData(
        scriptIndex >= 100000 ? scriptIndex - 100000 : scriptIndex, script)) || !script || !script->m_Code)
        return {{"status", "unavailable"}, {"reason", "bound_code_metadata_missing"}, {"script_index", scriptIndex}};
    const int arguments = script->m_Code->m_ArgsCount;
    if (arguments < 0 || arguments > 64)
        return {{"status", "unavailable"}, {"reason", "unsupported_argument_count"}, {"script_index", scriptIndex}};
    return {{"status", "observed"}, {"script_index", scriptIndex}, {"argument_count", arguments}};
}

bool genuineStageParty() {
    if (!hasConnected || atTitle() || playerMap.size() != 2 || lobbyPlayerDataMap.size() != 2 ||
        playerMap.find(0) == playerMap.end()) return false;
    for (const auto& actor : playerMap)
        if (lobbyPlayerDataMap.find(actor.first) == lobbyPlayerDataMap.end() ||
            !g_ModuleInterface->CallBuiltin("instance_exists", {actor.second}).ToBoolean()) return false;
    sockaddr_in peer{};
    if (isHost) {
        if (clientID != 0 || clientSocketMap.size() != 1) return false;
        const auto& remote = *clientSocketMap.begin();
        return remote.first != 0 && playerMap.find(remote.first) != playerMap.end() &&
            socketAddress(remote.second, true, peer) && peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK);
    }
    return hasObtainedClientID && clientID > 0 && playerMap.find(clientID) != playerMap.end() &&
        socketAddress(serverSocket, true, peer) && peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK);
}

bool fixtureNumber(const YYTK::RValue& owner, const char* name, double& output) {
    YYTK::RValue value;
    if (!property(owner, name, value) || (value.m_Kind != YYTK::VALUE_REAL &&
        value.m_Kind != YYTK::VALUE_INT32 && value.m_Kind != YYTK::VALUE_INT64)) return false;
    output = value.ToDouble();
    return std::isfinite(output);
}

Json pickupViewState() {
    const auto object = g_ModuleInterface->CallBuiltin("asset_get_index", {"obj_PickUpable"});
    const int count = g_ModuleInterface->CallBuiltin("instance_number", {object}).ToInt32();
    Json entries = Json::array();
    for (int index = 0; index < (std::min)(count, 64); ++index) {
        const auto pickup = g_ModuleInterface->CallBuiltin("instance_find", {object, index});
        Json row = Json::object();
        for (const auto* name : {"id", "x", "y", "sprite_index", "image_index", "visible",
                "image_alpha", "depth", "isInView", "createdTime", "spritePlaybackSpeed"})
            row[name] = scalarProperty(pickup, name);
        for (const auto* name : {"id", "sprite_index"}) {
            RValue value;
            if (property(pickup, name, value) && value.m_Kind == VALUE_REF) row[name] = value.ToInt32();
        }
        entries.push_back(std::move(row));
    }
    return {{"count", count}, {"entries", entries}, {"registered_host_pickups", pickupableToIDMap.size()}};
}

Json guestPickupWithoutMetadataFixture() {
    if (isHost || !genuineStageParty() || IsWaitingForParty())
        return {{"status", "rejected"}, {"error", "requires_live_guest_stage"}};
    const auto actor = playerMap.at(clientID);
    RValue initial;
    g_RunnerInterface.StructCreate(&initial);
    g_ModuleInterface->CallBuiltin("variable_struct_set", {initial, "expVal", 1.0});
    const auto object = g_ModuleInterface->CallBuiltin("asset_get_index", {"obj_EXP"});
    auto pickup = g_ModuleInterface->CallBuiltin("instance_create_depth", {
        getInstanceVariable(actor, GML_x).ToDouble() + 96.0,
        getInstanceVariable(actor, GML_y), 0.0, object, initial});
    // EXP with zero value can remove itself during its native Create event.
    // The parent uses the same intercepted Step and leaves animation metadata unset.
    if (!g_ModuleInterface->CallBuiltin("instance_exists", {pickup}).ToBoolean())
        pickup = g_ModuleInterface->CallBuiltin("instance_create_depth", {
            getInstanceVariable(actor, GML_x).ToDouble() + 96.0,
            getInstanceVariable(actor, GML_y), 0.0, objPickupableIndex});
    return {{"status", "accepted"}, {"id", scalarProperty(pickup, "id")},
        {"createdTime", scalarProperty(pickup, "createdTime")},
        {"spritePlaybackSpeed", scalarProperty(pickup, "spritePlaybackSpeed")}};
}

Json guestBuffPickupFixture() {
    if (isHost || !genuineStageParty() || IsWaitingForParty())
        return {{"status", "rejected"}, {"error", "requires_live_guest_stage"}};
    const auto menu = stageMenuState();
    if (menu.is_null() || activeFlag(menu, "paused"))
        return {{"status", "rejected"}, {"error", "requires_unpaused_stage"}};
    const auto actor = playerMap.at(clientID);
    RValue buffs, pickup, apply;
    if (!property(actor, "buffs", buffs) || !g_ModuleInterface->CallBuiltin("is_struct", {buffs}).ToBoolean() ||
        !property(actor, "OnPickUp", pickup) || !g_ModuleInterface->CallBuiltin("is_method", {pickup}).ToBoolean())
        return {{"status", "rejected"}, {"error", "guest_pickup_or_buff_state_missing"}};
    const auto controller = g_ModuleInterface->CallBuiltin("instance_find", {objAttackControllerIndex, 0});
    if (!property(controller, "ApplyBuff", apply) || !g_ModuleInterface->CallBuiltin("is_method", {apply}).ToBoolean())
        return {{"status", "rejected"}, {"error", "native_apply_buff_missing"}};
    RValue previous;
    const bool hadPrevious = property(buffs, "Gambler", previous);
    if (hadPrevious) g_ModuleInterface->CallBuiltin("variable_global_set", {"coopTestPreviousBuff", previous});
    RValue displayBuff, displayConfig;
    g_RunnerInterface.StructCreate(&displayBuff);
    g_RunnerInterface.StructCreate(&displayConfig);
    g_ModuleInterface->CallBuiltin("variable_struct_set", {displayConfig, "stacks", 1.0});
    g_ModuleInterface->CallBuiltin("variable_struct_set", {displayBuff, "timer", 120.0});
    g_ModuleInterface->CallBuiltin("variable_struct_set", {displayBuff, "config", displayConfig});
    g_ModuleInterface->CallBuiltin("variable_struct_set", {buffs, "Gambler", displayBuff});
    // Alarm 9 passes this exact tuple after receiving money. A real Gambler
    // perk must already be present for its native OnPickUp callback to run.
    const auto pickupArgs = g_ModuleInterface->CallBuiltin("array_create", {3});
    g_ModuleInterface->CallBuiltin("array_set", {pickupArgs, 0, actor});
    g_ModuleInterface->CallBuiltin("array_set", {pickupArgs, 1, "HoloCoin"});
    g_ModuleInterface->CallBuiltin("array_set", {pickupArgs, 2, false});
    const auto before = TestGuestBuffSkipCount();
    g_ModuleInterface->CallBuiltin("method_call", {pickup, pickupArgs});
    const auto afterPickup = TestGuestBuffSkipCount();
    // Exercise the guard even when random level-up choices have not offered
    // Gambler. Keep this separate from the native pickup observation.
    const auto applyArgs = g_ModuleInterface->CallBuiltin("array_create", {4});
    g_ModuleInterface->CallBuiltin("array_set", {applyArgs, 0, actor});
    g_ModuleInterface->CallBuiltin("array_set", {applyArgs, 1, "Gambler"});
    g_ModuleInterface->CallBuiltin("array_set", {applyArgs, 2, displayConfig});
    g_ModuleInterface->CallBuiltin("array_set", {applyArgs, 3, 120.0});
    g_ModuleInterface->CallBuiltin("method_call", {apply, applyArgs});
    const auto afterDirect = TestGuestBuffSkipCount();
    const bool unchanged = scalarProperty(displayBuff, "timer") == 120.0 &&
        scalarProperty(displayConfig, "stacks") == 1.0 &&
        !g_ModuleInterface->CallBuiltin("variable_struct_exists", {displayConfig, "Callback"}).ToBoolean();
    if (hadPrevious) g_ModuleInterface->CallBuiltin("variable_struct_set", {buffs, "Gambler", previous});
    else g_ModuleInterface->CallBuiltin("variable_struct_remove", {buffs, "Gambler"});
    if (hadPrevious) g_ModuleInterface->CallBuiltin("variable_global_set", {"coopTestPreviousBuff", 0.0});
    return {{"status", unchanged && afterDirect == afterPickup + 1 ? "accepted" : "rejected"},
        {"pickup_method", "OnPickUp"}, {"pickup_arguments", {"local_actor", "HoloCoin", false}},
        {"pickup_buff_calls_skipped", afterPickup - before}, {"direct_buff_calls_skipped", afterDirect - afterPickup},
        {"display_replica_unchanged", unchanged}, {"fixture_buff_restored", true}};
}

Json fixtureFields(const YYTK::RValue& actor) {
    Json fields = Json::object();
    for (const auto* name : {"currentHP", "HP", "specialMeter", "specUnlock"})
        fields[name] = scalarProperty(actor, name);
    return fields;
}

int fixtureAnvilId = -1;
double fixtureGoldenAnvilX = 0;
int fixtureMerchId = -1;

Json merchFixtureState() {
    if (!hasConnected || !isHost || atTitle()) return nullptr;
    Json players = Json::array();
    for (const auto& [id, actor] : playerMap) {
        const auto scripts = getInstanceVariable(actor, GML_scripts);
        RValue skill, config, heal;
        bool available = property(scripts, "SimpOfAllTime", skill) &&
            property(skill, "config", config) && property(config, "healArray", heal) &&
            heal.m_Kind == VALUE_ARRAY;
        const auto buffs = getInstanceVariable(actor, GML_buffs);
        RValue buff;
        const bool hasBuff = property(buffs, "SimpOfAllTime", buff);
        players.push_back({{"player_id", id}, {"has_merch_skill", available},
            {"hp", scalarProperty(actor, "currentHP")}, {"max_hp", scalarProperty(actor, "HP")},
            {"merch_buff", hasBuff}, {"merch_buff_timer", hasBuff ? scalarProperty(buff, "timer") : Json(nullptr)},
            {"heal_array_size", available ? g_ModuleInterface->CallBuiltin("array_length", {heal}).ToInt32() : 0}});
    }
    const bool exists = fixtureMerchId >= 0 &&
        g_ModuleInterface->CallBuiltin("instance_exists", {fixtureMerchId}).ToBoolean();
    Json merch = {{"exists", exists}, {"id", fixtureMerchId}};
    if (exists) {
        for (const auto* field : {"picked", "pickable", "x", "y"})
            merch[field] = scalarProperty(RValue(fixtureMerchId), field);
        const auto collector = g_ModuleInterface->CallBuiltin("variable_instance_get", {fixtureMerchId, "player"});
        if (collector.m_Kind == VALUE_REF || collector.m_Kind == VALUE_OBJECT)
            merch["collector_player_id"] = getPlayerID(collector.ToInstance());
    }
    return {{"players", players}, {"merch", merch}, {"active_player_context", getCurPlayerID()},
        {"collision", TestMerchCollisionSnapshot()}};
}

Json gameplayFixture(const std::string& verb) {
    const auto menu = stageMenuState();
    if (verb == "loot_pass" || verb == "loot_pass_state") {
        if (!hasConnected || menu.is_null() || !activeFlag(menu, "paused") || IsWaitingForParty())
            return {{"status", "rejected"}, {"error", "no_owned_reward_menu"}};
        if (verb == "loot_pass_state") return {{"status", "accepted"}, {"can_pass", CanPassOpenReward()}};
        for (const auto& seat : lobbyPlayerDataMap) if (seat.first != clientID) {
            const bool sent = TeamLoot::RequestPass(seat.first);
            return {{"status", sent ? "accepted" : "rejected"}, {"recipient", seat.first}};
        }
        return {{"status", "rejected"}, {"error", "no_teammate"}};
    }
    if (!genuineStageParty() || menu.is_null() || !activeFlag(menu, "canControl") || activeFlag(menu, "paused"))
        return {{"status", "rejected"}, {"error", "fixture_requires_real_unpaused_two_client_stage"}};
    for (const auto* name : {"leveled", "gotBox", "gotAnvil", "gotGoldenAnvil", "gotSticker", "gameOvered", "gameWon", "quitConfirm"})
        if (activeFlag(menu, name)) return {{"status", "rejected"}, {"error", "native_interaction_active"}};
    if (verb == "hud_items_fixture") {
        if (!isHost) return {{"status", "rejected"}, {"error", "requires_host"}};
        for (const auto& [id, actor] : playerMap) {
            const auto items = playerItemsMapMap.find(id);
            if (items == playerItemsMapMap.end() ||
                !g_ModuleInterface->CallBuiltin("ds_map_exists", {items->second, "PiggyBank"}).ToBoolean())
                return {{"status", "rejected"}, {"error", "piggy_bank_missing"}};
        }
        for (const auto& player : playerMap) levelUpPausedList.emplace_back(player.first, optionType_Item, "PiggyBank");
        return {{"status", "accepted"}, {"queued_native_item", "PiggyBank"}};
    }
    if (verb == "reward_repro_gc" || verb == "reward_repro_apply") {
        if (!isHost) return {{"status", "rejected"}, {"error", "requires_host"}};
        const auto guest = clientSocketMap.begin()->first;
        const auto items = playerItemsMapMap.find(guest);
        if (items == playerItemsMapMap.end()) return {{"status", "rejected"}, {"error", "guest_item_map_missing"}};
        if (verb == "reward_repro_gc") {
            const auto item = g_ModuleInterface->CallBuiltin("ds_map_find_value", {items->second, "PiggyBank"});
            if (!g_ModuleInterface->CallBuiltin("is_struct", {item}).ToBoolean())
                return {{"status", "rejected"}, {"error", "piggy_bank_missing"}};
            const auto weak = g_ModuleInterface->CallBuiltin("weak_ref_create", {item});
            g_ModuleInterface->CallBuiltin("variable_global_set", {"coopTestRewardWeakRef", weak});
            g_ModuleInterface->CallBuiltin("gc_collect", {});
            return {{"status", "accepted"}, {"requested_collection", true}};
        }
        const auto weak = g_ModuleInterface->CallBuiltin("variable_global_get", {"coopTestRewardWeakRef"});
        const auto alive = g_ModuleInterface->CallBuiltin("weak_ref_alive", {weak});
        if ((alive.m_Kind != VALUE_BOOL && alive.m_Kind != VALUE_REAL) || !alive.ToBoolean())
            return {{"status", "rejected"}, {"error", "piggy_bank_reference_not_live"}, {"kind", alive.m_Kind}};
        levelUpPausedList.emplace_back(guest, optionType_Item, "PiggyBank");
        return {{"status", "accepted"}, {"weak_ref_alive", true}, {"queued_native_item", "PiggyBank"}};
    }
    if (verb == "duo_fire") {
        const auto own = playerMap.find(clientID);
        double hp = 0, meter = 0, capacity = 0;
        if (own == playerMap.end() || !fixtureNumber(own->second, "currentHP", hp) || hp <= 0 ||
            !fixtureNumber(own->second, "specialMeter", meter) || !fixtureNumber(own->second, "specCD", capacity) ||
            capacity <= 0 || meter < capacity || !TeamRevives::CanAct(clientID))
            return {{"status", "rejected"}, {"error", "local_player_not_alive_or_special_not_ready"}};
        if (g_ModuleInterface->CallBuiltin("instance_number", {objInputManagerIndex}).ToInt32() != 1)
            return {{"status", "rejected"}, {"error", "single_native_input_manager_required"}};
        const auto manager = g_ModuleInterface->CallBuiltin("instance_find", {objInputManagerIndex, 0});
        YYTK::RValue method;
        if (!property(manager, "ExecuteSpecialAttack", method) || !g_ModuleInterface->CallBuiltin("is_method", {method}).ToBoolean())
            return {{"status", "rejected"}, {"error", "normal_special_method_missing"}};
        const auto arity = boundMethodArity(method);
        if (arity.value("status", "") == "observed" && arity.value("argument_count", -1) != 0)
            return {{"status", "rejected"}, {"error", "native_special_observed_nonzero_arity"}, {"arity", arity}};
        const auto before = fixtureFields(own->second);
        g_ModuleInterface->CallBuiltin("method_call", {method, g_ModuleInterface->CallBuiltin("array_create", {0})});
        // A guest issues its ordinary request packet. Acceptance is proved by
        // the host's observed native meter consumption, never by this reply.
        return {{"status", "accepted"}, {"method", "ExecuteSpecialAttack"}, {"arity", arity},
            {"player_id", clientID}, {"before", before}, {"after", fixtureFields(own->second)},
            {"arguments_supplied", 0}, {"arity_unavailable_allowed_in_test_fixture", arity.value("status", "") != "observed"},
            {"fixture_mutations", Json::array()}, {"acceptance_requires_host_meter_consumption", true}};
    }
    if (!isHost) return {{"status", "rejected"}, {"error", "host_only_test_fixture"}};
    if (verb == "merch_owner_skill" || verb == "merch_guest_skill") {
        const auto guest = std::find_if(playerMap.begin(), playerMap.end(), [](const auto& p) { return p.first != 0; });
        const auto id = verb == "merch_owner_skill" ? 0 : guest->first;
        if (verb == "merch_owner_skill")
            g_ModuleInterface->CallBuiltin("variable_global_set", {"experience", 0.0});
        levelUpPausedList.emplace_back(id, optionType_Skill, "SimpOfAllTime");
        return {{"status", "accepted"}, {"queued_native_skill", "SimpOfAllTime"}, {"player_id", id}};
    }
    if (verb == "merch_collision_guest") {
        const auto guest = std::find_if(playerMap.begin(), playerMap.end(), [](const auto& p) { return p.first != 0; });
        CInstance* merch = nullptr;
        if (!Aurie::AurieSuccess(g_ModuleInterface->GetInstanceObject(fixtureMerchId, merch)) || !merch)
            return {{"status", "rejected"}, {"error", "fixture_merch_missing"}};
        CInstance* collector = nullptr;
        if (!Aurie::AurieSuccess(g_ModuleInterface->GetInstanceObject(guest->second.ToInt32(), collector)) || !collector)
            return {{"status", "rejected"}, {"error", "fixture_collector_missing"}};
        RValue result;
        const auto object = g_ModuleInterface->CallBuiltin("asset_get_index", {"obj_hololiveMerch"});
        const auto status = g_ModuleInterface->CallBuiltinEx(result, "event_perform_object", merch,
            collector, {object, 4, objPlayerIndex});
        return {{"status", Aurie::AurieSuccess(status) ? "accepted" : "rejected"},
            {"native_event", "obj_hololiveMerch collision obj_Player"}, {"guest_id", guest->first}};
    }
    if (verb == "merch_at_guest") {
        const auto guest = std::find_if(playerMap.begin(), playerMap.end(), [](const auto& p) { return p.first != 0; });
        const auto host = playerMap.find(0);
        const double x = getInstanceVariable(host->second, GML_x).ToDouble() + 240.0;
        const auto y = getInstanceVariable(host->second, GML_y);
        setInstanceVariable(guest->second, GML_x, x);
        setInstanceVariable(guest->second, GML_y, y);
        for (const auto& [id, actor] : playerMap)
            setInstanceVariable(actor, GML_currentHP, getInstanceVariable(actor, GML_HP).ToDouble() * 0.5);
        const auto object = g_ModuleInterface->CallBuiltin("asset_get_index", {"obj_hololiveMerch"});
        const auto merch = g_ModuleInterface->CallBuiltin("instance_create_depth", {x, y, -15000.0, object});
        RValue method;
        if (!property(merch, "Set", method) || !g_ModuleInterface->CallBuiltin("is_method", {method}).ToBoolean())
            return {{"status", "rejected"}, {"error", "native_merch_set_missing"}};
        const auto arguments = g_ModuleInterface->CallBuiltin("array_create", {1});
        g_ModuleInterface->CallBuiltin("array_set", {arguments, 0, 1.0});
        g_ModuleInterface->CallBuiltin("method_call", {method, arguments});
        // Align the native collision masks, which use different sprite origins.
        const auto center = [](const RValue& actor, const char* first, const char* second) {
            return (g_ModuleInterface->CallBuiltin("variable_instance_get", {actor, first}).ToDouble() +
                g_ModuleInterface->CallBuiltin("variable_instance_get", {actor, second}).ToDouble()) * 0.5;
        };
        setInstanceVariable(merch, GML_x, getInstanceVariable(merch, GML_x).ToDouble() +
            center(guest->second, "bbox_left", "bbox_right") - center(merch, "bbox_left", "bbox_right"));
        setInstanceVariable(merch, GML_y, getInstanceVariable(merch, GML_y).ToDouble() +
            center(guest->second, "bbox_top", "bbox_bottom") - center(merch, "bbox_top", "bbox_bottom"));
        fixtureMerchId = getInstanceVariable(merch, GML_id).ToInt32();
        return {{"status", "accepted"}, {"merch_id", fixtureMerchId}, {"guest_id", guest->first}};
    }
    if (verb == "guest_hotfix_protect") {
        for (const auto& player : playerMap) {
            setInstanceVariable(player.second, GML_currentHP, getInstanceVariable(player.second, GML_HP));
            g_ModuleInterface->CallBuiltin("variable_instance_set", {player.second, "invincible", true});
            g_ModuleInterface->CallBuiltin("variable_instance_set", {player.second, "framesInvincible", 18000.0});
            g_ModuleInterface->CallBuiltin("variable_instance_set", {player.second, "invincibilityTimer", 18000.0});
        }
        return {{"status", "accepted"}, {"fixture_protection_frames", 18000}};
    }
    if (verb == "golden_anvil_split_fixture" || verb == "golden_anvil_guest_pair_fixture" || verb == "golden_anvil_eligibility") {
        const auto guest = std::find_if(playerMap.begin(), playerMap.end(), [](const auto& player) { return player.first != 0; });
        if (guest == playerMap.end()) return {{"status", "rejected"}, {"error", "missing_guest"}};
        if (verb == "golden_anvil_split_fixture") {
            for (int level = 0; level < 7; ++level) {
                levelUpPausedList.emplace_back(0, optionType_Weapon, "BLBook");
                levelUpPausedList.emplace_back(guest->first, optionType_Weapon, "PsychoAxe");
            }
        } else if (verb == "golden_anvil_guest_pair_fixture") {
            for (int level = 0; level < 7; ++level) levelUpPausedList.emplace_back(guest->first, optionType_Weapon, "BLBook");
        }
        return {{"status", "accepted"}, {"eligible", HasEligibleGoldenAnvilPlayer()}};
    }
    if (verb == "golden_anvil_depart_fixture") {
        double x = fixtureGoldenAnvilX + 160.0;
        for (const auto& player : playerMap) {
            setInstanceVariable(player.second, GML_x, x);
            x += 40.0;
        }
        return {{"status", "accepted"}, {"first_x", fixtureGoldenAnvilX + 160.0}};
    }
    if (verb=="anvil_host_again" || verb=="anvil_guest_again" || verb=="anvil_host_away" || verb=="anvil_guest_away") {
        CInstance* anvil = nullptr;
        if (!Aurie::AurieSuccess(g_ModuleInterface->GetInstanceObject(fixtureAnvilId, anvil)) || !anvil ||
                getInstanceVariable(anvil, GML_object_index).ToInt32() != objHoloAnvilIndex)
            return {{"status","rejected"},{"error","fixture_anvil_gone"}};
        const bool away = verb.ends_with("_away");
        const auto opener = verb.starts_with("anvil_host_") ? playerMap.find(0) :
            std::find_if(playerMap.begin(), playerMap.end(), [](const auto& p) { return p.first != 0; });
        if (opener == playerMap.end()) return {{"status","rejected"},{"error","fixture_opener_missing"}};
        setInstanceVariable(opener->second, GML_x, getInstanceVariable(anvil, GML_x).ToDouble() + (away ? 150.0 : 0.0));
        setInstanceVariable(opener->second, GML_y, getInstanceVariable(anvil, GML_y));
        return {{"status","accepted"},{"fixture_anvil_id",fixtureAnvilId}};
    }
    const bool multiAnvil = verb=="anvil_host_multi_fixture" || verb=="anvil_guest_multi_fixture";
    const bool goldenAnvil = verb=="golden_anvil_host_fixture" || verb=="golden_anvil_guest_fixture";
    const bool stamp = verb=="stamp_host_fixture" || verb=="stamp_guest_fixture";
    const bool anvil = verb=="anvil_host_fixture" || verb=="anvil_guest_fixture" || multiAnvil;
    if (verb=="box_host_fixture" || verb=="box_guest_fixture" || anvil || stamp || goldenAnvil) {
        auto opener=playerMap.find(0);
        if (verb.find("_guest_") != std::string::npos) for (auto it=playerMap.begin();it!=playerMap.end();++it)
            if (it->first!=0) { opener=it;break; }
        if (opener==playerMap.end() || !TeamRevives::CanAct(opener->first))
            return {{"status","rejected"},{"error","opener_unavailable"}};
        for (const auto& player : playerMap) {
            const auto& actor = player.second;
            setInstanceVariable(actor, GML_currentHP, getInstanceVariable(actor, GML_HP));
            g_ModuleInterface->CallBuiltin("variable_instance_set", {actor, "invincible", true});
            g_ModuleInterface->CallBuiltin("variable_instance_set", {actor, "framesInvincible", 1800.0});
        }
        double x=0,y=0;
        if (!fixtureNumber(opener->second,"x",x) || !fixtureNumber(opener->second,"y",y))
            return {{"status","rejected"},{"error","opener_position_missing"}};
        for (const auto& player:playerMap) {
            double otherX=0;
            if (fixtureNumber(player.second,"x",otherX)) x=(std::max)(x,otherX);
        }
        YYTK::RValue stampData,stampID,stampIcon;
        if (stamp) {
            const auto stickers=getInstanceVariable(playerManagerInstanceVar,GML_STICKERS);
            const auto keys=g_ModuleInterface->CallBuiltin("ds_map_keys_to_array",{stickers});
            const auto size=g_ModuleInterface->CallBuiltin("array_length",{keys}).ToInt32();
            for (int i=0;i<size&&i<64;++i) {
                const auto definition=g_ModuleInterface->CallBuiltin("ds_map_find_value",{stickers,keys[i]});
                if (definition.m_Kind!=YYTK::VALUE_OBJECT) continue;
                const auto id=getInstanceVariable(definition,GML_id);
                const auto icon=getInstanceVariable(definition,GML_optionIcon);
                if (id.m_Kind!=YYTK::VALUE_STRING || !g_ModuleInterface->CallBuiltin("sprite_exists",{icon}).ToBoolean()) continue;
                stampData=definition;stampID=id;stampIcon=icon;break;
            }
            if (stampData.m_Kind!=YYTK::VALUE_OBJECT) return {{"status","rejected"},{"error","native_stamp_definition_missing"}};
        }
        g_ModuleInterface->CallBuiltin("variable_instance_set",{opener->second,"x",x+300});
        const int objectIndex = stamp ? objStickerIndex : goldenAnvil ? objGoldenAnvilIndex :
            anvil ? objHoloAnvilIndex : objHoloBoxIndex;
        const auto object=g_ModuleInterface->CallBuiltin("instance_create_depth",{x+300,y,-15000,objectIndex});
        if (stamp) {
            setInstanceVariable(object,GML_stickerData,stampData);
            setInstanceVariable(object,GML_stickerID,stampID);
            setInstanceVariable(object,GML_sprite_index,stampIcon);
        }
        if (stamp || anvil || goldenAnvil) setInstanceVariable(object,GML_canCollide,true);
        if (goldenAnvil) fixtureGoldenAnvilX = x + 300;
        if (anvil) {
            fixtureAnvilId = getInstanceVariable(object, GML_id).ToInt32();
            if (multiAnvil) setInstanceVariable(object, GML_remainingUses, 3.0);
        }
        return {{"status","accepted"},{"opener",opener->first},
            {"anvil_id",anvil || goldenAnvil ? scalarProperty(object,"interactableMapIndex") : Json(nullptr)},
            {"fixture_mutations",{{"player_x",x+300},
            {"native_reward_instance",g_ModuleInterface->CallBuiltin("variable_instance_get",{object,"id"}).ToInt32()},
            {"stamp_id",stamp?Json(stampID.ToString()):Json(nullptr)}}},{"collision_requires_observation",true}};
    }
    if (verb == "kill_boss_fixture") {
        const auto enemy=g_ModuleInterface->CallBuiltin("asset_get_index",{"obj_Enemy"});
        Json killed=Json::array();
        std::vector<YYTK::RValue> targets;
        const int total=g_ModuleInterface->CallBuiltin("instance_number",{enemy}).ToInt32();
        for (int i=0;i<total&&i<2048;++i) {
            const auto actor=g_ModuleInterface->CallBuiltin("instance_find",{enemy,i});
            if (activeFlag({{"boss",scalarProperty(actor,"isBoss")}},"boss") ||
                activeFlag({{"boss",scalarProperty(actor,"miniboss")}},"boss")) targets.push_back(actor);
        }
        for (const auto& actor:targets) {
            YYTK::RValue method;
            if (!property(actor,"OnDeath",method)||!g_ModuleInterface->CallBuiltin("is_method",{method}).ToBoolean()) continue;
            const int id=g_ModuleInterface->CallBuiltin("variable_instance_get",{actor,"id"}).ToInt32();
            g_ModuleInterface->CallBuiltin("variable_instance_set",{actor,"currentHP",0.0});
            g_ModuleInterface->CallBuiltin("method_call",{method,g_ModuleInterface->CallBuiltin("array_create",{0})});
            killed.push_back(id);
        }
        return {{"status",killed.empty()?"rejected":"accepted"},{"fixture_mutations",{{"native_OnDeath_targets",killed}}},
            {"native_clear_requires_observation",true}};
    }
    if (verb == "advance_miniboss_fixture") {
        if (timeNum >= 120 * 60) return {{"status", "rejected"}, {"error", "fixture_requires_early_stage"}};
        auto time = g_ModuleInterface->CallBuiltin("variable_global_get", {"time"});
        Json previous = Json::array();
        // Use the same indexed clock contract as the upstream multiplayer and
        // sandbox mods. YYC may expose a typed container rather than an array.
        for (int i = 0; i < 4; ++i) {
            const double part = time[i].ToDouble();
            if (!std::isfinite(part) || part < 0) return {{"status", "rejected"}, {"error", "native_clock_not_numeric"}};
            previous.push_back(part);
        }
        time[0] = 0.0; time[1] = 1.0; time[2] = 59.0; time[3] = 55.0;
        g_ModuleInterface->CallBuiltin("variable_global_set", {"time", time});
        for (const auto& player : playerMap) {
            if (TeamRevives::IsSpectating(player.first)) continue;
            if (!g_ModuleInterface->CallBuiltin("variable_instance_exists", {player.second, "invincible"}).ToBoolean() ||
                !g_ModuleInterface->CallBuiltin("variable_instance_exists", {player.second, "framesInvincible"}).ToBoolean()) continue;
            g_ModuleInterface->CallBuiltin("variable_instance_set", {player.second, "invincible", true});
            g_ModuleInterface->CallBuiltin("variable_instance_set", {player.second, "framesInvincible", 2700.0});
        }
        return {{"status", "accepted"}, {"fixture_mutations", {{"previous_clock", previous}, {"clock", {0,1,59,55}},
            {"native_player_protection_frames", 2700}}}, {"native_encounter_requires_observation", true}};
    }
    if (verb == "revive_enable") {
        const bool before = TeamRevives::IsEnabled();
        if (!TeamRevives::SetEnabled(true)) return {{"status", "rejected"}, {"error", "revive_enable_failed"}};
        Json mutations = Json::array();
        mutations.push_back({{"feature", "revives_enabled"}, {"before", before}, {"after", TeamRevives::IsEnabled()}});
        return {{"status", "accepted"}, {"fixture_mutations", mutations}};
    }
    if (verb == "duet_prepare") {
        Json mutations = Json::array();
        // Validate every existing field first; no half-prepared party if one
        // character has an unsupported schema. This code is test-build only.
        for (const auto& player : playerMap) {
            double hp = 0, maximum = 0, meter = 0, capacity = 0;
            const auto unlock = scalarProperty(player.second, "specUnlock");
            if (!fixtureNumber(player.second, "currentHP", hp) || hp <= 0 ||
                !fixtureNumber(player.second, "HP", maximum) || maximum <= 0 || maximum > 1000000000.0 ||
                !fixtureNumber(player.second, "specialMeter", meter) || meter < 0 ||
                !fixtureNumber(player.second, "specCD", capacity) || capacity <= 0 || !std::isfinite(capacity) ||
                (!unlock.is_boolean() && (!unlock.is_number() || (unlock != 0 && unlock != 1))) ||
                !TeamRevives::CanAct(player.first))
                return {{"status", "rejected"}, {"error", "party_special_or_health_fields_unsupported"}, {"player_id", player.first}};
        }
        for (const auto& player : playerMap) {
            double maximum = 0, capacity = 0;
            fixtureNumber(player.second, "HP", maximum);
            fixtureNumber(player.second, "specCD", capacity);
            Json change = {{"player_id", player.first}, {"before", fixtureFields(player.second)}};
            // Existing upstream player fields: specUnlock is assigned during
            // character initialization; specialMeter is replicated playerData.
            setInstanceVariable(player.second, GML_specialMeter, YYTK::RValue(capacity));
            setInstanceVariable(player.second, GML_specUnlock, YYTK::RValue(true));
            setInstanceVariable(player.second, GML_currentHP, YYTK::RValue(maximum));
            change["written"] = {{"specialMeter", capacity}, {"specUnlock", true}, {"currentHP", maximum}};
            change["after"] = fixtureFields(player.second);
            mutations.push_back(std::move(change));
        }
        return {{"status", "accepted"}, {"fixture", "test_only_existing_player_preparation"}, {"fixture_mutations", mutations}};
    }
    if (verb == "fatal_host_fixture" || verb == "fatal_guest_fixture") {
        if (!isHost) return {{"status","rejected"},{"error","requires_host"}};
        const auto target = verb == "fatal_host_fixture" ? playerMap.find(0) :
            std::find_if(playerMap.begin(), playerMap.end(), [](const auto& player) { return player.first != 0; });
        if (target == playerMap.end() || !TeamRevives::CanAct(target->first))
            return {{"status","rejected"},{"error","target_not_alive"}};
        const auto enemy=g_ModuleInterface->CallBuiltin("asset_get_index",{"obj_Enemy"});
        const int count=g_ModuleInterface->CallBuiltin("instance_number",{enemy}).ToInt32();
        for (int i=0;i<count&&i<2048;++i) {
            const auto attacker=g_ModuleInterface->CallBuiltin("instance_find",{enemy,i});
            double hp=0,atk=0;
            if (!fixtureNumber(attacker,"currentHP",hp)||hp<=0 || !fixtureNumber(attacker,"ATK",atk)||atk<=1) continue;
            setInstanceVariable(target->second,GML_currentHP,YYTK::RValue(1.0));
            g_ModuleInterface->CallBuiltin("variable_instance_set",{target->second,"invincible",false});
            g_ModuleInterface->CallBuiltin("variable_instance_set",{target->second,"framesInvincible",0.0});
            g_ModuleInterface->CallBuiltin("variable_instance_set",{target->second,"invincibilityTimer",0.0});
            const auto targetX = g_ModuleInterface->CallBuiltin("variable_instance_get", {target->second,"x"}).ToDouble();
            const auto targetY = g_ModuleInterface->CallBuiltin("variable_instance_get", {target->second,"y"}).ToDouble();
            for (const auto& actor : playerMap) {
                if (actor.first == target->first || !TeamRevives::CanAct(actor.first)) continue;
                const auto otherX = g_ModuleInterface->CallBuiltin("variable_instance_get", {actor.second,"x"}).ToDouble();
                const auto otherY = g_ModuleInterface->CallBuiltin("variable_instance_get", {actor.second,"y"}).ToDouble();
                if (std::hypot(otherX - targetX, otherY - targetY) < 160.0)
                    g_ModuleInterface->CallBuiltin("variable_instance_set", {actor.second, "x", targetX + 160.0});
            }
            for (const auto* name:{"x","y"}) g_ModuleInterface->CallBuiltin("variable_instance_set",{attacker,name,
                g_ModuleInterface->CallBuiltin("variable_instance_get",{target->second,name})});
            return {{"status","accepted"},{"target_player",target->first},{"fixture_mutations",{{"target_hp",1},{"target_native_invincibility",false},
                {"existing_enemy_moved_to_target",g_ModuleInterface->CallBuiltin("variable_instance_get",{attacker,"id"}).ToInt32()}}},
                {"native_fatal_collision_requires_observation",true}};
        }
        return {{"status","rejected"},{"error","no_native_attacker"}};
    }
    if (verb == "down_guest_fixture" || verb == "down_host_fixture") {
        if (!TeamRevives::IsEnabled()) return {{"status", "rejected"}, {"error", "revives_not_enabled"}};
        auto target = playerMap.find(0);
        if (verb == "down_guest_fixture") {
            for (auto player = playerMap.begin(); player != playerMap.end(); ++player)
                if (player->first != 0) { target = player; break; }
        }
        double hp = 0;
        if (target == playerMap.end() || !fixtureNumber(target->second, "currentHP", hp) || hp <= 0 ||
            !TeamRevives::CanAct(target->first))
            return {{"status", "rejected"}, {"error", "target_not_alive"}};
        YYTK::RValue method;
        if (!property(target->second, "OnDeath", method) || !g_ModuleInterface->CallBuiltin("is_method", {method}).ToBoolean())
            return {{"status", "rejected"}, {"error", "normal_player_death_method_missing"}};
        const auto arity = boundMethodArity(method);
        if (arity.value("status", "") == "observed" && arity.value("argument_count", -1) != 0)
            return {{"status", "rejected"}, {"error", "native_death_observed_nonzero_arity"}, {"arity", arity}};
        const auto id = target->first;
        const auto before = fixtureFields(target->second);
        setInstanceVariable(target->second, GML_currentHP, YYTK::RValue(0.0));
        g_ModuleInterface->CallBuiltin("method_call", {method, g_ModuleInterface->CallBuiltin("array_create", {0})});
        const auto actor = playerMap.find(id);
        const auto after = actor == playerMap.end() ? Json(nullptr) : fixtureFields(actor->second);
        Json mutations = Json::array();
        mutations.push_back({{"player_id", id}, {"field", "currentHP"}, {"before", hp}, {"written", 0}});
        return {{"status", "accepted"}, {"fixture", "test_only_native_death"}, {"player_id", id},
            {"method", "OnDeath"}, {"arity", arity}, {"before", before}, {"after", after},
            {"arguments_supplied", 0}, {"arity_unavailable_allowed_in_test_fixture", arity.value("status", "") != "observed"},
            {"native_result_requires_observation", true},
            {"fixture_mutations", mutations},
            {"revives_after", TeamRevives::Snapshot()}};
    }
    return {{"status", "rejected"}, {"error", "unknown_gameplay_fixture"}};
}

Json gameOverAction(const std::string& verb) {
    const auto before = stageMenuState();
    if (!isHost || before.is_null() || !activeFlag(before, "paused") || !activeFlag(before, "canControl") ||
        (!activeFlag(before, "gameOvered") && !activeFlag(before, "gameWon")))
        return {{"status", "rejected"}, {"error", "normal_host_gameover_menu_not_active"}, {"before", before}};
    const auto& elapsed = before["gameOverTime"];
    // Exact thresholds in ConfirmedPlayerManagerFuncBefore: death waits 330
    // game-over frames, a win 120. Never skip the animation or set its timer.
    const int threshold = activeFlag(before, "gameOvered") ? 330 : 120;
    if (!elapsed.is_number() || !std::isfinite(elapsed.get<double>()) || elapsed.get<double>() < threshold)
        return {{"status", "rejected"}, {"error", "normal_gameover_animation_not_settled"}, {"before", before}};
    const auto& cursor = before["pauseOption"];
    if (!cursor.is_number() || !std::isfinite(cursor.get<double>()) ||
        std::floor(cursor.get<double>()) != cursor.get<double>() || cursor.get<double>() < 0 || cursor.get<double>() > 2)
        return {{"status", "rejected"}, {"error", "normal_gameover_cursor_unknown"}, {"before", before}};
    const int option = cursor.get<int>();
    const char* name = nullptr;
    if (verb == "gameover_down" && option < 2) name = "SelectDown";
    if (verb == "gameover_select" && option == 2) name = "Confirmed";
    if (!name) return {{"status", "rejected"}, {"error", "only_native_gameover_quit_is_allowed"}, {"before", before}};
    const auto manager = g_ModuleInterface->CallBuiltin("instance_find", {objPlayerManagerIndex, 0});
    YYTK::RValue method;
    if (!property(manager, name, method) || !g_ModuleInterface->CallBuiltin("is_method", {method}).ToBoolean())
        return {{"status", "rejected"}, {"error", "normal_gameover_method_missing"}};
    const auto arity = boundMethodArity(method);
    if (arity.value("status", "") == "observed" && arity.value("argument_count", -1) != 0)
        return {{"status", "rejected"}, {"error", "native_gameover_method_observed_nonzero_arity"}, {"arity", arity}};
    g_ModuleInterface->CallBuiltin("method_call", {method, g_ModuleInterface->CallBuiltin("array_create", {0})});
    return {{"status", "accepted"}, {"method", name}, {"arity", arity}, {"before", before}, {"after", stageMenuState()},
        {"arguments_supplied", 0}, {"arity_unavailable_allowed_in_test_fixture", arity.value("status", "") != "observed"},
        {"native_result_requires_observation", true}};
}

void publish() {
    require(!isSteamInitialized);
    Json state = {{"schema", 1}, {"test_build", true}, {"pid", GetCurrentProcessId()},
        {"frame", frame}, {"heartbeat_ms", GetTickCount64() - started},
        {"hooks_ready", ready}, {"hasConnected", hasConnected}, {"isHost", isHost},
        {"clientID", clientID}, {"player_count", playerMap.size()},
        {"lobby_player_count", lobbyPlayerDataMap.size()}, {"isSteamInitialized", false},
        {"last_sequence", lastSequence}, {"result", result}, {"room", nullptr}, {"room_name", nullptr},
        {"title_room", rmTitle}, {"hasObtainedClientID", hasObtainedClientID},
        {"confirm_override_count", confirmOverrideCount}, {"last_confirm", lastConfirm}};
    state["menu_kind"] = menuKind();
    state["selector"] = selectorState();
    state["stage"] = CoopStageProbe::Snapshot();
    state["stage_menu"] = stageMenuState();
    if (g_ModuleInterface->CallBuiltin("variable_global_exists", {"PlayerSave"}).ToBoolean()) {
        const auto save = g_ModuleInterface->CallBuiltin("variable_global_get", {"PlayerSave"});
        if (save.m_Kind == YYTK::VALUE_REAL || save.m_Kind == YYTK::VALUE_INT32 ||
            save.m_Kind == YYTK::VALUE_INT64 || save.m_Kind == YYTK::VALUE_REF) {
            Json coins;
            if (scalar(g_ModuleInterface->CallBuiltin("ds_map_find_value", {save, "holoCoins"}), coins) && coins.is_number())
                state["profile_coins"] = coins;
        }
    }
    if (hasConnected && !atTitle()) {
        const auto manager = g_ModuleInterface->CallBuiltin("instance_find", {objPlayerManagerIndex, 0});
        state["support"] = {{"id", scalarProperty(manager, "supportID")},
            {"cooldown", scalarProperty(manager, "supportCD")}, {"remaining", scalarProperty(manager, "supportTime")},
            {"party", Json::array()}};
        for (const auto& [id, actor] : playerMap) {
            Json buffs = Json::array();
            if (isHost) {
                YYTK::RValue source;
                if (property(actor, "buffs", source) && source.m_Kind == YYTK::VALUE_OBJECT) {
                    const auto names = g_ModuleInterface->CallBuiltin("struct_get_names", {source});
                    if (names.m_Kind == YYTK::VALUE_ARRAY) {
                        const auto count = g_ModuleInterface->CallBuiltin("array_length", {names}).ToInt32();
                        for (int index = 0; index < count && index < 24; ++index)
                            if (names[index].m_Kind == YYTK::VALUE_STRING) buffs.push_back(names[index].ToString());
                    }
                }
            }
            state["support"]["party"].push_back({{"player_id", id}, {"remaining", SupportItems::Remaining(id)}, {"buffs", buffs}});
        }
    }
    state["anvils"] = Json::array();
    if (hasConnected && !atTitle()) {
        for (const auto object : {objHoloAnvilIndex, objGoldenAnvilIndex}) {
            if (object < 0) continue;
            const int count = g_ModuleInterface->CallBuiltin("instance_number", {object}).ToInt32();
            for (int i = 0; i < count && i < 8; ++i) {
                const auto anvil = g_ModuleInterface->CallBuiltin("instance_find", {object, i});
                state["anvils"].push_back({{"id",scalarProperty(anvil,"id")},
                    {"network_id",scalarProperty(anvil,"interactableMapIndex")},
                    {"kind",object==objHoloAnvilIndex ? "normal" : "golden"},
                    {"remaining_uses",scalarProperty(anvil,"remainingUses")},
                    {"can_collide",scalarProperty(anvil,"canCollide")}});
            }
        }
    }
    state["waiting_for_party"] = IsWaitingForParty();
    state["stamp_slots"]=Json::array();
    if (isHost) for (const auto& entry:currentStickersMap) {
        if (entry.second.m_Kind!=YYTK::VALUE_ARRAY || state["stamp_slots"].size()>=4) continue;
        Json slots=Json::array();
        const int total=g_ModuleInterface->CallBuiltin("array_length",{entry.second}).ToInt32();
        for (int i=0;i<total&&i<3;++i) {
            auto array=entry.second;
            const auto item=array[i];
            slots.push_back(item.m_Kind==YYTK::VALUE_OBJECT?scalarProperty(item,"id"):Json(nullptr));
        }
        state["stamp_slots"].push_back({{"player_id",entry.first},{"slots",slots}});
    }
    state["upgrade"] = upgradeState();
    state["team_overview"] = TeamOverview::Snapshot();
    state["team_report"] = TeamRunStats::Snapshot();
    state["team_report_visible"] = TeamRunStats::IsVisible();
    state["team_sync"] = TeamSync::Snapshot();
    state["revives"] = TeamRevives::Snapshot();
    state["duets"] = DuetSpecials::Snapshot();
    state["loot"] = TeamLoot::Snapshot();
    state["combat_feedback"] = CombatFeedback::Snapshot();
    state["movement_prediction"] = MovementPrediction::Snapshot();
    state["movement_prediction"]["camera_x"] = clientCamPosX;
    state["movement_prediction"]["camera_y"] = clientCamPosY;
    state["movement_prediction"]["last_input_response"] = movementResponse;
    state["merch_fixture"] = merchFixtureState();
    if (hasConnected && !atTitle()) state["pickup_view"] = pickupViewState();
    state["selection"] = {{"has_selected_map", hasSelectedMap}, {"selected_map", curSelectedMap},
        {"game_mode", curSelectedGameMode}, {"stage_sprite", curSelectedStageSprite},
        {"start_button_visible", lobbyMenuLobbyStart && lobbyMenuLobbyStart->isVisible}, {"selected_map_name", nullptr}};
    if (curSelectedMap >= 0 && g_ModuleInterface->CallBuiltin("room_exists", {curSelectedMap}).ToBoolean())
        state["selection"]["selected_map_name"] = std::string(g_ModuleInterface->CallBuiltin("room_get_name", {curSelectedMap}).ToString());
    YYTK::RValue startupManager;
    state["startup"] = findStartupManager(startupManager) ? startupState(startupManager) : Json(nullptr);
    std::shared_ptr<menuGridData> menu;
    holoCureMenuInterfacePtr->GetCurrentMenuGrid(MODNAME, menu);
    Json peers = Json::array(), lobby = Json::array();
    for (const auto& entry : clientSocketMap)
        peers.push_back({{"player_id", entry.first}, {"peer", endpoint(entry.second, true)}});
    for (const auto& entry : lobbyPlayerDataMap)
        lobby.push_back({{"player_id", entry.first}, {"name", entry.second.playerName},
                         {"character", entry.second.charName}, {"ready", entry.second.isReady},
                         {"support", static_cast<unsigned char>(entry.second.support)}});
    state["lan"] = {{"in_lobby_menu", menu == lobbyMenuGrid.menuGridPtr},
        {"listener", endpoint(connectClientSocket, false)}, {"server_peer", endpoint(serverSocket, true)},
        {"host_client_sockets", peers}, {"lobby_players", lobby}};
    YYTK::RValue room;
    if (Aurie::AurieSuccess(g_ModuleInterface->GetBuiltin("room", nullptr, NULL_INDEX, room))) {
        state["room"] = room.ToInt32();
        state["room_name"] = std::string(g_ModuleInterface->CallBuiltin("room_get_name", {room}).ToString());
        state["room_status"] = "observed";
    } else {
        state["room_status"] = "unavailable";
    }
    writePrivate(L"state.json", state);
}
}

void ValidateStartup() {
    try {
        require(!validated);
        wchar_t value[32768]{}, executable[32768]{};
        const auto length = GetEnvironmentVariableW(L"COOP_TEST_ROOT", value, 32768);
        require(length > 0 && length < 32768);
        root = fs::path(value);
        require(root.is_absolute());
        noRedirect(root);
        root = fs::canonical(root);
        const auto exeLength = GetModuleFileNameW(nullptr, executable, 32768);
        require(exeLength > 0 && exeLength < 32768 &&
            fs::canonical(fs::path(executable).parent_path()) == root);
        const auto marker = readPrivate(root / ".coop-test-instance");
        require(marker == "HoloCureCoop-Test-v1\n" || marker == "HoloCureCoop-Test-v1\r\n");
        verifyGuardAndStub();
        // Fresh roots only: an old report/command must not become this run's evidence.
        for (const auto* file : {L"bridge-ready.json", L"state.json", L"command.json",
                                L"bridge-ready.json.tmp", L"state.json.tmp"})
            require(!fs::exists(root / file) && !fs::is_symlink(root / file));
        started = GetTickCount64();
        validated = true;
    } catch (...) { abortTest(); }
}

void MarkHooksReady() {
    try {
        require(validated && !ready && !isSteamInitialized);
        verifyGuardAndStub();
        mainThread = GetCurrentThreadId();
        ready = true;
        writePrivate(L"bridge-ready.json", {{"schema", 1}, {"pid", GetCurrentProcessId()},
            {"test_build", true}, {"hooks_ready", true}, {"isSteamInitialized", false}});
        // First game-state read is deferred to the input-step hook on the main thread.
    } catch (...) { abortTest(); }
}

void Tick() {
    try {
        require(validated && ready && mainThread == GetCurrentThreadId() && !isSteamInitialized);
        ++frame;
        if (movementInputActive && frame >= movementInputExpires) {
            movementInputActive = false;
            movementInputBits = 0;
        }
        bool forceSnapshot = frame == 1 || confirmChanged, quit = false;
        if (movementProbePending && frame > movementProbeFrame && !atTitle() &&
            playerMap.find(clientID) != playerMap.end()) {
            const auto actor = playerMap.at(clientID);
            const double x = getInstanceVariable(actor, GML_x).ToDouble();
            const double y = getInstanceVariable(actor, GML_y).ToDouble();
            const auto prediction = MovementPrediction::Snapshot();
            if (std::hypot(x - movementProbeX, y - movementProbeY) > 0.01 || frame >= movementProbeFrame + 8) {
                movementResponse = {{"frames", frame - movementProbeFrame},
                    {"distance", std::hypot(x - movementProbeX, y - movementProbeY)},
                    {"input_sequence", movementProbeSequence},
                    {"before_ack", prediction["last_ack"].get<uint32_t>() < movementProbeSequence}};
                movementProbePending = false;
                forceSnapshot = true;
            }
        }
        confirmChanged = false;
        if (confirmPending && frame > confirmFrame) {
            // A press is offered for exactly one input frame. Never retain it
            // until some unrelated future menu happens to ask for confirmation.
            confirmPending = false;
            lastConfirm["status"] = "not_consumed";
            forceSnapshot = true;
        }
        if (fs::exists(root / "command.json")) {
            // Harness contract: atomically replace command.json with an entire document.
            const auto command = Json::parse(readPrivate(root / "command.json"), nullptr, false);
            if (command.is_object() && command.contains("sequence") &&
                command["sequence"].is_number_unsigned() &&
                command["sequence"].get<std::uint64_t>() > lastSequence) {
                lastSequence = command["sequence"].get<std::uint64_t>();
                const auto verb = command.value("verb", std::string());
                if (verb == "snapshot" || verb == "quit") {
                    result = {{"sequence", lastSequence}, {"verb", verb}, {"status", "accepted"}};
                    quit = verb == "quit";
                } else if (verb == "host_lan" || verb == "join_loopback") {
                    result = verb == "host_lan" ? hostLan() : joinLoopback();
                    result["sequence"] = lastSequence;
                    result["verb"] = verb;
                } else if (verb == "inspect" || verb == "screenshot") {
                    result = verb == "inspect" ? inspectScene() : screenshot();
                    result["sequence"] = lastSequence;
                    result["verb"] = verb;
                } else if (verb == "confirm") {
                    result = armConfirm(command);
                    result["sequence"] = lastSequence;
                    result["verb"] = verb;
                } else if (verb == "startup_next") {
                    result = startupNext();
                    result["sequence"] = lastSequence;
                    result["verb"] = verb;
                } else if (verb == "stage_clear_fixture") {
                    result = {{"sequence", lastSequence}, {"verb", verb}, {"status", "rejected"}};
                    if (isHost && genuineStageParty()) {
                        const auto manager = g_ModuleInterface->CallBuiltin("instance_find", {objPlayerManagerIndex, 0});
                        RValue method;
                        if (property(manager, "GameWin", method) &&
                            g_ModuleInterface->CallBuiltin("is_method", {method}).ToBoolean()) {
                            const auto arity = boundMethodArity(method);
                            if (arity.value("status", "") != "observed" || arity.value("argument_count", -1) == 0) {
                                g_ModuleInterface->CallBuiltin("method_call", {method, g_ModuleInterface->CallBuiltin("array_create", {0})});
                                result["status"] = "accepted";
                            }
                        }
                    }
                } else if (verb == "run_coins_fixture") {
                    result = {{"sequence", lastSequence}, {"verb", verb}, {"status", "rejected"}};
                    if (isHost && genuineStageParty()) {
                        const auto coins = g_ModuleInterface->CallBuiltin("variable_global_get", {"currentRunMoneyGained"});
                        if (coins.m_Kind == YYTK::VALUE_REAL || coins.m_Kind == YYTK::VALUE_INT32 ||
                            coins.m_Kind == YYTK::VALUE_INT64) {
                            g_ModuleInterface->CallBuiltin("variable_global_set", {"currentRunMoneyGained", 137.0});
                            result["status"] = "accepted";
                            result["run_coins"] = 137;
                        }
                    }
                } else if (verb == "movement_delay_160" || verb == "movement_delay_off") {
                    const bool allowed = !isHost && hasConnected && !atTitle();
                    if (allowed) MovementPrediction::TestSetLatency(verb == "movement_delay_160" ? 80 : 0,
                        verb == "movement_delay_160" ? 15 : 0);
                    result = {{"sequence", lastSequence}, {"verb", verb}, {"status", allowed ? "accepted" : "rejected"},
                        {"movement", MovementPrediction::Snapshot()}};
                } else if (verb == "move_right" || verb == "move_left" || verb == "move_up" ||
                           verb == "move_down" || verb == "move_diag" || verb == "move_stop") {
                    const bool allowed = hasConnected && !atTitle() && !stageMenuState().is_null();
                    if (allowed) {
                        movementInputActive = true;
                        movementInputBits = verb == "move_right" ? 8 : verb == "move_left" ? 4 :
                            verb == "move_up" ? 2 : verb == "move_down" ? 1 : verb == "move_diag" ? 9 : 0;
                        movementInputExpires = frame + 600;
                        if (!isHost && movementInputBits && playerMap.find(clientID) != playerMap.end()) {
                            movementProbeX = getInstanceVariable(playerMap.at(clientID), GML_x).ToDouble();
                            movementProbeY = getInstanceVariable(playerMap.at(clientID), GML_y).ToDouble();
                            movementProbeSequence = MovementPrediction::Snapshot()["last_sent"].get<uint32_t>() + 1;
                            movementProbeFrame = frame;
                            movementProbePending = true;
                            movementResponse = nullptr;
                        }
                    }
                    result = {{"sequence", lastSequence}, {"verb", verb}, {"status", allowed ? "accepted" : "rejected"},
                        {"held_bits", movementInputBits}, {"expires_frame", movementInputExpires}};
                } else if (verb == "guest_pickup_without_metadata") {
                    result = guestPickupWithoutMetadataFixture();
                    result["sequence"] = lastSequence;
                    result["verb"] = verb;
                } else if (verb == "guest_buff_pickup_fixture") {
                    result = guestBuffPickupFixture();
                    result["sequence"] = lastSequence;
                    result["verb"] = verb;
                } else if (verb == "caution_without_direction_fixture") {
                    const bool accepted = isHost && genuineStageParty() && TestCautionDirectionGuard();
                    result = {{"sequence", lastSequence}, {"verb", verb}, {"status", accepted ? "accepted" : "rejected"}};
                } else if (verb == "support_unlock_fixture" || verb == "support_select" || verb == "support_select_dash" ||
                           verb == "support_use_fixture" ||
                           verb == "support_damage_fixture") {
                    bool accepted = false;
                    if (verb == "support_unlock_fixture" && liveLobbySeat()) {
                        const auto save = g_ModuleInterface->CallBuiltin("variable_global_get", {"PlayerSave"});
                        g_ModuleInterface->CallBuiltin("ds_map_set", {save, "supports", true});
                        accepted = SupportItems::LocalUnlocked();
                    } else if (verb == "support_select" || verb == "support_select_dash") {
                        const auto support = isHost ? SupportItems::Shield :
                            verb == "support_select_dash" ? SupportItems::Dash : SupportItems::Potion;
                        accepted = chooseLobbySupport(support);
                    } else if (verb == "support_damage_fixture" && isHost && genuineStageParty()) {
                        const auto guest = playerMap.find(clientSocketMap.begin()->first);
                        const double hp = getInstanceVariable(guest->second, GML_HP).ToDouble();
                        setInstanceVariable(guest->second, GML_currentHP, hp * 0.5);
                        g_ModuleInterface->CallBuiltin("variable_instance_set", {guest->second, "invincible", true});
                        g_ModuleInterface->CallBuiltin("variable_instance_set", {guest->second, "framesInvincible", 600.0});
                        accepted = true;
                    } else if (verb == "support_use_fixture" && genuineStageParty()) {
                        accepted = SupportItems::RequestGuest();
                    }
                    result = {{"sequence", lastSequence}, {"verb", verb}, {"status", accepted ? "accepted" : "rejected"}};
                } else if (verb == "open_character" || verb == "open_stage" || verb == "ready" || verb == "start_stage" ||
                           verb == "reward_repro_lobby" || verb == "startup_repro_lobby" ||
                           verb == "guest_night_lobby" || verb == "guest_pekora_lobby" || verb == "ollie_merch_lobby") {
                    result = lobbyAction(verb);
                    result["sequence"] = lastSequence;
                    result["verb"] = verb;
                } else if (verb == "selector_select" || verb == "selector_left" || verb == "selector_right" ||
                           verb == "selector_up" || verb == "selector_down") {
                    result = selectorAction(verb);
                    result["sequence"] = lastSequence;
                    result["verb"] = verb;
                } else if (verb == "probe_gameplay") {
                    result = {{"status", "accepted"}, {"sequence", lastSequence}, {"verb", verb}, {"probe", GameplayProbe::Snapshot()}};
                } else if (verb == "show_team" || verb == "show_report" || verb == "hide_panels") {
                    const bool stage = hasConnected && !atTitle() && !playerMap.empty();
                    if (verb == "show_team" && !stage) {
                        result = {{"status", "rejected"}, {"error", "no_active_team"}};
                    } else {
                        TeamOverview::SetVisible(verb == "show_team");
                        TeamRunStats::SetVisible(verb == "show_report");
                        result = {{"status", "accepted"}};
                    }
                    result["sequence"] = lastSequence;
                    result["verb"] = verb;
                } else if (verb == "pause_stage" || verb == "pause_down" || verb == "pause_confirm" || verb == "pause_back") {
                    result = stageMenuAction(verb);
                    result["sequence"] = lastSequence;
                    result["verb"] = verb;
                } else if (verb == "reward_gc_frame") {
                    if (!hasConnected || stageMenuState().is_null()) {
                        result = {{"status", "rejected"}, {"error", "requires_stage"}};
                    } else {
                        g_ModuleInterface->CallBuiltin("gc_collect", {});
                        result = {{"status", "accepted"}, {"requested_collection", true}};
                    }
                    result["sequence"] = lastSequence;
                    result["verb"] = verb;
                } else if (verb == "upgrade_fixture" || verb == "upgrade_next_fixture" || verb == "upgrade_repeat_fixture" ||
                           verb == "upgrade_select" || verb == "upgrade_down" || verb == "upgrade_up" ||
                           verb == "upgrade_hold_fixture") {
                    result = upgradeAction(verb);
                    result["sequence"] = lastSequence;
                    result["verb"] = verb;
                } else if (verb == "loot_confirm" || verb == "stamp_take_fixture" || verb == "stamp_close" || verb == "golden_anvil_close") {
                    const auto menu=stageMenuState();
                    YYTK::RValue method;
                    const auto manager=g_ModuleInterface->CallBuiltin("instance_find",{objPlayerManagerIndex,0});
                    const bool goldenClose = verb == "golden_anvil_close";
                    const bool stampClose = verb == "stamp_close";
                    if (!menu.is_null() && activeFlag(menu,"canControl") &&
                        (goldenClose ? activeFlag(menu,"gotGoldenAnvil") : activeFlag(menu,"gotBox") ||
                            activeFlag(menu,"gotAnvil") || activeFlag(menu,"gotSticker")) &&
                        (!stampClose || activeFlag(menu,"gotSticker")) &&
                        property(manager,goldenClose || stampClose ? "ReturnMenu" : "Confirmed",method) &&
                        g_ModuleInterface->CallBuiltin("is_method",{method}).ToBoolean()) {
                        if (verb=="stamp_take_fixture") {
                            // Choose ground slot / Take in the genuine native
                            // menu. The normal Confirmed hook and network
                            // handler still have to apply the reward.
                            if (!activeFlag(menu,"gotSticker") || !hasConnected || IsWaitingForParty()) {
                                result={{"status","rejected"},{"error","requires_owned_stamp_menu"}};
                            } else {
                                setInstanceVariable(manager,GML_stickerOption,0.0);
                                setInstanceVariable(manager,GML_stickerAction,0.0);
                                g_ModuleInterface->CallBuiltin("variable_instance_set", {manager, "stickerSelected", true});
                                setInstanceVariable(manager,GML_stickerActionSelected,true);
                                g_ModuleInterface->CallBuiltin("method_call",{method,g_ModuleInterface->CallBuiltin("array_create",{0})});
                                result={{"status","accepted"},{"before",menu},{"after",stageMenuState()},
                                    {"fixture_mutations",{{"stickerOption",0},{"stickerAction",0},{"stickerSelected",true},{"stickerActionSelected",true}}}};
                            }
                        } else {
                            g_ModuleInterface->CallBuiltin("method_call",{method,g_ModuleInterface->CallBuiltin("array_create",{0})});
                            result={{"status","accepted"},{"after",stageMenuState()}};
                        }
                    } else result={{"status","rejected"},{"error","reward_menu_not_ready"},{"menu",menu}};
                    result["sequence"]=lastSequence; result["verb"]=verb;
                } else if (verb == "fatal_host_fixture" || verb == "fatal_guest_fixture" || verb == "loot_pass" || verb == "loot_pass_state" ||
                           verb == "merch_owner_skill" || verb == "merch_guest_skill" || verb == "merch_at_guest" || verb == "merch_collision_guest" ||
                           verb == "guest_hotfix_protect" || verb == "golden_anvil_split_fixture" || verb == "golden_anvil_guest_pair_fixture" || verb == "golden_anvil_eligibility" ||
                           verb == "box_host_fixture" || verb == "box_guest_fixture" ||
                           verb == "anvil_host_fixture" || verb == "anvil_guest_fixture" ||
                           verb == "golden_anvil_host_fixture" || verb == "golden_anvil_guest_fixture" ||
                           verb == "golden_anvil_depart_fixture" ||
                           verb == "stamp_host_fixture" || verb == "stamp_guest_fixture" || verb == "kill_boss_fixture" ||
                           verb == "anvil_host_multi_fixture" || verb == "anvil_guest_multi_fixture" ||
                           verb == "anvil_host_again" || verb == "anvil_guest_again" ||
                           verb == "anvil_host_away" || verb == "anvil_guest_away" ||
                           verb == "duet_prepare" || verb == "duo_fire" || verb == "advance_miniboss_fixture" || verb == "revive_enable" ||
                           verb == "down_guest_fixture" || verb == "down_host_fixture" || verb == "reward_repro_gc" ||
                           verb == "reward_repro_apply" || verb == "hud_items_fixture") {
                    result = gameplayFixture(verb);
                    result["sequence"] = lastSequence;
                    result["verb"] = verb;
                } else if (verb == "gameover_down" || verb == "gameover_select") {
                    result = gameOverAction(verb);
                    result["sequence"] = lastSequence;
                    result["verb"] = verb;
                } else {
                    result = {{"sequence", lastSequence}, {"status", "rejected"}, {"error", "unknown_verb"}};
                }
                forceSnapshot = true;
            } else if (command.is_discarded() || !command.is_object() ||
                       !command.contains("sequence") || !command["sequence"].is_number_unsigned()) {
                result = {{"status", "rejected"}, {"error", "invalid_command"}};
            }
        }
        if (quit && (messageHandlerThread.joinable() || connectClientSocket != INVALID_SOCKET ||
                     serverSocket != INVALID_SOCKET)) {
            // Follow the normal lobby exit path before engine shutdown; never
            // leave an upstream receive thread joinable at DLL teardown.
            stopLan();
        }
        if (forceSnapshot || frame % 30 == 0) publish();
        if (quit) {
            // Acknowledgment reaches disk before the ordinary engine exit request.
            g_ModuleInterface->CallBuiltin("game_end", {});
        }
    } catch (...) { abortTest(); }
}

bool OverrideHeldInput(const char* binding, YYTK::RValue& value) {
    if (!ready || !movementInputActive || GetCurrentThreadId() != mainThread ||
        !hasConnected || atTitle() || isClientPaused || hasHostPaused || IsWaitingForParty()) return false;
    const std::string name(binding);
    const unsigned bit = name == "down" ? 1 : name == "up" ? 2 : name == "left" ? 4 : name == "right" ? 8 : 0;
    if (!bit) return false;
    value = YYTK::RValue((movementInputBits & bit) != 0);
    return true;
}

YYTK::RValue& InputCheckAfter(YYTK::CInstance*, YYTK::CInstance*, YYTK::RValue& value,
    int count, YYTK::RValue** arguments) {
    try {
        if (count > 0 && arguments && arguments[0] && arguments[0]->m_Kind == YYTK::VALUE_STRING)
            OverrideHeldInput(arguments[0]->ToString().data(), value);
    } catch (...) { abortTest(); }
    return value;
}

YYTK::RValue& InputCheckPressedAfter(YYTK::CInstance*, YYTK::CInstance*,
    YYTK::RValue& value, int argumentCount, YYTK::RValue** arguments) {
    try {
        if (!ready || !confirmPending || frame != confirmFrame ||
            GetCurrentThreadId() != mainThread) return value;
        if (argumentCount < 1 || !arguments || !arguments[0] ||
            arguments[0]->m_Kind != YYTK::VALUE_STRING ||
            arguments[0]->ToString() != confirmBinding) return value;
        if (!canConfirm(confirmBinding)) {
            confirmPending = false;
            lastConfirm["status"] = "cancelled_by_state_change";
            confirmChanged = true;
            return value;
        }
        // The original input routine has already run. In the pinned executable,
        // obj_InputManager Step_0 assigns actionOnePressed / enterPressed from
        // input_check_pressed("actionOne" / "enter", ...) then runs its normal UI.
        // No keyboard APIs, arbitrary globals, or direct room transitions.
        lastConfirm["original_pressed"] = value.ToBoolean();
        value = YYTK::RValue(true);
        confirmPending = false;
        ++confirmOverrideCount;
        lastConfirm["status"] = "injected";
        lastConfirm["injected_frame"] = frame;
        lastConfirm["override_calls"] = 1;
        confirmChanged = true;
    } catch (...) { abortTest(); }
    return value;
}
}
#endif
