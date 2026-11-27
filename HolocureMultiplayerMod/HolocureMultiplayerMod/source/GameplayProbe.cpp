#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
#include <WS2tcpip.h>
#include "GameplayProbe.h"
#include "ModuleMain.h"
#include "NetworkFunctions.h"
#include "ScriptFunctions.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>

namespace GameplayProbe {
namespace {
using Json = nlohmann::json;
using YYTK::RValue;
DWORD owner = 0;
std::string bounded(std::string value) {
    if (value.size() <= 128) return value;
    std::size_t end = 128;
    while (end && (static_cast<unsigned char>(value[end]) & 0xC0) == 0x80) --end;
    return value.substr(0, end);
}
std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return value;
}
bool relevant(const std::string& original) {
    const auto name = lower(original);
    for (const auto* token : {"boss", "spawn", "wave", "stage", "spec", "inv", "target", "timer", "duration", "attack", "damage",
        "creator", "config", "owner", "char", "player", "active", "remain", "alarm", "paused", "health", "hp", "life", "state", "id", "script",
        "timeline", "timeevent", "event", "command", "mob", "controlgroup"})
        if (name.find(token) != std::string::npos) return true;
    return false;
}
bool objectRelevant(const std::string& original) {
    const auto name = lower(original);
    for (const auto* token : {"boss", "mini", "fubu", "ame", "enemy", "stage", "mob", "special", "gura", "suisei"})
        if (name.find(token) != std::string::npos) return true;
    return false;
}
Json value(const RValue& input, int depth);
Json fields(const RValue& instance, int depth, bool global = false) {
    Json output = {{"fields", Json::object()}, {"field_names", Json::array()}, {"cap", 64}};
    std::size_t seen = 0;
    const auto collect = [&](const std::string& name, const RValue& item) {
        if (output["field_names"].size() < 64) output["field_names"].push_back(bounded(name));
        ++seen;
        if (name.size() <= 128 && (relevant(name) || (!global && depth <= 1)) && output["fields"].size() < 64 &&
            !g_ModuleInterface->CallBuiltin("is_method", {item}).ToBoolean() && name != "followPlayerID" &&
            name != "playerSnapshot" && name != "playerCharacter") output["fields"][name] = value(item, depth - 1);
    };
    if (global) {
        // The official YYTK interface enumerates the real engine-managed global
        // object. No addresses or arbitrary native memory enter this report.
        const auto status = g_ModuleInterface->EnumInstanceMembers(instance, [&](const char* name, RValue* item) {
            if (name && item && seen < 2048) collect(name, *item);
            return false;
        });
        output["enumeration_status"] = static_cast<int>(status);
    } else {
        const bool structure = g_ModuleInterface->CallBuiltin("is_struct", {instance}).ToBoolean();
        const auto names = g_ModuleInterface->CallBuiltin(structure ? "variable_struct_get_names" : "variable_instance_get_names", {instance});
        const int count = g_ModuleInterface->CallBuiltin("array_length", {names}).ToInt32();
        for (int index = 0; index < count && index < 2048; ++index) {
            if (names[index].m_Kind != YYTK::VALUE_STRING) continue;
            const auto name = names[index].ToString();
            if (name.size() > 128) { ++seen; continue; }
            collect(name, g_ModuleInterface->CallBuiltin(structure ? "variable_struct_get" : "variable_instance_get", {instance, name.c_str()}));
        }
        output["total"] = count;
        // Alarms are builtin, so the ordinary user-variable enumeration omits
        // them. Read only a four-entry summary from the existing instance.
        if (!structure) {
            auto alarms = Json::array();
            YYTK::CInstance* native = nullptr;
            const auto engineID = g_ModuleInterface->CallBuiltin("variable_instance_get", {instance, "id"});
            const bool resolved = Aurie::AurieSuccess(g_ModuleInterface->GetInstanceObject(engineID.ToInt32(), native)) && native;
            for (int index = 0; resolved && index < 4; ++index) {
                RValue alarm;
                if (Aurie::AurieSuccess(g_ModuleInterface->GetBuiltin("alarm", native, index, alarm)))
                    alarms.push_back(value(alarm, 0));
            }
            output["alarm_peek"] = alarms;
        }
    }
    output["scanned"] = seen;
    output["truncated"] = seen > 64;
    return output;
}
Json value(const RValue& input, int depth) {
    switch (input.m_Kind) {
    case YYTK::VALUE_BOOL: return input.ToBoolean();
    case YYTK::VALUE_INT32: return input.ToInt32();
    case YYTK::VALUE_INT64: return input.ToInt64();
    case YYTK::VALUE_REAL: return std::isfinite(input.ToDouble()) ? Json(input.ToDouble()) : Json(nullptr);
    case YYTK::VALUE_STRING: return bounded(input.ToString());
    case YYTK::VALUE_ARRAY: {
        const int length = g_ModuleInterface->CallBuiltin("array_length", {input}).ToInt32();
        Json peek = Json::array();
        if (depth >= 0) for (int index = 0; index < length && index < 4; ++index) peek.push_back(value(input[index], depth - 1));
        return {{"kind", "array"}, {"length", length}, {"peek", peek}};
    }
    case YYTK::VALUE_OBJECT:
    case YYTK::VALUE_REF: {
        if (g_ModuleInterface->CallBuiltin("is_method", {input}).ToBoolean()) return {{"kind", "method"}};
        if (g_ModuleInterface->CallBuiltin("is_struct", {input}).ToBoolean())
            return depth >= 0 ? fields(input, depth) : Json{{"kind", "struct"}};
        if (g_ModuleInterface->CallBuiltin("instance_exists", {input}).ToBoolean()) {
            const auto id = g_ModuleInterface->CallBuiltin("variable_instance_get", {input, "id"});
            const auto object = g_ModuleInterface->CallBuiltin("variable_instance_get", {input, "object_index"});
            Json result = {{"kind", "instance"}, {"engine_id", id.ToInt32()},
                {"object_name", bounded(g_ModuleInterface->CallBuiltin("object_get_name", {object}).ToString())}};
            if (depth >= 0) result["details"] = fields(input, depth);
            return result;
        }
        const auto label = g_ModuleInterface->CallBuiltin("string", {input}).ToString();
        if (label.starts_with("ref ds_map ") && depth >= 0) {
            const auto keys = g_ModuleInterface->CallBuiltin("ds_map_keys_to_array", {input});
            const int count = g_ModuleInterface->CallBuiltin("array_length", {keys}).ToInt32();
            Json peek = Json::array();
            for (int index = 0; index < count && index < 8; ++index)
                peek.push_back({{"key", value(keys[index], -1)}, {"value", value(g_ModuleInterface->CallBuiltin("ds_map_find_value", {input, keys[index]}), depth - 1)}});
            return {{"kind", "ds_map"}, {"count", count}, {"peek", peek}};
        }
        return {{"kind", "reference_or_object_not_expanded"}, {"label", bounded(label)}};
    }
    default: return {{"kind", "unavailable"}};
    }
}
Json actor(const RValue& instance) { return value(instance, 2); }
}
Json Snapshot() {
    if (!owner) owner = GetCurrentThreadId();
    if (owner != GetCurrentThreadId()) return {{"status", "wrong_thread"}};
    Json result = {{"schema", 1}, {"status", "observed"}, {"clock", timeNum}, {"players", Json::array()},
        {"attacks", Json::array()}, {"managers", Json::array()}, {"object_catalogue", Json::array()}};
    try {
        for (const auto& entry : playerMap) {
            if (result["players"].size() == 4) break;
            result["players"].push_back({{"player_id", entry.first}, {"actor", actor(entry.second)}});
        }
        result["enemies"] = Json::array();
        const auto enemy = g_ModuleInterface->CallBuiltin("asset_get_index", {"obj_Enemy"});
        if (enemy.ToInt32() >= 0) {
            const int count = g_ModuleInterface->CallBuiltin("instance_number", {enemy}).ToInt32();
            result["enemy_total"] = count;
            for (int i = 0; i < count && i < 512; ++i) {
                const auto instance = g_ModuleInterface->CallBuiltin("instance_find", {enemy, i});
                bool boss = false;
                for (const auto* name : {"isBoss", "miniboss"}) boss = boss ||
                    (g_ModuleInterface->CallBuiltin("variable_instance_exists", {instance, name}).ToBoolean() &&
                    g_ModuleInterface->CallBuiltin("variable_instance_get", {instance, name}).ToBoolean());
                if ((i < 4 || boss) && result["enemies"].size() < 20)
                    result["enemies"].push_back({{"native_is_boss", boss}, {"actor", actor(instance)}});
            }
        }
        if (objAttackIndex >= 0) {
            const int count = g_ModuleInterface->CallBuiltin("instance_number", {objAttackIndex}).ToInt32();
            result["attack_total"] = count;
            for (int index = 0; index < count && index < 24; ++index)
                result["attacks"].push_back(actor(g_ModuleInterface->CallBuiltin("instance_find", {objAttackIndex, index})));
        }
        const int total = g_ModuleInterface->CallBuiltin("instance_number", {-3}).ToInt32();
        for (int index = 0; index < total && index < 512 && result["managers"].size() < 16; ++index) {
            const auto instance = g_ModuleInterface->CallBuiltin("instance_find", {-3, index});
            const auto object = g_ModuleInterface->CallBuiltin("variable_instance_get", {instance, "object_index"});
            const auto name = lower(g_ModuleInterface->CallBuiltin("object_get_name", {object}).ToString());
            if (name.find("manager") != std::string::npos || name.find("stage") != std::string::npos ||
                name.find("controller") != std::string::npos) result["managers"].push_back(actor(instance));
            if (name == "obj_mobmanager" && g_ModuleInterface->CallBuiltin("variable_instance_exists", {instance, "Mobs"}).ToBoolean()) {
                const auto definitions = g_ModuleInterface->CallBuiltin("variable_instance_get", {instance, "Mobs"});
                result["boss_definitions"] = Json::array();
                const bool structure = g_ModuleInterface->CallBuiltin("is_struct", {definitions}).ToBoolean();
                const bool map = !structure && g_ModuleInterface->CallBuiltin("string", {definitions}).ToString().starts_with("ref ds_map ");
                if (structure || map) {
                    const auto keys = g_ModuleInterface->CallBuiltin(structure ? "variable_struct_get_names" : "ds_map_keys_to_array", {definitions});
                    const int count = g_ModuleInterface->CallBuiltin("array_length", {keys}).ToInt32();
                    for (int i = 0; i < count && i < 512 && result["boss_definitions"].size() < 32; ++i) {
                        const auto definition = g_ModuleInterface->CallBuiltin(structure ? "variable_struct_get" : "ds_map_find_value", {definitions, keys[i]});
                        const auto config = g_ModuleInterface->CallBuiltin("is_struct", {definition}).ToBoolean() &&
                            g_ModuleInterface->CallBuiltin("variable_struct_exists", {definition, "config"}).ToBoolean() ?
                            g_ModuleInterface->CallBuiltin("variable_struct_get", {definition, "config"}) : definition;
                        if (g_ModuleInterface->CallBuiltin("is_struct", {config}).ToBoolean() &&
                            g_ModuleInterface->CallBuiltin("variable_struct_exists", {config, "isBoss"}).ToBoolean() &&
                            g_ModuleInterface->CallBuiltin("variable_struct_get", {config, "isBoss"}).ToBoolean())
                            result["boss_definitions"].push_back({{"key", bounded(keys[i].ToString())}, {"definition", fields(definition, 2)}});
                    }
                }
            }
        }
        if (globalInstance) result["globals"] = fields(RValue(globalInstance), 2, true);
        for (int index = 0; index < 1024; ++index) {
            if (!g_ModuleInterface->CallBuiltin("object_exists", {index}).ToBoolean()) continue;
            const auto name = g_ModuleInterface->CallBuiltin("object_get_name", {index}).ToString();
            if (!objectRelevant(name) || result["object_catalogue"].size() >= 128) continue;
            const auto parent = g_ModuleInterface->CallBuiltin("object_get_parent", {index});
            Json row = {{"index", index}, {"name", bounded(name)}, {"parent", parent.ToInt32()}, {"parent_name", nullptr}};
            if (parent.ToInt32() >= 0 && g_ModuleInterface->CallBuiltin("object_exists", {parent}).ToBoolean())
                row["parent_name"] = bounded(g_ModuleInterface->CallBuiltin("object_get_name", {parent}).ToString());
            result["object_catalogue"].push_back(row);
        }
    } catch (...) { result["status"] = "partial"; }
    return result;
}
}
#endif
