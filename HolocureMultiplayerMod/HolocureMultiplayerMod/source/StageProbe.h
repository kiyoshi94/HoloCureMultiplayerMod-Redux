#pragma once

#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE

#include <algorithm>
#include <cmath>
#include <vector>
#include "nlohmann/json.hpp"
#include "ModuleMain.h"
#include "ScriptFunctions.h"
#include "NetworkFunctions.h"
#include "CodeEvents.h"

// Existing map defined in CodeEvents.cpp; this declaration adds no storage.
extern std::unordered_map<int, YYTK::RValue> clientInstanceMap;

// Read-only test telemetry. The first call MUST come from the bridge's checked
// game-main-thread callback; subsequent calls from other threads are refused.
namespace CoopStageProbe {
namespace Detail {
using Json = nlohmann::json;
inline DWORD ownerThread = 0;

inline bool Number(const YYTK::RValue& value, Json& output, bool allowBoolean = false) {
    switch (value.m_Kind) {
    case YYTK::VALUE_BOOL:
        if (allowBoolean) { output = value.ToBoolean(); return true; }
        return false;
    case YYTK::VALUE_INT32: output = value.ToInt32(); return true;
    case YYTK::VALUE_INT64: output = value.ToInt64(); return true;
    case YYTK::VALUE_REAL:
        if (std::isfinite(value.ToDouble())) { output = value.ToDouble(); return true; }
        return false;
    default: return false;
    }
}

inline void Store(Json& result, const char* name, const YYTK::RValue& value,
    bool allowBoolean = false, bool instanceID = false) {
    Json converted;
    // References are deliberately accepted only for the engine's built-in id.
    if (instanceID && value.m_Kind == YYTK::VALUE_REF) {
        const auto id = value.ToInt32();
        if (id >= 0) converted = id;
    } else {
        Number(value, converted, allowBoolean);
    }
    result["values"][name] = converted;
    result["availability"][name] = converted.is_null() ? "unsupported_value" : "observed";
}

inline void Unavailable(Json& result, const char* name, const char* reason) {
    result["values"][name] = nullptr;
    result["availability"][name] = reason;
}

inline void InstanceField(Json& result, const YYTK::RValue& instance,
    const char* name, bool builtin = false, bool allowBoolean = false) {
    if (!builtin && !g_ModuleInterface->CallBuiltin("variable_instance_exists", {instance, name}).ToBoolean()) {
        Unavailable(result, name, "missing");
        return;
    }
    // variable_instance_get also reads built-in variables; avoid casting a
    // VALUE_REF instance handle to a native CInstance pointer.
    Store(result, name, g_ModuleInterface->CallBuiltin("variable_instance_get", {instance, name}),
        allowBoolean, builtin && std::string(name) == "id");
}

inline bool Live(const YYTK::RValue& instance) {
    // The map contains engine-returned instances, never asset/object indexes.
    if (instance.m_Kind != YYTK::VALUE_OBJECT && instance.m_Kind != YYTK::VALUE_REF &&
        instance.m_Kind != YYTK::VALUE_INT32 && instance.m_Kind != YYTK::VALUE_REAL)
        return false;
    if ((instance.m_Kind == YYTK::VALUE_REAL && !std::isfinite(instance.ToDouble())) ||
        (instance.m_Kind != YYTK::VALUE_OBJECT && instance.m_Kind != YYTK::VALUE_REF && instance.ToDouble() < 0))
        return false;
    return g_ModuleInterface->CallBuiltin("instance_exists", {instance}).ToBoolean();
}
} // namespace Detail

inline nlohmann::json Snapshot() {
    using namespace Detail;
    Json result = {{"status", "unavailable"}, {"players", Json::array()}};
    const DWORD thread = GetCurrentThreadId();
    if (ownerThread == 0) ownerThread = thread;
    if (ownerThread != thread) { result["reason"] = "wrong_thread"; return result; }
    if (!g_ModuleInterface) { result["reason"] = "interface_unavailable"; return result; }
    try {
        result["logical_client_id"] = clientID;
        result["is_host"] = isHost;
        result["connected"] = hasConnected;
        result["player_map_count"] = playerMap.size();
        result["player_cap"] = 4;
        result["players_truncated"] = playerMap.size() > 4;
        std::vector<uint32_t> ids;
        // Keep storage bounded as well as output; select the four lowest IDs.
        for (const auto& entry : playerMap) {
            ids.push_back(entry.first);
            std::sort(ids.begin(), ids.end());
            if (ids.size() > 4) ids.pop_back();
        }
        size_t liveCount = 0;
        for (const auto id : ids) {
            const auto found = playerMap.find(id); // Never insert telemetry entries.
            if (found == playerMap.end()) continue;
            const auto& instance = found->second;
            const bool live = Live(instance);
            Json player = {{"player_id", id},
                {"is_local", clientID >= 0 && id == static_cast<uint32_t>(clientID)},
                {"live", live}, {"values", Json::object()}, {"availability", Json::object()}};
            for (const auto* name : {"id", "x", "y", "currentHP", "HP", "SPD", "specialMeter"}) {
                if (!live) Unavailable(player, name, "not_live");
                else InstanceField(player, instance, name,
                    std::string(name) == "id" || std::string(name) == "x" || std::string(name) == "y");
            }
            if (live) ++liveCount;
            result["players"].push_back(std::move(player));
        }
        result["sampled_live_player_count"] = liveCount;

        // These maps track several object categories, not an enemy population.
        // No native pointer or engine address is included in the JSON output.
        Json tracked = {{"semantics", "network_tracked_entities_not_enemy_count"},
            {"source", isHost ? "instanceToIDMap" : "clientInstanceMap"},
            {"count", isHost ? instanceToIDMap.size() : clientInstanceMap.size()},
            {"sample_cap", 16}, {"sample", Json::array()}};
        std::vector<std::pair<int, YYTK::RValue>> entities;
        const auto collect = [&](int id, const YYTK::RValue& instance) {
            entities.emplace_back(id, instance);
            std::sort(entities.begin(), entities.end(), [](const auto& left, const auto& right) {
                return left.first < right.first;
            });
            if (entities.size() > 16) entities.pop_back();
        };
        if (isHost) {
            for (const auto& entry : instanceToIDMap)
                collect(entry.second.instanceID, YYTK::RValue(entry.first));
        } else {
            for (const auto& entry : clientInstanceMap) collect(entry.first, entry.second);
        }
        for (const auto& entry : entities) {
            const bool live = Live(entry.second);
            Json entity = {{"network_id", entry.first}, {"live", live},
                {"values", Json::object()}, {"availability", Json::object()}};
            for (const auto* name : {"id", "x", "y"}) {
                if (!live) Unavailable(entity, name, "not_live");
                else InstanceField(entity, entry.second, name, true);
            }
            tracked["sample"].push_back(std::move(entity));
        }
        tracked["sample_truncated"] = tracked["count"].get<size_t>() > entities.size();
        result["tracked_entities"] = std::move(tracked);

        YYTK::RValue room;
        result["room"] = nullptr;
        result["room_name"] = nullptr;
        result["room_availability"] = "unsupported_value";
        if (Aurie::AurieSuccess(g_ModuleInterface->GetBuiltin("room", nullptr, NULL_INDEX, room))) {
            Json roomNumber;
            if (room.m_Kind == YYTK::VALUE_REF) roomNumber = room.ToInt32();
            else Number(room, roomNumber);
            if (!roomNumber.is_null() && roomNumber.get<double>() >= 0 &&
                g_ModuleInterface->CallBuiltin("room_exists", {room}).ToBoolean()) {
                const auto name = g_ModuleInterface->CallBuiltin("room_get_name", {room});
                result["room"] = roomNumber;
                if (name.m_Kind == YYTK::VALUE_STRING) result["room_name"] = name.ToString();
                result["room_availability"] = "observed";
            }
        }

        result["enemy_count"] = nullptr;
        result["enemy_count_availability"] = "object_unavailable";
        result["enemy_count_semantics"] = "native_obj_Enemy_instances; guest replicas use obj_BaseMob";
        const auto enemy = g_ModuleInterface->CallBuiltin("asset_get_index", {"obj_Enemy"});
        Json enemyIndex;
        // Newer runners may return a typed asset reference rather than a real.
        if (enemy.m_Kind == YYTK::VALUE_REF) enemyIndex = enemy.ToInt32();
        else Number(enemy, enemyIndex);
        if (!enemyIndex.is_null() && enemyIndex.get<double>() >= 0 &&
            g_ModuleInterface->CallBuiltin("object_exists", {enemy}).ToBoolean()) {
            const auto name = g_ModuleInterface->CallBuiltin("object_get_name", {enemy});
            if (name.m_Kind == YYTK::VALUE_STRING && name.ToString() == "obj_Enemy") {
                Json count;
                if (Number(g_ModuleInterface->CallBuiltin("instance_number", {enemy}), count) && count.get<double>() >= 0) {
                    result["enemy_count"] = count;
                    result["enemy_count_availability"] = "observed";
                }
            }
        }

        // These exact global names are the fields synchronized by
        // sendAllGameDataMessage / handleGameDataMessage in NetworkFunctions.cpp.
        Json globals = {{"values", Json::object()}, {"availability", Json::object()}};
        for (const auto* name : {"currentRunMoneyGained", "enemyDefeated", "PLAYERLEVEL",
                 "experience", "goldenHammer", "goldenHammerPieces"}) {
            if (!g_ModuleInterface->CallBuiltin("variable_global_exists", {name}).ToBoolean())
                Unavailable(globals, name, "missing");
            else Store(globals, name, g_ModuleInterface->CallBuiltin("variable_global_get", {name}));
        }
        result["synchronized_globals"] = std::move(globals);
        result["time_num"] = timeNum;
        result["global_time"] = nullptr;
        result["global_time_availability"] = "missing";
        if (g_ModuleInterface->CallBuiltin("variable_global_exists", {"time"}).ToBoolean()) {
            auto time = g_ModuleInterface->CallBuiltin("variable_global_get", {"time"});
            result["global_time_availability"] = "unsupported_value";
            if (g_ModuleInterface->CallBuiltin("is_array", {time}).ToBoolean() &&
                g_ModuleInterface->CallBuiltin("array_length", {time}).ToInt32() >= 4) {
                Json parts = Json::array();
                bool supported = true;
                for (int index = 0; index < 4; ++index) {
                    Json value;
                    if (!Number(time[index], value)) { supported = false; break; }
                    parts.push_back(value);
                }
                if (supported) {
                    result["global_time"] = std::move(parts);
                    result["global_time_availability"] = "observed";
                }
            }
        }

        result["module_pause"] = {{"client_paused", isClientPaused}, {"host_paused", hasHostPaused},
            {"host_waiting_for_client_unpause", isHostWaitingForClientUnpause}};
        Json manager = {{"live", false}, {"values", Json::object()}, {"availability", Json::object()}};
        YYTK::RValue managerInstance;
        bool managerLive = false;
        if (objPlayerManagerIndex >= 0 &&
            g_ModuleInterface->CallBuiltin("instance_number", {objPlayerManagerIndex}).ToInt32() == 1) {
            managerInstance = g_ModuleInterface->CallBuiltin("instance_find", {objPlayerManagerIndex, 0});
            managerLive = Live(managerInstance);
        }
        manager["live"] = managerLive;
        for (const auto* name : {"paused", "leveled", "gameOvered", "gameWon", "gotBox",
                 "gotAnvil", "gotGoldenAnvil", "gotSticker", "canControl", "quitConfirm"}) {
            if (!managerLive) Unavailable(manager, name, "not_live");
            else InstanceField(manager, managerInstance, name, false, true);
        }
        result["player_manager"] = std::move(manager);
        result["status"] = "observed";
    } catch (const std::exception&) {
        // Preserve completed observations, but never fabricate success/defaults.
        result["status"] = "partial";
        result["reason"] = "telemetry_exception";
    }
    return result;
}
} // namespace CoopStageProbe

#endif // COOP_TEST_BRIDGE
