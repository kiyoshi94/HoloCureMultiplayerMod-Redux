#include <WS2tcpip.h>
#include "TeamRevives.h"
#include "TeamReviveModel.h"
#include "TeamRunStats.h"
#include "TeamSync.h"
#include "ModuleMain.h"
#include "ScriptFunctions.h"
#include "NetworkFunctions.h"
#include "CodeEvents.h"
#include "steam/steam_api.h"
#include <array>
#include <climits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

extern std::unordered_map<uint32_t, uint64> clientIDToSteamIDMap;
extern std::unordered_map<uint64, steamConnection> steamIDToConnectionMap;
extern std::vector<uint32_t> curPlayerIDStack;
extern bool isInBaseMobOnDeath;
extern bool isSteamInitialized;

namespace TeamRevives {
namespace {
using Json = nlohmann::json;
using YYTK::RValue;
using YYTK::CInstance;
using TeamReviveModel::noPlayer;
TeamReviveModel::Model model;
DWORD gameThread = 0;
bool enabled = false, pendingNativeDefeat = false;
std::uint64_t run = 0;
YYTK::PFUNC_YYGMLScript originalDeath = nullptr;
Json remote = {{"schema", 2}, {"enabled", false}, {"rows", Json::array()}};
std::string lastError;
std::set<int> encounterMembers;
std::uint64_t encounterSerial = 0, currentEncounter = 0, startingBossKills = 0;
std::uint32_t emptyBossSince = 0, lastBossScan = UINT32_MAX;

std::uint32_t spectator = noPlayer, remoteAtFrame = 0;
std::set<int> hiddenActors;
struct Visual { int instance = -1; RValue alpha, blend; };
std::map<CInstance*, std::vector<Visual>> visuals;
Json lastDeath = nullptr;
struct DamageCall { CInstance* self = nullptr; std::uint32_t owner = noPlayer; int instance = -1; double before = 0; bool valid = false, blocked = false; };
std::vector<DamageCall> damageCalls;
unsigned damageOverflow = 0;

bool thread() {
    if (!gameThread) gameThread = GetCurrentThreadId();
    return GetCurrentThreadId() == gameThread && g_ModuleInterface != nullptr;
}
bool number(const RValue& value, double& out) {
    if (value.m_Kind != YYTK::VALUE_REAL && value.m_Kind != YYTK::VALUE_INT32 && value.m_Kind != YYTK::VALUE_INT64) return false;
    out = value.ToDouble(); return std::isfinite(out);
}
int instanceID(const RValue& value) {
    if (!g_ModuleInterface->CallBuiltin("instance_exists", {value}).ToBoolean()) return -1;
    const auto id = g_ModuleInterface->CallBuiltin("variable_instance_get", {value, "id"});
    if (id.m_Kind == YYTK::VALUE_REF) return id.ToInt32();
    double raw = 0;
    return number(id, raw) && raw >= 0 && raw <= INT_MAX && std::floor(raw) == raw ? static_cast<int>(raw) : -1;
}
bool field(int id, const char* name, double& out) {
    return id >= 0 && g_ModuleInterface->CallBuiltin("instance_exists", {id}).ToBoolean() &&
        g_ModuleInterface->CallBuiltin("variable_instance_exists", {id, name}).ToBoolean() &&
        number(g_ModuleInterface->CallBuiltin("variable_instance_get", {id, name}), out);
}
std::uint32_t owner(int id) {
    if (id < 0) return noPlayer;
    for (const auto& player : playerMap) if (instanceID(player.second) == id) return player.first;
    return noPlayer;
}
bool peerConnected(std::uint32_t id) {
    if (id == 0) return true;
    const auto mapping = clientIDToSteamIDMap.find(id);
    if (mapping == clientIDToSteamIDMap.end()) return false;
    if (mapping->second != 0) {
        if (!isSteamInitialized) return false;
        const auto connection = steamIDToConnectionMap.find(mapping->second);
        if (connection == steamIDToConnectionMap.end()) return false;
        SteamNetConnectionRealTimeStatus_t status{};
        const auto result = SteamNetworkingSockets()->GetConnectionRealTimeStatus(connection->second.curConnection, &status, 0, nullptr);
        if (result == k_EResultNoConnection) return false;
        if (result != k_EResultOK) return true;
        // Finding a replacement route does not remove a living teammate from
        // the party. Only terminal connection states count as a disconnect.
        return status.m_eState != k_ESteamNetworkingConnectionState_None &&
            status.m_eState != k_ESteamNetworkingConnectionState_ClosedByPeer &&
            status.m_eState != k_ESteamNetworkingConnectionState_ProblemDetectedLocally;
    }
    const auto connection = clientSocketMap.find(id);
    if (connection == clientSocketMap.end() || connection->second == INVALID_SOCKET) return false;
    fd_set readable; FD_ZERO(&readable); FD_SET(connection->second, &readable);
    timeval noWait{};
    const auto ready = select(0, &readable, nullptr, nullptr, &noWait);
    if (ready < 0) return false;
    if (ready == 0) return true;
    char ignored = 0;
    const auto peek = recv(connection->second, &ignored, 1, MSG_PEEK);
    return peek > 0 || (peek == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK);
}
std::vector<TeamReviveModel::Player> samples() {
    std::vector<TeamReviveModel::Player> result;
    for (const auto& player : playerMap) {
        if (result.size() == 4) break;
        TeamReviveModel::Player p;
        p.id = player.first;
        const int id = instanceID(player.second);
        p.live = id >= 0 && field(id, "x", p.x) && field(id, "y", p.y) && field(id, "currentHP", p.hp) && field(id, "HP", p.maximum);
        p.connected = lobbyPlayerDataMap.find(p.id) != lobbyPlayerDataMap.end() && peerConnected(p.id);
        result.push_back(p);
    }
    return result;
}
void writeHP(int id, double hp) { g_ModuleInterface->CallBuiltin("variable_instance_set", {id, "currentHP", hp}); }
bool flag(int id, const char* name) {
    return g_ModuleInterface->CallBuiltin("variable_instance_exists", {id, name}).ToBoolean() &&
        g_ModuleInterface->CallBuiltin("variable_instance_get", {id, name}).ToBoolean();
}
void retainActor(int id, bool returning = false) {
    // Only update native fields the retained player actually owns.
    for (const auto* name : {"isDead", "isAlive", "canControl"}) {
        if (!returning && std::string(name) == "canControl") continue;
        if (g_ModuleInterface->CallBuiltin("variable_instance_exists", {id, name}).ToBoolean())
            g_ModuleInterface->CallBuiltin("variable_instance_set", {id, name, std::string(name) != "isDead"});
    }
}
// Native boss flags establish membership. The game's own kill counters
// distinguish a defeated encounter from despawns or a room reset.
std::optional<std::uint64_t> nativeBossKills() {
    std::uint64_t total = 0;
    for (const auto* name : {"miniBossDefeated", "bossDefeated"}) {
        if (!g_ModuleInterface->CallBuiltin("variable_global_exists", {name}).ToBoolean()) return {};
        double value = 0;
        if (!number(g_ModuleInterface->CallBuiltin("variable_global_get", {name}), value) || value < 0 || value > 1.0e12) return {};
        total += static_cast<std::uint64_t>(value);
    }
    return total;
}
void clearBossTracker() { encounterMembers.clear(); currentEncounter = 0; emptyBossSince = 0; lastBossScan = UINT32_MAX; }
bool nativeBoss(const RValue& actor) {
    bool boss = false;
    for (const auto* name : {"isBoss", "miniboss"})
        boss = boss || (g_ModuleInterface->CallBuiltin("variable_instance_exists", {actor, name}).ToBoolean() &&
            g_ModuleInterface->CallBuiltin("variable_instance_get", {actor, name}).ToBoolean());
    return g_ModuleInterface->CallBuiltin("instance_exists", {actor}).ToBoolean() &&
        boss &&
        g_ModuleInterface->CallBuiltin("variable_instance_exists", {actor, "isEnemy"}).ToBoolean() &&
        g_ModuleInterface->CallBuiltin("variable_instance_get", {actor, "isEnemy"}).ToBoolean();
}
void trackBoss(const RValue& actor) {
    if (!nativeBoss(actor)) return;
    const int id = instanceID(actor);
    if (id < 0) return;
    if (!currentEncounter) {
        const auto kills = nativeBossKills();
        if (!kills || encounterSerial == UINT64_MAX) { lastError = "native_boss_counters_unavailable"; return; }
        currentEncounter = ++encounterSerial; startingBossKills = *kills;
    }
    encounterMembers.insert(id);
    model.RegisterEncounter(currentEncounter, std::vector<int>(encounterMembers.begin(), encounterMembers.end()), false, false);
    emptyBossSince = 0;
}
void scanBossEncounter(bool stageEnded) {
    if (lastBossScan != UINT32_MAX && timeNum >= lastBossScan && timeNum-lastBossScan < 5) return;
    lastBossScan = timeNum;
    const auto enemy = g_ModuleInterface->CallBuiltin("asset_get_index", {"obj_Enemy"});
    if (enemy.ToInt32() < 0) return;
    const int count = g_ModuleInterface->CallBuiltin("instance_number", {enemy}).ToInt32();
    bool remaining = false;
    for (int index=0; index<count && index<2048; ++index) {
        const auto actor = g_ModuleInterface->CallBuiltin("instance_find", {enemy,index});
        if (!nativeBoss(actor)) continue;
        remaining = true; trackBoss(actor);
    }
    if (!currentEncounter || remaining) return;
    for (const int id : encounterMembers)
        if (!g_ModuleInterface->CallBuiltin("instance_exists", {id}).ToBoolean()) model.BossDied(id);
    if (!emptyBossSince) { emptyBossSince=timeNum; return; }
    if (timeNum < emptyBossSince || timeNum-emptyBossSince < 30) return;
    const auto kills=nativeBossKills();
    if (!kills || *kills<=startingBossKills) return;
    // All simultaneously active bosses form one encounter. A later overlapping
    // boss joins it; no member's death alone grants a revival.
    model.RegisterEncounter(currentEncounter,std::vector<int>(encounterMembers.begin(),encounterMembers.end()),true,stageEnded);
    clearBossTracker();
}
void releaseWaitingForDefeat(std::uint32_t current = noPlayer) {
    pendingNativeDefeat = true;
    for (const auto& entry : model.waiting) {
        if (entry.first == current) continue;
        const auto actor=playerMap.find(entry.first);
        if (actor==playerMap.end()) continue;
        const int id=instanceID(actor->second);
        if (id<0) continue;
        writeHP(id,0);
        g_ModuleInterface->CallBuiltin("variable_instance_set", {id, "stopDeath", false});
        for (const auto* name : {"isAlive","isDead"})
            if (g_ModuleInterface->CallBuiltin("variable_instance_exists",{id,name}).ToBoolean())
                g_ModuleInterface->CallBuiltin("variable_instance_set",{id,name,std::string(name)=="isDead"});
    }
}
void defeatAfterDisconnect() {
    releaseWaitingForDefeat();
    const auto host=playerMap.find(0);
    if (host==playerMap.end() || instanceID(host->second)<0) return;
    // A disconnect does not supply a final hit or a safe enemy argument.
    // Use the native player death method with its normal defaults, after
    // rearming isAlive because the actor was retained during spectating.
    const int id = instanceID(host->second);
    retainActor(id);
    const auto method=g_ModuleInterface->CallBuiltin("variable_instance_get",{host->second,"Die"});
    if (g_ModuleInterface->CallBuiltin("is_method",{method}).ToBoolean())
        g_ModuleInterface->CallBuiltin("method_call",{method,g_ModuleInterface->CallBuiltin("array_create",{0})});
}
struct DrawState {
    RValue color, alpha, font, horizontal, vertical;
    DrawState() : color(g_ModuleInterface->CallBuiltin("draw_get_color", {})), alpha(g_ModuleInterface->CallBuiltin("draw_get_alpha", {})),
        font(g_ModuleInterface->CallBuiltin("draw_get_font", {})), horizontal(g_ModuleInterface->CallBuiltin("draw_get_halign", {})),
        vertical(g_ModuleInterface->CallBuiltin("draw_get_valign", {})) {}
    ~DrawState() {
        g_ModuleInterface->CallBuiltin("draw_set_color", {color}); g_ModuleInterface->CallBuiltin("draw_set_alpha", {alpha});
        g_ModuleInterface->CallBuiltin("draw_set_font", {font}); g_ModuleInterface->CallBuiltin("draw_set_halign", {horizontal});
        g_ModuleInterface->CallBuiltin("draw_set_valign", {vertical});
    }
};
}

void SetDeathOriginal(YYTK::PFUNC_YYGMLScript original) { originalDeath = original; }
bool IsEnabled() { return isHost ? enabled && originalDeath : remote.value("enabled", false); }
bool IsResolvingDefeat() { return isHost && pendingNativeDefeat; }
bool IsDowned(std::uint32_t player) {
    if (isHost) return enabled && model.IsDowned(player);
    if (!remote.value("enabled", false)) return false;
    for (const auto& row : remote["rows"]) if (row["player_id"] == player) return true;
    return false;
}
bool IsSpectating(std::uint32_t player) { return IsDowned(player); }
bool CanAct(std::uint32_t player) { return !IsSpectating(player); }
bool CanPickup(std::uint32_t player) { return !IsSpectating(player); }
bool IsUntargetable(std::uint32_t player) {
    if (IsSpectating(player)) return true;
    if (isHost) return enabled && model.HasGrace(player,timeNum);
    if (!remote.value("enabled",false) || !remote.contains("grace")) return false;
    const auto elapsed=timeNum>=remoteAtFrame ? timeNum-remoteAtFrame : 0;
    for (const auto& row:remote["grace"])
        if (row["player_id"]==player) return elapsed<row["remaining_frames"].get<std::uint32_t>();
    return false;
}
std::uint32_t SpectatorTarget() { return IsSpectating(static_cast<std::uint32_t>(clientID)) ? spectator : noPlayer; }
bool CycleSpectator(int direction) {
    if (!thread() || !hasConnected || !IsSpectating(static_cast<std::uint32_t>(clientID))) return false;
    std::vector<std::uint32_t> candidates;
    for (const auto& entry:playerMap) {
        double hp=0;
        if (!IsSpectating(entry.first) && field(instanceID(entry.second),"currentHP",hp) && hp>0)
            candidates.push_back(entry.first);
    }
    std::sort(candidates.begin(),candidates.end());
    if (candidates.empty()) { spectator=noPlayer; return false; }
    auto current=std::find(candidates.begin(),candidates.end(),spectator);
    if (current==candidates.end()) spectator=candidates.front();
    else {
        const auto index=static_cast<std::size_t>(current-candidates.begin());
        spectator=candidates[(index+candidates.size()+(direction<0 ? candidates.size()-1 : 1))%candidates.size()];
    }
    return true;
}
bool UpdateCamera(CInstance* camera) {
    if (!thread() || !camera || !hasConnected || !IsSpectating(static_cast<std::uint32_t>(clientID))) return false;
    const auto target=playerMap.find(spectator);
    if (target==playerMap.end() || IsSpectating(spectator)) { CycleSpectator(1); }
    const auto liveTarget=playerMap.find(spectator);
    if (liveTarget==playerMap.end()) return false;
    double x=0,y=0;
    const int targetID=instanceID(liveTarget->second);
    if (!field(targetID,"x",x) || !field(targetID,"y",y)) return false;
    // obj_Cam x/y are the exact fields already used by the base mod's guest camera.
    g_ModuleInterface->CallBuiltin("variable_instance_set",{RValue(camera),"x",x});
    g_ModuleInterface->CallBuiltin("variable_instance_set",{RValue(camera),"y",y});
    return true;
}
bool RegisterBossEncounter(std::uint64_t encounter,const std::vector<int>& members,bool complete,bool endsStage) {
    if (!thread() || !hasConnected || !isHost) return false;
    return model.RegisterEncounter(encounter,members,complete,endsStage);
}
void ObserveBossDeath(CInstance* boss) {
    if (!thread() || !enabled || !hasConnected || !isHost || !boss) return;
    const RValue actor(boss);
    if (!nativeBoss(actor)) return;
    trackBoss(actor); // Capture a one-shot kill even before the next scan.
    const int id=instanceID(actor);
    if (id>=0) model.BossDied(id);
}
bool SetEnabled(bool value) {
    if (!thread() || !hasConnected || !isHost || pendingNativeDefeat || (!value && !model.waiting.empty())) return false;
    if (value && !originalDeath) { lastError = "death_hook_unavailable"; return false; }
    enabled = value;
    TeamSync::Flush();
    return true;
}
void BeginRun() {
    if (!thread()) return;
    model.Reset(); clearBossTracker(); pendingNativeDefeat = false; damageCalls.clear(); damageOverflow = 0;
    run = TeamRunStats::RunOrdinal(); lastError.clear(); lastDeath = nullptr; spectator = noPlayer; hiddenActors.clear(); visuals.clear();
}
void Reset() {
    if (!thread()) return;
    BeginRun(); enabled = false;
    remote = {{"schema", 2}, {"enabled", false}, {"rows", Json::array()}};
}

void AfterNativeDeath(CInstance* self, CInstance* other, int count) {
    if (!thread() || !hasConnected || !isHost || !IsEnabled() || pendingNativeDefeat) return;
    const int id=self ? instanceID(RValue(self)) : -1;
    const auto player=owner(id);
    double hp=0;
    // The same native method can be used by death-effect callbacks. A live
    // player's callback is not their own death.
    if (player==noPlayer || !field(id,"currentHP",hp) || hp>0) return;
    lastDeath={{"player_id",player},{"argument_count",count},{"other",!other?"none":(other==self?"self":"another_actor")}};
    // Native lives includes the player's current life. Player.Die only spends
    // a spare life when this counter is greater than one.
    const auto nativeLives = g_ModuleInterface->CallBuiltin("variable_global_get", {"lives"});
    double lives = 0;
    const bool knownLives = number(nativeLives, lives);
    const bool nativeStop = flag(id, "stopDeath");
    lastDeath["native_lives"] = knownLives ? Json(lives) : Json(nullptr);
    lastDeath["native_lives_kind"] = static_cast<unsigned>(nativeLives.m_Kind);
    lastDeath["native_stop_death"] = nativeStop;
    if (nativeStop || !knownLives || lives > 1.0) {
        lastDeath["decision"] = nativeStop ? "native_death_prevented" :
            !knownLives ? "unknown_native_lives" : "native_extra_life";
        return;
    }
    const auto current=samples();
    if (!model.Down(player,current,timeNum)) {
        lastDeath["decision"] = "party_unavailable";
        auto& roster = lastDeath["party"] = Json::array();
        for (const auto& member : current)
            roster.push_back({{"player_id",member.id},{"connected",member.connected},
                {"live",member.live},{"hp",member.hp},{"maximum",member.maximum}});
        return;
    }
    if (model.Tick(current,timeNum).defeat) {
        lastDeath["decision"] = "party_defeated";
        releaseWaitingForDefeat(player);
        TeamSync::Flush();
        // The final death executes normally now, with its original arguments
        // and Other context. No deferred native death callback is required.
        return;
    }
    // HP alone cannot abort Die: its terminal branch tests stopDeath.
    g_ModuleInterface->CallBuiltin("variable_instance_set", {id, "stopDeath", true});
    writeHP(id,1); retainActor(id);
    lastDeath["decision"] = "spectating";
    TeamSync::Flush();
}

bool BeforeDamage(CInstance* self) {
    if (!thread()) return false;
    if (!enabled || !hasConnected || !isHost || pendingNativeDefeat) return false;
    if (damageOverflow || damageCalls.size() >= 64) { ++damageOverflow; return true; }
    DamageCall call;
    call.self = self;
    if (enabled && hasConnected && isHost && self) {
        call.instance = instanceID(RValue(self)); call.owner = owner(call.instance);
        if (call.owner != noPlayer) {
            call.blocked = model.IsDowned(call.owner) || model.HasGrace(call.owner, timeNum);
            call.valid = !call.blocked && field(call.instance, "currentHP", call.before);
        }
    }
    damageCalls.push_back(call);
    return call.blocked;
}
bool AfterDamage(CInstance* self) {
    if (!thread()) return false;
    if (damageOverflow) { --damageOverflow; return true; }
    if (damageCalls.empty()) return false;
    const auto call = damageCalls.back(); damageCalls.pop_back();
    if (call.self != self) { damageCalls.clear(); lastError = "damage_observer_mismatch"; return call.blocked; }
    double after = 0;
    (void)after; // The boss-return design has no rescue channel to interrupt.
    return call.blocked;
}

void Tick() {
    if (!thread() || !hasConnected) return;
    if (isHost && !IsWaitingForParty() && g_ModuleInterface->CallBuiltin("keyboard_check_pressed",{0x77}).ToBoolean()) SetEnabled(!enabled);
    if (run!=TeamRunStats::RunOrdinal()) BeginRun();
    if (!IsEnabled() && hiddenActors.empty()) return;
    // Hide the genuine retained actor on every peer. Its build/maps remain alive
    // for ordinary shared XP choices; no spectator clone is created.
    for (const auto& actor:playerMap) {
        const int id=instanceID(actor.second);
        if (id<0) continue;
        if (IsSpectating(actor.first)) {
            g_ModuleInterface->CallBuiltin("variable_instance_set",{id,"visible",false}); hiddenActors.insert(id);
        } else if (hiddenActors.erase(id)>0 || IsUntargetable(actor.first))
            g_ModuleInterface->CallBuiltin("variable_instance_set",{id,"visible",true});
    }
    if (IsSpectating(static_cast<std::uint32_t>(clientID))) {
        const auto target=playerMap.find(spectator);
        double hp=0;
        if (target==playerMap.end() || IsSpectating(spectator) || !field(instanceID(target->second),"currentHP",hp) || hp<=0) CycleSpectator(1);
        if (!IsWaitingForParty() && g_ModuleInterface->CallBuiltin("keyboard_check_pressed",{0x21}).ToBoolean()) CycleSpectator(-1);
        if (!IsWaitingForParty() && g_ModuleInterface->CallBuiltin("keyboard_check_pressed",{0x22}).ToBoolean()) CycleSpectator(1);
    } else spectator=noPlayer;
    if (!isHost || !enabled || pendingNativeDefeat) return;
    bool ended=false;
    if (playerManagerInstanceVar && instanceID(RValue(playerManagerInstanceVar))>=0) {
        for (const auto* name:{"gameWon","gameOvered"}) {
            const auto manager=RValue(playerManagerInstanceVar);
            if (g_ModuleInterface->CallBuiltin("variable_instance_exists",{manager,name}).ToBoolean())
                ended=ended || g_ModuleInterface->CallBuiltin("variable_instance_get",{manager,name}).ToBoolean();
        }
    }
    // Reward/level-up menus deactivate actors without removing them from the
    // party. They cannot resolve defeat or erase a waiting spectator.
    if (!ended && playerManagerInstanceVar &&
        g_ModuleInterface->CallBuiltin("variable_instance_get", {RValue(playerManagerInstanceVar), "paused"}).ToBoolean()) return;
    scanBossEncounter(ended);
    const auto result=model.Tick(samples(),timeNum,ended);
    if (result.defeat) { defeatAfterDisconnect(); return; }
    for (const auto& restore:result.ready) {
        const auto actor=playerMap.find(restore.player);
        if (actor==playerMap.end()) continue;
        const int id=instanceID(actor->second);
        double maximum=0;
        if (!field(id,"HP",maximum) || maximum<=0) continue;
        const double restored=(std::min)(maximum,(std::max)(1.0,maximum*TeamReviveModel::returnHealthFraction));
        for (const auto& survivor : playerMap) {
            if (survivor.first == restore.player || IsSpectating(survivor.first)) continue;
            double hp=0,x=0,y=0; const int survivorID=instanceID(survivor.second);
            if (!field(survivorID,"currentHP",hp) || hp<=0 || !field(survivorID,"x",x) || !field(survivorID,"y",y)) continue;
            g_ModuleInterface->CallBuiltin("variable_instance_set",{id,"x",x});
            g_ModuleInterface->CallBuiltin("variable_instance_set",{id,"y",y});
            break;
        }
        TeamRunStats::BeginHeal(actor->second,restore.player);
        writeHP(id,restored);
        double observed=0;
        if (!field(id,"currentHP",observed) || observed<=0 || observed>maximum) {
            TeamRunStats::EndHeal(); lastError="return_health_not_observed"; continue;
        }
        const bool committed=model.CommitRestore(restore.player,restore.encounter,timeNum);
        TeamRunStats::EndHeal();
        if (!committed) continue;
        hiddenActors.erase(id);
        g_ModuleInterface->CallBuiltin("variable_instance_set", {id, "stopDeath", false});
        retainActor(id, true);
        g_ModuleInterface->CallBuiltin("variable_instance_set",{id,"visible",true});
        TeamSync::Flush();
    }
}

Json Snapshot() {
    if (!isHost) {
        auto copy=remote; copy["spectator_target"]=SpectatorTarget()==noPlayer ? Json(nullptr) : Json(SpectatorTarget()); return copy;
    }
    Json rows=Json::array(),grace=Json::array();
    for (const auto& entry:model.waiting) {
        const auto& d=entry.second;
        rows.push_back({{"player_id",d.id},{"x",d.x},{"y",d.y},{"connected",d.connected},{"death",d.death}});
    }
    for (const auto& entry:model.graceUntil) if (entry.second>timeNum)
        grace.push_back({{"player_id",entry.first},{"remaining_frames",entry.second-timeNum}});
    return {{"schema",2},{"enabled",IsEnabled()},{"rows",rows},{"grace",grace},{"grace_frames",TeamReviveModel::graceFrames},
        {"return_health_fraction",TeamReviveModel::returnHealthFraction},{"cleared_encounters",model.ClearedCount()},
        {"registered_encounters",model.encounters.size()},
        {"spectator_target",SpectatorTarget()==noPlayer ? Json(nullptr) : Json(SpectatorTarget())},
        {"self_revive_policy","Native extra lives and death-prevention effects take priority"},
        {"last_error",lastError},{"last_death",lastDeath}};
}
bool ValidateRemote(const Json& value) {
    if (!value.is_object() || !value.contains("schema") || value["schema"]!=2 ||
        !value.contains("enabled") || !value["enabled"].is_boolean() ||
        !value.contains("rows") || !value["rows"].is_array() || value["rows"].size()>4 ||
        !value.contains("grace") || !value["grace"].is_array() || value["grace"].size()>4) return false;
    std::set<std::uint32_t> waitingIDs,graceIDs;
    for (const auto& row:value["rows"]) {
        if (!row.is_object() || !row.contains("player_id") || !row["player_id"].is_number_unsigned() ||
            row["player_id"].get<std::uint64_t>()>=UINT32_MAX || !waitingIDs.insert(row["player_id"].get<std::uint32_t>()).second ||
            !row.contains("connected") || !row["connected"].is_boolean() ||
            !row.contains("death") || !row["death"].is_number_unsigned() || row["death"].get<std::uint64_t>()==0) return false;
        for (const auto* name:{"x","y"}) if (!row.contains(name) || !row[name].is_number() || !std::isfinite(row[name].get<double>())) return false;
    }
    for (const auto& row:value["grace"]) {
        if (!row.is_object() || !row.contains("player_id") || !row["player_id"].is_number_unsigned() ||
            row["player_id"].get<std::uint64_t>()>=UINT32_MAX || !graceIDs.insert(row["player_id"].get<std::uint32_t>()).second ||
            waitingIDs.find(row["player_id"].get<std::uint32_t>())!=waitingIDs.end() ||
            !row.contains("remaining_frames") || !row["remaining_frames"].is_number_unsigned() ||
            row["remaining_frames"].get<std::uint64_t>()==0 || row["remaining_frames"].get<std::uint64_t>()>TeamReviveModel::graceFrames) return false;
    }
    return value["enabled"].get<bool>() || (value["rows"].empty() && value["grace"].empty());
}
bool ApplyRemote(const Json& value) {
    if (!thread() || isHost || !hasConnected || !ValidateRemote(value)) return false;
    remote=value; remoteAtFrame=timeNum; return true;
}

void BeforePlayerDraw(CInstance* player) {
    if (!thread() || !player || !IsEnabled()) return;
    const int id=instanceID(RValue(player));
    const auto logical=owner(id);
    if (IsSpectating(logical) || !IsUntargetable(logical)) return;
    Visual saved; saved.instance=id;
    saved.alpha=g_ModuleInterface->CallBuiltin("variable_instance_get",{id,"image_alpha"});
    saved.blend=g_ModuleInterface->CallBuiltin("variable_instance_get",{id,"image_blend"});
    visuals[player].push_back(saved);
    // Always visible throughout grace; no native invisibility/blink flag is set.
    const double shimmer=0.48+0.16*std::sin(static_cast<double>(timeNum)*0.18);
    g_ModuleInterface->CallBuiltin("variable_instance_set",{id,"image_alpha",shimmer});
    g_ModuleInterface->CallBuiltin("variable_instance_set",{id,"image_blend",0xFFE8A0});
}
void DrawPlayer(CInstance* player) {
    if (!thread() || !player) return;
    const auto found=visuals.find(player);
    if (found==visuals.end() || found->second.empty()) return;
    const auto saved=found->second.back(); found->second.pop_back();
    if (found->second.empty()) visuals.erase(found);
    if (!g_ModuleInterface->CallBuiltin("instance_exists",{saved.instance}).ToBoolean()) return;
    g_ModuleInterface->CallBuiltin("variable_instance_set",{saved.instance,"image_alpha",saved.alpha});
    g_ModuleInterface->CallBuiltin("variable_instance_set",{saved.instance,"image_blend",saved.blend});
}
void Draw() {
    if (!thread() || !hasConnected || TeamRunStats::IsVisible()) return;
    if (!isHost && !IsEnabled()) return;
    DrawState saved;
    const double width=g_ModuleInterface->CallBuiltin("display_get_gui_width",{}).ToDouble();
    const double height=g_ModuleInterface->CallBuiltin("display_get_gui_height",{}).ToDouble();
    if (!std::isfinite(width) || !std::isfinite(height) || width < 160 || height < 100) return;
    g_ModuleInterface->CallBuiltin("draw_set_alpha",{1.0}); g_ModuleInterface->CallBuiltin("draw_set_font",{-1});
    g_ModuleInterface->CallBuiltin("draw_set_halign",{0}); g_ModuleInterface->CallBuiltin("draw_set_valign",{0});
    g_ModuleInterface->CallBuiltin("draw_set_color",{0xFFE8A0});
    std::string label;
    if (IsSpectating(static_cast<std::uint32_t>(clientID))) {
        label="Spectating until the next boss clear";
        if (SpectatorTarget()!=noPlayer) label+=" | P"+std::to_string(SpectatorTarget())+" [PgUp/PgDn]";
    } else {
        label = IsEnabled() ? "Boss returns on" : "Boss returns off";
        if (isHost) label += " [F8]";
    }
    g_ModuleInterface->CallBuiltin("draw_text_transformed",{10,height-15,label.c_str(),0.74,0.74,0});
}
}
