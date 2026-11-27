#include <WS2tcpip.h>
#include "TeamRunStats.h"
#include "TeamOverview.h"
#include "TeamRevives.h"
#include "TeamSync.h"
#include "ModuleMain.h"
#include "ScriptFunctions.h"
#include "NetworkFunctions.h"
#include "MessageStructs.h"
#include "CommonFunctions.h"
#include <map>
#include <optional>
#include <sstream>
#include <iomanip>
#include <string>
#include <utility>
#include <vector>
#include <set>
#include <climits>

namespace TeamRunStats {
namespace {
using Json = nlohmann::json;
using YYTK::CInstance;
using YYTK::RValue;
constexpr double maximumTotal = 1.0e18;
constexpr std::uint64_t maximumFrames = (1ull << 53) - 1;
constexpr double maximumCoins = 9007199254740991.0;
const char* coverage = "Effective HP changes through hooked damage/heal paths; healing belongs to recipient";
struct Totals {
    std::string name;
    double damage = 0, damageTaken = 0, healingReceived = 0;
    std::uint64_t aliveFrames = 0, rescues = 0;
    bool damagePartial = false, healingPartial = false;
};
struct HealthFrame {
    CInstance* victim = nullptr; // Compare identities only; never dereference after the call.
    int instanceID = -1;
    std::uint32_t playerID = 0;
    double before = 0, maximum = 0, nestedDelta = 0;
    bool playerVictim = false, valid = false;
};
std::map<std::uint32_t, Totals> totals;
std::vector<HealthFrame> damageFrames, healingFrames;
std::size_t damageOverflow = 0, healingOverflow = 0;
std::uint64_t runOrdinal = 0;
std::uint32_t previousClock = 0, finishedClock = 0;
int currentManager = -1, finishedManager = -1;
bool haveClock = false, active = false, visible = false;
bool remoteAvailable = false, remoteConnected = false;
bool reportIsRemote = false;
std::uint64_t missingDamageObservations = 0, missingHealingObservations = 0;
double unattributedDamage = 0;
double coinPayout = 0;
std::uint64_t creditedRun = 0;
struct CoinSample {
    std::uint64_t run;
    int manager;
    double balance;
};
std::optional<CoinSample> beforeDefeatPayout, beforeClearPayout;
PFUNC_YYGMLScript savePlayerSave = nullptr;
Json remoteReport;
DWORD gameThread = 0;

bool thread() {
    if (!gameThread) gameThread = GetCurrentThreadId();
    return gameThread == GetCurrentThreadId() && g_ModuleInterface != nullptr;
}
bool number(const RValue& value, double& output) {
    if (value.m_Kind != YYTK::VALUE_REAL && value.m_Kind != YYTK::VALUE_INT32 && value.m_Kind != YYTK::VALUE_INT64) return false;
    output = value.ToDouble();
    return std::isfinite(output);
}
int instanceID(const RValue& value) {
    if (!g_ModuleInterface->CallBuiltin("instance_exists", {value}).ToBoolean()) return -1;
    const auto id = g_ModuleInterface->CallBuiltin("variable_instance_get", {value, "id"});
    if (id.m_Kind == YYTK::VALUE_REF) return id.ToInt32();
    double numeric = 0;
    return number(id, numeric) && numeric >= 0 && numeric <= INT_MAX && std::floor(numeric) == numeric ? static_cast<int>(numeric) : -1;
}
bool health(int id, double& current, double* maximum = nullptr) {
    if (id < 0 || !g_ModuleInterface->CallBuiltin("instance_exists", {id}).ToBoolean() ||
        !g_ModuleInterface->CallBuiltin("variable_instance_exists", {id, "currentHP"}).ToBoolean() ||
        !number(g_ModuleInterface->CallBuiltin("variable_instance_get", {id, "currentHP"}), current)) return false;
    // Downed actors keep native HP1 so the existing game can render them.
    // Contribution math and survival must use logical zero health instead.
    for (const auto& player : playerMap)
        if (TeamRevives::IsDowned(player.first) && instanceID(player.second) == id) { current = 0; break; }
    return !maximum || (g_ModuleInterface->CallBuiltin("variable_instance_exists", {id, "HP"}).ToBoolean() &&
        number(g_ModuleInterface->CallBuiltin("variable_instance_get", {id, "HP"}), *maximum) && *maximum > 0);
}
std::string safeName(std::string value, std::size_t maximum = 72) {
    if (value.size() > maximum) {
        std::size_t end = maximum;
        while (end && (static_cast<unsigned char>(value[end]) & 0xC0) == 0x80) --end;
        value.resize(end);
    }
    for (auto& ch : value) if (static_cast<unsigned char>(ch) < 32 || ch == '#') ch = ' ';
    return value;
}
std::string amount(double value, bool partial = false) {
    std::ostringstream output;
    if (value >= 1.0e9) output << std::fixed << std::setprecision(1) << value / 1.0e9 << 'B';
    else if (value >= 1.0e6) output << std::fixed << std::setprecision(1) << value / 1.0e6 << 'M';
    else if (value >= 1.0e4) output << std::fixed << std::setprecision(1) << value / 1.0e3 << 'K';
    else output << std::fixed << std::setprecision(0) << value;
    if (partial) output << '*';
    return output.str();
}
void add(double& destination, double delta, bool& partial) {
    if (!std::isfinite(delta) || delta < 0 || delta > maximumTotal - destination) { partial = true; return; }
    destination += delta;
}
void invalidate(std::vector<HealthFrame>& frames) {
    for (auto& frame : frames) {
        frame.valid = false;
        const auto owner = totals.find(frame.playerID);
        if (owner != totals.end()) owner->second.damagePartial = owner->second.healingPartial = true;
    }
}
void invalidateVictim(std::vector<HealthFrame>& frames, int id) {
    for (auto& frame : frames) if (frame.instanceID == id) frame.valid = false;
}
struct DrawState {
    RValue color, alpha, font, horizontal, vertical;
    DrawState() : color(g_ModuleInterface->CallBuiltin("draw_get_color", {})),
        alpha(g_ModuleInterface->CallBuiltin("draw_get_alpha", {})),
        font(g_ModuleInterface->CallBuiltin("draw_get_font", {})),
        horizontal(g_ModuleInterface->CallBuiltin("draw_get_halign", {})),
        vertical(g_ModuleInterface->CallBuiltin("draw_get_valign", {})) {}
    ~DrawState() {
        g_ModuleInterface->CallBuiltin("draw_set_color", {color});
        g_ModuleInterface->CallBuiltin("draw_set_alpha", {alpha});
        g_ModuleInterface->CallBuiltin("draw_set_font", {font});
        g_ModuleInterface->CallBuiltin("draw_set_halign", {horizontal});
        g_ModuleInterface->CallBuiltin("draw_set_valign", {vertical});
    }
};
void text(double x, double y, std::string value, double width, double scale) {
    value = safeName(std::move(value), 240);
    while (!value.empty() && g_ModuleInterface->CallBuiltin("string_width", {value.c_str()}).ToDouble() * scale > width) {
        if (value.ends_with("...")) value.resize(value.size() - 3);
        if (value.empty()) break;
        auto end = value.size() - 1;
        while (end && (static_cast<unsigned char>(value[end]) & 0xC0) == 0x80) --end;
        value.resize(end);
        if (value.empty()) break;
        value += "...";
    }
    g_ModuleInterface->CallBuiltin("draw_text_transformed", {x, y, value.c_str(), scale, scale, 0});
}
void rectangle(double left, double top, double right, double bottom, int color, double alpha = 1.0) {
    g_ModuleInterface->CallBuiltin("draw_set_color", {color});
    g_ModuleInterface->CallBuiltin("draw_set_alpha", {alpha});
    g_ModuleInterface->CallBuiltin("draw_rectangle", {left, top, right, bottom, false});
}
bool boolField(int id, const char* name) {
    return id >= 0 && g_ModuleInterface->CallBuiltin("variable_instance_exists", {id, name}).ToBoolean() &&
        g_ModuleInterface->CallBuiltin("variable_instance_get", {id, name}).ToBoolean();
}
bool validTotal(const Json& row, const char* key) {
    const auto found = row.find(key);
    return found != row.end() && found->is_number() && std::isfinite(found->get<double>()) &&
        found->get<double>() >= 0 && found->get<double>() <= maximumTotal;
}

bool readCoins(RValue& save, double& coins) {
    save = g_ModuleInterface->CallBuiltin("variable_global_get", {"PlayerSave"});
    if (save.m_Kind != YYTK::VALUE_REF && save.m_Kind != YYTK::VALUE_REAL &&
        save.m_Kind != YYTK::VALUE_INT32 && save.m_Kind != YYTK::VALUE_INT64) return false;
    return number(g_ModuleInterface->CallBuiltin("ds_map_find_value", {save, "holoCoins"}), coins) &&
        coins >= 0 && coins <= maximumCoins;
}

std::optional<CoinSample> readHostCoins(CInstance* self) {
    if (!thread() || !hasConnected || !isHost || !self || !runOrdinal || coinPayout > 0) return std::nullopt;
    const int manager = instanceID(RValue(self));
    if (manager < 0 || (!active && manager != finishedManager)) return std::nullopt;
    RValue save;
    double coins = 0;
    if (!readCoins(save, coins)) return std::nullopt;
    return CoinSample{runOrdinal, manager, coins};
}

void recordNativePayout(std::optional<CoinSample>& before, const char* endFlag) {
    const auto sample = std::exchange(before, std::nullopt);
    if (!sample || !thread() || !hasConnected || !isHost || sample->run != runOrdinal || coinPayout > 0 ||
        !boolField(sample->manager, endFlag)) return;
    RValue save;
    double after = 0;
    if (readCoins(save, after) && after > sample->balance) {
        coinPayout = after - sample->balance;
        TeamSync::MarkCoinPayout(runOrdinal);
        if (active) {
            currentManager = sample->manager;
            FinishRun();
        } else TeamSync::Flush();
    }
}

RValue& defeatPayoutBefore(CInstance* self, CInstance*, RValue& result, int, RValue**) {
    beforeDefeatPayout = readHostCoins(self);
    return result;
}

RValue& defeatPayoutAfter(CInstance*, CInstance*, RValue& result, int, RValue**) {
    recordNativePayout(beforeDefeatPayout, "gameOvered");
    return result;
}

void clearPayoutBefore(CodeEventArgs& args) { beforeClearPayout = readHostCoins(std::get<0>(args)); }

void clearPayoutAfter(CodeEventArgs&) {
    recordNativePayout(beforeClearPayout, "gameWon");
}

void saveGuestPayout(const Json& report, std::uint64_t run) {
    if (!hasConnected || clientID <= 0 || run <= creditedRun || !report.contains("coin_payout") ||
        !savePlayerSave || !globalInstance) return;
    const auto& rows = report["rows"];
    if (std::none_of(rows.begin(), rows.end(), [](const Json& row) { return row["player_id"] == clientID; })) return;
    if (!g_ModuleInterface->CallBuiltin("variable_global_exists", {"isResettingSave"}).ToBoolean() ||
        g_ModuleInterface->CallBuiltin("variable_global_get", {"isResettingSave"}).ToBoolean()) return;
    RValue save;
    double coins = 0;
    if (!readCoins(save, coins)) return;
    const double updated = coins + report["coin_payout"].get<double>();
    if (!std::isfinite(updated) || updated <= coins || updated > maximumCoins) return;
    RValue result;
    if (!Aurie::AurieSuccess(g_ModuleInterface->CallBuiltinEx(
        result, "ds_map_set", nullptr, nullptr, {save, "holoCoins", updated}))) return;
    savePlayerSave(globalInstance, nullptr, result, 0, nullptr);
    creditedRun = run;
}
}

bool RegisterCoinPayoutHooks() {
    return Aurie::AurieSuccess(callbackManagerInterfacePtr->RegisterScriptFunctionCallback(MODNAME,
        "gml_Script_SavePlayerSave", nullptr, nullptr, &savePlayerSave)) &&
        Aurie::AurieSuccess(callbackManagerInterfacePtr->RegisterScriptFunctionCallback(MODNAME,
            "gml_Script_GameOver@gml_Object_obj_PlayerManager_Create_0", defeatPayoutBefore, defeatPayoutAfter, nullptr)) &&
        Aurie::AurieSuccess(callbackManagerInterfacePtr->RegisterCodeEventCallback(MODNAME,
            "gml_Object_obj_PlayerManager_Alarm_0", clearPayoutBefore, clearPayoutAfter));
}

void BeginRun() {
    if (!thread() || !hasConnected || !isHost) return;
    ++runOrdinal;
    totals.clear(); damageFrames.clear(); healingFrames.clear();
    damageOverflow = healingOverflow = 0;
    previousClock = 0; haveClock = false; currentManager = -1;
    visible = false; active = true; reportIsRemote = false;
    missingDamageObservations = missingHealingObservations = 0;
    unattributedDamage = 0;
    coinPayout = 0;
    // Sorted IDs make a capped party deterministic. Freeze identities at the
    // boundary: missing creators and IDs reused by another run cannot inherit.
    std::map<std::uint32_t, std::string> names;
    for (const auto& row : lobbyPlayerDataMap) names.emplace(row.first, TeamOverview::PlayerName(row.first));
    for (const auto& row : names) {
        if (totals.size() == 4) break;
        Totals entry;
        entry.name = safeName(row.second);
        if (entry.name.empty()) entry.name = "Player " + std::to_string(row.first);
        totals.emplace(row.first, std::move(entry));
    }
}

void FinishRun() {
    if (!thread() || !active) return;
    active = false; visible = true;
    finishedManager = currentManager; finishedClock = timeNum;
    damageFrames.clear(); healingFrames.clear();
    damageOverflow = healingOverflow = 0;
    TeamSync::Flush();
}

void Tick() {
    if (!thread()) return;
    try {
        if ((!IsWaitingForParty() || HasFinalReport()) &&
            g_ModuleInterface->CallBuiltin("keyboard_check_pressed", {0x76}).ToBoolean()) SetVisible(!visible); // F7
        if (!hasConnected) { if (active) FinishRun(); return; }
        if (!isHost) return;
        RValue room;
        if (!Aurie::AurieSuccess(g_ModuleInterface->GetBuiltin("room", nullptr, NULL_INDEX, room)) || room.ToInt32() == rmTitle) return;
        int manager = -1;
        if (objPlayerManagerIndex >= 0 && g_ModuleInterface->CallBuiltin("instance_number", {objPlayerManagerIndex}).ToInt32() == 1)
            manager = instanceID(g_ModuleInterface->CallBuiltin("instance_find", {objPlayerManagerIndex, 0}));
        if (manager < 0 || playerMap.empty()) return;
        const bool ended = boolField(manager, "gameOvered") || boolField(manager, "gameWon");
        // A finished manager remains on screen during game over. It must not
        // create a new run every frame. Retry replaces it or resets the clock.
        if (!active && !ended && (manager != finishedManager || timeNum < finishedClock)) BeginRun();
        if (!active) return;
        currentManager = manager;
        if (ended) { FinishRun(); return; }
        if (!haveClock) { previousClock = timeNum; haveClock = true; return; }
        const std::uint32_t elapsed = timeNum >= previousClock ? timeNum - previousClock : 0;
        previousClock = timeNum;
        // Pauses do not advance the synchronized game clock. Do not fabricate
        // survival for resets or long intervals where the player was unobserved.
        if (elapsed == 0 || elapsed > 60) return;
        for (auto& row : totals) {
            const auto player = playerMap.find(row.first);
            if (player == playerMap.end()) continue;
            double hp = 0;
            if (!TeamRevives::IsDowned(row.first) && health(instanceID(player->second), hp) && hp > 0 && row.second.aliveFrames <= maximumFrames - elapsed)
                row.second.aliveFrames += elapsed;
        }
    } catch (...) { for (auto& row : totals) row.second.damagePartial = row.second.healingPartial = true; }
}

bool IsVisible() { return thread() && visible; }
bool HasFinalReport() {
    if (!thread()) return false;
    if (!isHost && reportIsRemote && remoteAvailable)
        return remoteReport.value("run", std::uint64_t(0)) != 0 && !remoteReport.value("active", true);
    return runOrdinal != 0 && !active;
}
void SetVisible(bool value) {
    if (!thread()) return;
    visible = value;
}
std::uint64_t RunOrdinal() {
    if (!thread()) return 0;
    return !isHost && reportIsRemote && remoteAvailable ? remoteReport.value("run", std::uint64_t(0)) : runOrdinal;
}
Json Snapshot() {
    if (!thread()) return nullptr;
    if (!isHost && reportIsRemote && remoteAvailable) return remoteReport;
    Json rows = Json::array();
    for (const auto& row : totals) rows.push_back({{"player_id", row.first}, {"name", row.second.name},
        {"damage", row.second.damage}, {"damage_taken", row.second.damageTaken}, {"healing_received", row.second.healingReceived},
        {"alive_frames", row.second.aliveFrames}, {"rescues", row.second.rescues}, {"damage_partial", row.second.damagePartial}, {"healing_partial", row.second.healingPartial}});
    Json report = {{"schema", 1}, {"run", runOrdinal}, {"active", active}, {"rows", rows}, {"coverage", coverage},
        {"missing_damage_observations", missingDamageObservations}, {"missing_healing_observations", missingHealingObservations},
        {"unattributed_damage", unattributedDamage}};
    if (!active && coinPayout > 0) report["coin_payout"] = coinPayout;
    return report;
}
bool ValidateRemote(const Json& report) {
    try {
        if (!report.is_object() || report.value("schema", 0) != 1 || !report.contains("run") ||
            !report["run"].is_number_unsigned() || !report.contains("active") || !report["active"].is_boolean() ||
            !report.contains("rows") || !report["rows"].is_array() || report["rows"].size() > 4) return false;
        std::set<std::uint32_t> ids;
        for (const auto& row : report["rows"]) {
            if (!row.is_object() || !row.contains("player_id") || !row["player_id"].is_number_unsigned() ||
                row["player_id"].get<std::uint64_t>() > UINT32_MAX || !ids.insert(row["player_id"].get<std::uint32_t>()).second ||
                !row.contains("name") || !row["name"].is_string() || row["name"].get_ref<const std::string&>().size() > 72 ||
                !validTotal(row, "damage") || !validTotal(row, "damage_taken") || !validTotal(row, "healing_received") ||
                !row.contains("alive_frames") || !row["alive_frames"].is_number_unsigned() || row["alive_frames"].get<std::uint64_t>() > maximumFrames ||
                !row.contains("damage_partial") || !row["damage_partial"].is_boolean() ||
                !row.contains("healing_partial") || !row["healing_partial"].is_boolean()) return false;
            if (row.contains("rescues") && (!row["rescues"].is_number_unsigned() || row["rescues"].get<std::uint64_t>() > maximumFrames)) return false;
        }
        const auto ordinal = report["run"].get<std::uint64_t>();
        if (ordinal == 0 && (!report["rows"].empty() || report["active"] == true)) return false;
        if (report.contains("coin_payout") && (ordinal == 0 || report["active"] == true ||
            !validTotal(report, "coin_payout") || report["coin_payout"].get<double>() <= 0 ||
            report["coin_payout"].get<double>() > maximumCoins)) return false;
        for (const auto* key : {"missing_damage_observations", "missing_healing_observations"})
            if (report.contains(key) && (!report[key].is_number_unsigned() || report[key].get<std::uint64_t>() > maximumFrames)) return false;
        if (report.contains("unattributed_damage") && !validTotal(report, "unattributed_damage")) return false;
        return true;
    } catch (...) { return false; }
}
bool ApplyRemote(const Json& report) {
    if (!thread() || isHost) return false;
    try {
        if (!ValidateRemote(report)) return false;
        const auto ordinal = report["run"].get<std::uint64_t>();
        // A new party's pre-run snapshot must not erase a guest's last report.
        if (ordinal == 0 && remoteAvailable && remoteReport.value("run", std::uint64_t(0)) != 0) return true;
        const bool wasActive = remoteAvailable && remoteReport.value("active", false);
        const bool changedRun = !remoteAvailable || !remoteConnected || remoteReport.value("run", std::uint64_t(0)) != ordinal;
        Json accepted = report;
        accepted["coverage"] = coverage; // Remote free text never becomes UI markup.
        for (auto& row : accepted["rows"]) row["name"] = safeName(row["name"].get<std::string>());
        remoteReport = std::move(accepted);
        remoteAvailable = remoteConnected = true;
        reportIsRemote = true;
        if (ordinal && remoteReport["active"] == true && changedRun) SetVisible(false);
        if (ordinal && remoteReport["active"] == false && (wasActive || changedRun)) SetVisible(true);
        saveGuestPayout(remoteReport, ordinal);
        return true;
    } catch (...) { return false; }
}
void ResetRemoteSession() {
    if (thread()) {
        remoteConnected = false;
        creditedRun = 0;
    }
}

void BeginDamage(CInstance* victim, std::uint32_t playerID, bool playerVictim) {
    if (!thread() || !active || !hasConnected || !isHost) return;
    if (damageOverflow || damageFrames.size() >= 64) { ++damageOverflow; invalidate(damageFrames); return; }
    HealthFrame frame;
    frame.victim = victim; frame.instanceID = victim ? instanceID(RValue(victim)) : -1;
    frame.playerID = playerID; frame.playerVictim = playerVictim;
    frame.valid = health(frame.instanceID, frame.before);
    damageFrames.push_back(frame);
    const auto owner = totals.find(playerID);
    if (!frame.valid && owner != totals.end()) owner->second.damagePartial = true;
}
void EndDamage(CInstance* victim) {
    if (!thread()) return;
    if (damageOverflow) { --damageOverflow; return; }
    if (damageFrames.empty()) return;
    const auto frame = damageFrames.back(); damageFrames.pop_back();
    if (victim != frame.victim) { invalidate(damageFrames); return; }
    double after = 0;
    const bool gone = frame.instanceID >= 0 && !g_ModuleInterface->CallBuiltin("instance_exists", {frame.instanceID}).ToBoolean();
    const bool observed = gone || health(frame.instanceID, after);
    if (!frame.valid || !observed) {
        if (missingDamageObservations < maximumFrames) ++missingDamageObservations;
        const auto owner = totals.find(frame.playerID);
        if (owner != totals.end()) owner->second.damagePartial = true;
        invalidateVictim(damageFrames, frame.instanceID);
        return;
    }
    const double total = DamageDelta(frame.before, after);
    const double exclusive = ExclusiveDelta(total, frame.nestedDelta);
    const auto owner = totals.find(frame.playerID);
    if (owner != totals.end()) {
        if (frame.playerVictim) add(owner->second.damageTaken, exclusive, owner->second.damagePartial);
        else add(owner->second.damage, exclusive, owner->second.damagePartial);
    } else if (!frame.playerVictim) {
        bool ignored = false;
        add(unattributedDamage, exclusive, ignored);
    }
    // Subtract inclusive nested changes only from the nearest same-victim call.
    // Different victims and unknown creators never credit the outer creator.
    for (auto parent = damageFrames.rbegin(); parent != damageFrames.rend(); ++parent)
        if (parent->instanceID == frame.instanceID) { parent->nestedDelta += total; break; }
}
void BeginHeal(const RValue& recipient, std::uint32_t recipientID) {
    if (!thread() || !active || !hasConnected || !isHost) return;
    if (healingOverflow || healingFrames.size() >= 64) { ++healingOverflow; invalidate(healingFrames); return; }
    HealthFrame frame;
    frame.playerID = recipientID; frame.instanceID = instanceID(recipient);
    frame.valid = health(frame.instanceID, frame.before, &frame.maximum);
    healingFrames.push_back(frame);
    const auto owner = totals.find(recipientID);
    if (!frame.valid && owner != totals.end()) owner->second.healingPartial = true;
}
void EndHeal() {
    if (!thread()) return;
    if (healingOverflow) { --healingOverflow; return; }
    if (healingFrames.empty()) return;
    const auto frame = healingFrames.back(); healingFrames.pop_back();
    double after = 0;
    const bool observed = health(frame.instanceID, after);
    const auto recipient = totals.find(frame.playerID);
    if (!frame.valid || !observed) {
        if (missingHealingObservations < maximumFrames) ++missingHealingObservations;
        if (recipient != totals.end()) recipient->second.healingPartial = true;
        invalidateVictim(healingFrames, frame.instanceID);
        return;
    }
    const double total = HealingDelta(frame.before, after, frame.maximum);
    if (recipient != totals.end()) add(recipient->second.healingReceived, ExclusiveDelta(total, frame.nestedDelta), recipient->second.healingPartial);
    for (auto parent = healingFrames.rbegin(); parent != healingFrames.rend(); ++parent)
        if (parent->instanceID == frame.instanceID) { parent->nestedDelta += total; break; }
}

void RecordRescue(std::uint32_t rescuerID) {
    if (!thread() || !active || !hasConnected || !isHost || TeamRevives::IsDowned(rescuerID)) return;
    const auto rescuer = totals.find(rescuerID);
    if (rescuer != totals.end() && rescuer->second.rescues < maximumFrames) ++rescuer->second.rescues;
}

void Draw() {
    if (!thread() || !visible) return;
    try {
        DrawState saved;
        const double width = g_ModuleInterface->CallBuiltin("display_get_gui_width", {}).ToDouble();
        const double height = g_ModuleInterface->CallBuiltin("display_get_gui_height", {}).ToDouble();
        if (!std::isfinite(width) || !std::isfinite(height) || width < 320 || height < 260) return;
        const bool useRemote = reportIsRemote && remoteAvailable;
        const auto report = useRemote ? remoteReport : Snapshot();
        const auto ordinal = report.value("run", std::uint64_t(0));
        const auto rowCount = report["rows"].size();
        const bool waitingForReport = !isHost && hasConnected && !useRemote;
        const bool hasReport = !waitingForReport && ordinal != 0;
        const double panelWidth = std::floor(std::clamp(width * 0.52, 240.0, 360.0));
        constexpr double rowHeight = 14.0;
        const double panelHeight = hasReport ? 71.0 + rowHeight * rowCount : 44.0;
        RValue room;
        const bool atTitle = Aurie::AurieSuccess(g_ModuleInterface->GetBuiltin("room", nullptr, NULL_INDEX, room)) &&
            room.ToInt32() == rmTitle;
        const double x = std::floor(width - panelWidth - 8.0);
        const double y = atTitle ? std::floor(height - panelHeight - 8.0) : 4.0;
        const double rightEdge = x + panelWidth, bottom = y + panelHeight;
        const double inner = panelWidth - 16.0;

        // GameMaker stores these colors in BGR order.
        constexpr int backing = 0x261A12, border = 0x554033, header = 0x38271A;
        constexpr int accent = 0xF5DA80, primary = 0xF4EFE7, secondary = 0xC7B8A8;
        rectangle(x, y, rightEdge, bottom, backing, 0.90);
        rectangle(x + 1, y + 1, rightEdge - 1, y + 18, header, 0.94);
        g_ModuleInterface->CallBuiltin("draw_set_color", {border});
        g_ModuleInterface->CallBuiltin("draw_set_alpha", {1.0});
        g_ModuleInterface->CallBuiltin("draw_rectangle", {x, y, rightEdge, bottom, true});
        rectangle(x + 1, y + 1, x + 2, y + 17, accent);
        rectangle(x + 1, y + 18, rightEdge - 1, y + 19, border);

        const auto pixelFont = g_ModuleInterface->CallBuiltin("asset_get_index", {"englishPixel"});
        const bool usePixelFont = pixelFont.ToInt32() >= 0;
        g_ModuleInterface->CallBuiltin("draw_set_font", {usePixelFont ? pixelFont : RValue(-1)});
        const double scale = usePixelFont ? 1.0 : 0.78;
        g_ModuleInterface->CallBuiltin("draw_set_halign", {0});
        g_ModuleInterface->CallBuiltin("draw_set_valign", {0});
        const double nameX = x + 8.0;
        g_ModuleInterface->CallBuiltin("draw_set_color", {accent});
        text(nameX, y + 5, "TEAM RUN REPORT", inner - 56, scale);
        g_ModuleInterface->CallBuiltin("draw_set_halign", {2});
        g_ModuleInterface->CallBuiltin("draw_set_color", {secondary});
        text(rightEdge - 8.0, y + 5, "F7 close", 56, scale);
        g_ModuleInterface->CallBuiltin("draw_set_halign", {0});
        if (!hasReport) {
            text(nameX, y + 26, waitingForReport ? "Waiting for the host's report..." : "No recorded co-op run yet.", inner, scale);
            return;
        }
        text(nameX, y + 24, "Run " + std::to_string(ordinal) + (report.value("active", false) ? " - in progress" : " - ended") +
            (useRemote && !remoteConnected ? " (last host snapshot)" : ""), inner, scale);
        const double damageX = nameX + std::floor(inner * 0.28), takenX = nameX + std::floor(inner * 0.48);
        const double healingX = nameX + std::floor(inner * 0.65), timeX = nameX + std::floor(inner * 0.83);
        const double right = nameX + inner;
        const double headings = y + 37;
        g_ModuleInterface->CallBuiltin("draw_set_color", {accent});
        text(nameX, headings, "Player", damageX - nameX - 4, scale);
        text(damageX, headings, "Damage", takenX - damageX - 4, scale);
        text(takenX, headings, "Taken", healingX - takenX - 4, scale);
        text(healingX, headings, "Heal in", timeX - healingX - 4, scale);
        text(timeX, headings, "Alive", right - timeX, scale);
        rectangle(nameX, y + 48, right, y + 49, border);
        g_ModuleInterface->CallBuiltin("draw_set_color", {primary});
        double rowY = y + 53;
        for (const auto& row : report["rows"]) {
            text(nameX, rowY, row["name"].get<std::string>(), damageX - nameX - 4, scale);
            text(damageX, rowY, amount(row["damage"].get<double>(), row["damage_partial"].get<bool>()), takenX - damageX - 4, scale);
            text(takenX, rowY, amount(row["damage_taken"].get<double>(), row["damage_partial"].get<bool>()), healingX - takenX - 4, scale);
            text(healingX, rowY, amount(row["healing_received"].get<double>(), row["healing_partial"].get<bool>()), timeX - healingX - 4, scale);
            text(timeX, rowY, std::to_string(row["alive_frames"].get<std::uint64_t>() / 60) + "s", right - timeX, scale);
            rowY += rowHeight;
        }
        rectangle(nameX, rowY, right, rowY + 1, border);
        g_ModuleInterface->CallBuiltin("draw_set_color", {secondary});
        text(nameX, rowY + 5, "* Partial stats  |  Alive excludes down time", inner, scale);
    } catch (...) { visible = false; }
}
}
