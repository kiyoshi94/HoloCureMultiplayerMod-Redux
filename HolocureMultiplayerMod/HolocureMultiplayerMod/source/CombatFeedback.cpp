#include <WinSock2.h>
#include "CombatFeedback.h"
#include "NetworkFunctions.h"
#include "ScriptFunctions.h"
#include "CodeEvents.h"
#include "TeamRunStats.h"
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <vector>

extern std::unordered_map<uint32_t, uint64> clientIDToSteamIDMap;

namespace CombatFeedback {
namespace {
using Json = nlohmann::json;
constexpr size_t maximumPayload = 8192;
constexpr size_t maximumEvents = 64;
constexpr size_t maximumSounds = 16;
// These are values used by the native damage text Create/Draw events. The
// creating attack sets them after Create returns, so sample on the next Tick.
constexpr std::array<const char*, 10> damageFields = {
    "damageValue", "critted", "heal", "isEnemy", "CritMod", "shield",
    "reflected", "cringe", "duration", "maxDuration"
};
PFUNC_YYGMLScript originalSoundPlay = nullptr;
std::vector<int> damageInstances;
Json outgoingSounds = Json::array();
struct Packet { uint64_t epoch; Json body; };
std::mutex pendingMutex;
std::vector<Packet> pending;
std::atomic<uint64_t> epoch{0};
uint64_t sentSounds = 0, sentDamage = 0, receivedSounds = 0, receivedDamage = 0;
uint64_t displayedDamage = 0, playedSounds = 0, rejectedPackets = 0;
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
uint64_t activeAudioObservations = 0;
#endif
int observedRoom = -1;
uint64_t observedRun = 0;

int currentRoom() {
    RValue room;
    if (!Aurie::AurieSuccess(g_ModuleInterface->GetBuiltin("room", nullptr, NULL_INDEX, room))) return -1;
    return room.ToInt32();
}

bool number(const RValue& value, double& result) {
    if (value.m_Kind != VALUE_REAL && value.m_Kind != VALUE_INT32 &&
        value.m_Kind != VALUE_INT64 && value.m_Kind != VALUE_BOOL && value.m_Kind != VALUE_REF) return false;
    result = value.ToDouble();
    return std::isfinite(result);
}

bool inStage() {
    return hasConnected && playerManagerInstanceVar && TeamRunStats::RunOrdinal() != 0 &&
        g_ModuleInterface->CallBuiltin("instance_exists", {RValue(playerManagerInstanceVar)}).ToBoolean() &&
        g_ModuleInterface->CallBuiltin("instance_exists", {objPlayerIndex}).ToBoolean();
}

bool validSound(const Json& event) {
    if (!event.is_array() || event.size() < 2 || event.size() > 5 ||
        !event[0].is_array() || event[0].empty() || event[0].size() > 32 ||
        !event[1].is_string() || event[1].get_ref<const std::string&>().size() > 128) return false;
    for (const auto& value : event[0]) {
        if (!value.is_number()) return false;
        const double id = value.get<double>();
        if (!std::isfinite(id) || id < 0 || id > 1000000 || std::floor(id) != id) return false;
    }
    for (size_t i = 2; i < event.size(); ++i)
        if (!event[i].is_null() && (!event[i].is_number() ||
            !std::isfinite(event[i].get<double>()) || std::abs(event[i].get<double>()) > 1.0e7)) return false;
    return true;
}

bool validDamage(const Json& event) {
    if (!event.is_array() || event.size() != damageFields.size() + 2) return false;
    for (const auto& value : event)
        if (!value.is_number() || !std::isfinite(value.get<double>()) || std::abs(value.get<double>()) > 1.0e12) return false;
    return event[2].get<double>() >= 0 && event[10].get<double>() > 0 && event[10].get<double>() <= 600 &&
        event[11].get<double>() > 0 && event[11].get<double>() <= 600;
}

RValue& beforeSound(CInstance*, CInstance*, RValue& result, int count, RValue** args) {
    if (!isHost || !inStage() || count < 2 || count > 5 || !args ||
        !args[0] || args[0]->m_Kind != VALUE_ARRAY ||
        !args[1] || args[1]->m_Kind != VALUE_STRING ||
        IsWaitingForParty() || outgoingSounds.size() >= maximumSounds) return result;
    const int soundCount = g_ModuleInterface->CallBuiltin("array_length", {*args[0]}).ToInt32();
    if (soundCount < 1 || soundCount > 32) return result;
    Json choices = Json::array();
    for (int i = 0; i < soundCount; ++i) {
        double id = 0;
        if (!number((*args[0])[i], id)) return result;
        choices.push_back(id);
    }
    Json event = Json::array({choices, std::string(args[1]->ToString())});
    for (int i = 2; i < count; ++i) {
        if (!args[i]) return result;
        if (args[i]->m_Kind == VALUE_UNDEFINED || args[i]->m_Kind == VALUE_UNSET) {
            event.push_back(nullptr);
        } else {
            double value = 0;
            if (!number(*args[i], value)) return result;
            event.push_back(value);
        }
    }
    if (!validSound(event)) return result;
    for (const auto& existing : outgoingSounds)
        if (existing[1] == event[1]) return result;
    outgoingSounds.push_back(std::move(event));
    return result;
}

void afterDamageCreate(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& args) {
    if (!hasConnected || !isHost || damageInstances.size() >= maximumEvents) return;
    const auto id = g_ModuleInterface->CallBuiltin("variable_instance_get", {RValue(std::get<0>(args)), "id"});
    damageInstances.push_back(id.ToInt32());
}

void playSound(const Json& event) {
    ++receivedSounds;
    // soundPlay takes an array of clips and a cooldown key. Its native
    // soundPlayingList prevents duplicates with sounds already played locally.
    std::array<RValue, 5> values;
    std::array<RValue*, 5> pointers;
    values[0] = g_ModuleInterface->CallBuiltin("array_create", {static_cast<int>(event[0].size())});
    for (size_t i = 0; i < event[0].size(); ++i) {
        const auto id = event[0][i].get<int>();
        if (!g_ModuleInterface->CallBuiltin("audio_exists", {id}).ToBoolean()) return;
        g_ModuleInterface->CallBuiltin("array_set", {values[0], static_cast<int>(i), id});
    }
    values[1] = event[1].get<std::string>().c_str();
    for (size_t i = 2; i < event.size(); ++i) {
        if (event[i].is_null()) values[i].m_Kind = VALUE_UNDEFINED;
        else values[i] = event[i].get<double>();
    }
    for (size_t i = 0; i < event.size(); ++i) pointers[i] = &values[i];
    RValue result;
    originalSoundPlay(playerManagerInstanceVar, nullptr, result, static_cast<int>(event.size()), pointers.data());
    ++playedSounds;
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
    for (const auto& sound : event[0]) {
        if (g_ModuleInterface->CallBuiltin("audio_is_playing", {sound.get<int>()}).ToBoolean()) {
            ++activeAudioObservations;
            break;
        }
    }
#endif
}

void showDamage(const Json& event) {
    ++receivedDamage;
    static const auto damageObject = g_ModuleInterface->CallBuiltin("asset_get_index", {"obj_damageText"});
    if (damageObject.ToInt32() < 0) return;
    const auto created = g_ModuleInterface->CallBuiltin("instance_create_depth",
        {event[0].get<double>(), event[1].get<double>(), -100000.0, damageObject});
    if (!g_ModuleInterface->CallBuiltin("instance_exists", {created}).ToBoolean()) return;
    for (size_t i = 0; i < damageFields.size(); ++i)
        g_ModuleInterface->CallBuiltin("variable_instance_set", {created, damageFields[i], event[i + 2].get<double>()});
    ++displayedDamage;
}
}

bool Initialize() {
    return Aurie::AurieSuccess(callbackManagerInterfacePtr->RegisterScriptFunctionCallback(MODNAME,
        "gml_Script_soundPlay", beforeSound, nullptr, &originalSoundPlay)) &&
        Aurie::AurieSuccess(callbackManagerInterfacePtr->RegisterCodeEventCallback(MODNAME,
        "gml_Object_obj_damageText_Create_0", nullptr, afterDamageCreate));
}

int Receive(uint32_t sender) {
    const auto receivedEpoch = epoch.load();
    std::array<char, 2> header;
    int result = receiveBytesFromPlayer(sender, header.data(), 2);
    if (result != 2) return result <= 0 ? result : -1;
    const size_t length = (static_cast<unsigned char>(header[0]) << 8) | static_cast<unsigned char>(header[1]);
    // Always consume the bounded uint16 frame, even for an invalid sender.
    std::vector<char> bytes(length);
    if (length) {
        result = receiveBytesFromPlayer(sender, bytes.data(), static_cast<int>(length));
        if (result != length) return result <= 0 ? result : -1;
    }
    if (length == 0 || length > maximumPayload || isHost || sender != 0) return -1;
    auto value = Json::parse(bytes.begin(), bytes.end(), nullptr, false);
    if (!value.is_object() || value.size() != 4 || !value.contains("run") || !value["run"].is_number_unsigned() ||
        !value.contains("room") || !value["room"].is_number_integer() ||
        !value.contains("sounds") || !value["sounds"].is_array() || value["sounds"].size() > maximumSounds ||
        !value.contains("damage") || !value["damage"].is_array() || value["damage"].size() > maximumEvents) return -1;
    for (const auto& event : value["sounds"]) if (!validSound(event)) return -1;
    for (const auto& event : value["damage"]) if (!validDamage(event)) return -1;
    std::lock_guard<std::mutex> lock(pendingMutex);
    if (receivedEpoch != epoch.load() || pending.size() >= 8) return static_cast<int>(length + 2);
    pending.push_back({receivedEpoch, std::move(value)});
    return static_cast<int>(length + 2);
}

void Tick() {
    if (!hasConnected) return;
    const auto run = TeamRunStats::RunOrdinal();
    const int room = currentRoom();
    if (observedRoom != room || observedRun != run) {
        damageInstances.clear(); outgoingSounds.clear();
        observedRoom = room; observedRun = run;
    }
    if (!inStage()) return;
    if (isHost) {
        Json damage = Json::array();
        for (const int id : damageInstances) {
            if (!g_ModuleInterface->CallBuiltin("instance_exists", {id}).ToBoolean()) continue;
            Json event = Json::array();
            double x = 0, y = 0;
            if (!number(g_ModuleInterface->CallBuiltin("variable_instance_get", {id, "x"}), x) ||
                !number(g_ModuleInterface->CallBuiltin("variable_instance_get", {id, "y"}), y)) continue;
            event.push_back(x); event.push_back(y);
            for (const auto* field : damageFields) {
                double value = 0;
                if (!number(g_ModuleInterface->CallBuiltin("variable_instance_get", {id, field}), value)) { event.clear(); break; }
                event.push_back(value);
            }
            if (validDamage(event)) damage.push_back(std::move(event));
        }
        damageInstances.clear();
        if (damage.empty() && outgoingSounds.empty()) return;
        Json body = {{"run", run}, {"room", room}, {"sounds", outgoingSounds}, {"damage", damage}};
        auto text = body.dump();
        // Keep some feedback in busy frames instead of discarding the whole
        // batch. Preserve sound groups first, then as many hits as will fit.
        while (text.size() > maximumPayload && !body["damage"].empty()) {
            body["damage"].erase(body["damage"].size() - 1);
            text = body.dump();
        }
        while (text.size() > maximumPayload && !body["sounds"].empty()) {
            body["sounds"].erase(body["sounds"].size() - 1);
            text = body.dump();
        }
        if (text.size() <= maximumPayload) {
            std::vector<char> packet(text.size() + 3);
            packet[0] = MESSAGE_COMBAT_FEEDBACK;
            packet[1] = static_cast<char>(text.size() >> 8); packet[2] = static_cast<char>(text.size());
            std::copy(text.begin(), text.end(), packet.begin() + 3);
            for (const auto& client : clientIDToSteamIDMap)
                sendBytesToPlayer(client.first, packet.data(), static_cast<int>(packet.size()), NETWORKING_MESSAGE_USING_TCP);
            sentSounds += body["sounds"].size(); sentDamage += body["damage"].size();
        }
        outgoingSounds.clear();
        return;
    }
    std::vector<Packet> incoming;
    { std::lock_guard<std::mutex> lock(pendingMutex); incoming.swap(pending); }
    for (const auto& packet : incoming) {
        if (packet.epoch != epoch.load() || packet.body["run"] != run || packet.body["room"] != room) { ++rejectedPackets; continue; }
        if (hasHostPaused || isClientPaused) continue;
        for (const auto& event : packet.body["sounds"]) playSound(event);
        for (const auto& event : packet.body["damage"]) showDamage(event);
    }
}

void Reset() {
    ++epoch;
    { std::lock_guard<std::mutex> lock(pendingMutex); pending.clear(); }
    damageInstances.clear(); outgoingSounds.clear();
    observedRoom = -1; observedRun = 0;
}

Json Snapshot() {
    Json snapshot = {{"sent_sounds", sentSounds}, {"sent_damage", sentDamage}, {"received_sounds", receivedSounds},
        {"received_damage", receivedDamage}, {"played_sounds", playedSounds}, {"displayed_damage", displayedDamage},
        {"rejected_packets", rejectedPackets}};
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
    snapshot["active_audio_observations"] = activeAudioObservations;
#endif
    return snapshot;
}
}
