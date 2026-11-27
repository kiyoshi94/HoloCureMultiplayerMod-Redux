#include "SupportItems.h"
#include <WS2tcpip.h>
#include "ModuleMain.h"
#include "CommonFunctions.h"
#include "NetworkFunctions.h"
#include "ScriptFunctions.h"
#include "TeamRevives.h"
#include "TeamSync.h"
#include <array>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <utility>

extern CInstance* playerManagerInstanceVar;
extern bool isClientPaused;
extern bool isHost;
extern bool hasConnected;

namespace SupportItems {
namespace {
struct Definition { const char* id; const char* label; };
constexpr std::array<Definition, Count> definitions{{
    {"None", "None"},
    {"Potion", "Health Potion"},
    {"Dash", "Dash"},
    {"Shield", "Projectile Shield"},
    {"Net", "Cast Net"},
}};
std::unordered_map<std::uint32_t, short> remaining;
std::unordered_map<std::uint32_t, std::uint8_t> runChoices;
std::unordered_map<std::uint32_t, std::pair<int, int>> lastMoveDirections;

bool numeric(const RValue& value) {
    return value.m_Kind == VALUE_REAL || value.m_Kind == VALUE_INT32 || value.m_Kind == VALUE_INT64;
}

bool mapHas(const RValue& map, const char* key) {
    return (map.m_Kind == VALUE_REF || numeric(map)) &&
        g_ModuleInterface->CallBuiltin("ds_map_exists", {map, key}).ToBoolean();
}

RValue nativeDefinition(std::uint8_t selection) {
    if (selection == None || selection >= Count) return {};
    const auto library = g_ModuleInterface->CallBuiltin("variable_global_get", {"supportItemsLibrary"});
    if (!mapHas(library, definitions[selection].id)) return {};
    return g_ModuleInterface->CallBuiltin("ds_map_find_value", {library, definitions[selection].id});
}

short cooldown(const RValue& definition) {
    if (definition.m_Kind != VALUE_OBJECT) return 0;
    const auto frames = getInstanceVariable(definition, GML_itemCD);
    if (!numeric(frames)) return 0;
    const double value = frames.ToDouble();
    if (!std::isfinite(value) || value <= 0 || value > (std::numeric_limits<short>::max)()) return 0;
    return static_cast<short>(std::ceil(value));
}

bool canUse(CInstance* manager, std::uint32_t id) {
    const auto actor = playerMap.find(id);
    if (!hasConnected || !manager || IsWaitingForParty() || !TeamRevives::CanAct(id) ||
        actor == playerMap.end() ||
        !g_ModuleInterface->CallBuiltin("instance_exists", {RValue(manager)}).ToBoolean() ||
        !g_ModuleInterface->CallBuiltin("instance_exists", {actor->second}).ToBoolean()) return false;
    return !getInstanceVariable(manager, GML_paused).ToBoolean() &&
        !getInstanceVariable(manager, GML_gameOvered).ToBoolean() &&
        !getInstanceVariable(manager, GML_gameWon).ToBoolean() &&
        !getInstanceVariable(manager, GML_gameDone).ToBoolean() &&
        getInstanceVariable(manager, GML_canControl).ToBoolean() &&
        getInstanceVariable(actor->second, GML_currentHP).ToDouble() > 0;
}
}

bool LocalUnlocked() {
    const auto save = g_ModuleInterface->CallBuiltin("variable_global_get", {"PlayerSave"});
    if (!mapHas(save, "supports")) return false;
    return g_ModuleInterface->CallBuiltin("ds_map_find_value", {save, "supports"}).ToBoolean();
}

const char* Label(std::uint8_t selection) {
    return selection < Count ? definitions[selection].label : definitions[None].label;
}

bool Available(std::uint8_t selection) {
    return selection == None || (selection < Count && cooldown(nativeDefinition(selection)) > 0);
}

void EquipLocal(CInstance* manager) {
    if (!manager || !hasConnected) return;
    if (isHost) {
        for (const auto& [id, seat] : lobbyPlayerDataMap) {
            const auto choice = static_cast<std::uint8_t>(seat.support);
            if (id != 0 && choice != None && Available(choice)) runChoices.emplace(id, choice);
        }
    }
    const auto seat = lobbyPlayerDataMap.find(clientID);
    auto choice = seat == lobbyPlayerDataMap.end() ? std::uint8_t{None} : seat->second.support;
    const short frames = choice != None && LocalUnlocked() ? cooldown(nativeDefinition(choice)) : 0;
    if (!frames) choice = None;
    setInstanceVariable(manager, GML_supportID, definitions[choice].id);
    setInstanceVariable(manager, GML_supportCD, static_cast<double>(frames));
    setInstanceVariable(manager, GML_supportTime, 0.0);
}

void Reset() {
    remaining.clear();
    runChoices.clear();
    lastMoveDirections.clear();
}

void TrackGuestMovement(std::uint32_t playerID, int horizontal, int vertical) {
    const auto choice = runChoices.find(playerID);
    if (choice == runChoices.end() || choice->second != Dash || (!horizontal && !vertical)) return;
    lastMoveDirections[playerID] = {horizontal, vertical};
}

void TickHost() {
    for (auto it = remaining.begin(); it != remaining.end();) {
        if (--it->second <= 0) it = remaining.erase(it);
        else ++it;
    }
}

short Remaining(std::uint32_t playerID) {
    const auto found = remaining.find(playerID);
    return found == remaining.end() ? 0 : found->second;
}

void SetRemoteRemaining(short frames) {
    if (!isHost && playerManagerInstanceVar)
        setInstanceVariable(playerManagerInstanceVar, GML_supportTime, static_cast<double>(frames > 0 ? frames : 0));
}

bool RequestGuest() {
    if (isHost || isClientPaused || !canUse(playerManagerInstanceVar, clientID)) return false;
    const auto seat = lobbyPlayerDataMap.find(clientID);
    if (seat == lobbyPlayerDataMap.end() || seat->second.support == None ||
        seat->second.support >= Count || !LocalUnlocked() ||
        getInstanceVariable(playerManagerInstanceVar, GML_supportTime).ToDouble() > 0) return false;
    return TeamSync::SendAction({{"kind", "support_use"}});
}

void ReadGuestInput(CInstance* manager) {
    const auto seat = lobbyPlayerDataMap.find(clientID);
    if (isClientPaused || IsWaitingForParty() || seat == lobbyPlayerDataMap.end() ||
        seat->second.support == None || !origInputCheckPressedScript ||
        getInstanceVariable(manager, GML_paused).ToBoolean()) return;
    RValue action("actionThree"), zero(0.0), flags(0.0), pressed;
    RValue* args[]{&action, &zero, &flags};
    origInputCheckPressedScript(manager, nullptr, pressed, 3, args);
    if (pressed.ToBoolean()) RequestGuest();
}

bool ApplyGuest(std::uint32_t playerID) {
    if (!isHost || playerID == 0 || Remaining(playerID) || !canUse(playerManagerInstanceVar, playerID)) return false;
    const auto choice = runChoices.find(playerID);
    if (choice == runChoices.end()) return false;
    const auto definition = nativeDefinition(choice->second);
    const auto frames = cooldown(definition);
    if (!frames) return false;
    const auto effect = getInstanceVariable(definition, GML_OnApply);
    if (!g_ModuleInterface->CallBuiltin("is_method", {effect}).ToBoolean()) return false;

    const auto actor = playerMap.find(playerID)->second;
    const auto attackController = g_ModuleInterface->CallBuiltin("instance_find", {objAttackControllerIndex, 0});
    if (!g_ModuleInterface->CallBuiltin("instance_exists", {attackController}).ToBoolean()) return false;

    const bool dash = choice->second == Dash;
    if (dash && getInstanceVariable(actor, GML_isDashing).ToBoolean()) return false;
    const auto canControl = dash ? getInstanceVariable(actor, GML_canControl) : RValue{};
    swapPlayerDataPush(playerManagerInstanceVar, attackController, playerID);
    const auto arguments = g_ModuleInterface->CallBuiltin("array_create", {1, actor});
    // The native Dash needs canControl during StartDash. Guests take no host input between calls.
    if (dash) setInstanceVariable(actor, GML_canControl, true);
    g_ModuleInterface->CallBuiltin("method_call", {effect, arguments});
    if (dash) setInstanceVariable(actor, GML_canControl, canControl);
    swapPlayerDataPop(playerManagerInstanceVar, attackController);
    if (dash) {
        if (!getInstanceVariable(actor, GML_isDashing).ToBoolean()) return false;
        // StartDash reads the host's input manager. Keep the guest's movement heading instead.
        const auto heading = lastMoveDirections.find(playerID);
        const auto facing = getInstanceVariable(actor, GML_direction);
        if (heading != lastMoveDirections.end()) {
            const auto [horizontal, vertical] = heading->second;
            const auto direction = g_ModuleInterface->CallBuiltin("point_direction", {0, 0, horizontal, vertical});
            setInstanceVariable(actor, GML_dashDirection, direction);
        } else if (numeric(facing) && std::isfinite(facing.ToDouble())) {
            setInstanceVariable(actor, GML_dashDirection, facing);
        }
    }
    remaining[playerID] = frames;
    return true;
}
}
