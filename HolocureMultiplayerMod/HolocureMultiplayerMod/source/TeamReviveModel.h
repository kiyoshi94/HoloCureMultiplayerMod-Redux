#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <vector>

// Host-owned rules only: no actors, native flags, UI or transport are invented.
namespace TeamReviveModel {
constexpr std::uint32_t noPlayer = UINT32_MAX;
constexpr unsigned graceFrames = 300;
constexpr double returnHealthFraction = 0.50;
struct Player {
    std::uint32_t id = noPlayer;
    double x = 0, y = 0, hp = 0, maximum = 0;
    bool connected = false, live = false;
};
struct Waiting {
    std::uint32_t id = noPlayer;
    double x = 0, y = 0;
    bool connected = true;
    std::uint64_t death = 0;
};
struct Restore { std::uint32_t player; std::uint64_t encounter; };
struct Update { std::vector<Restore> ready; bool defeat = false; };
struct Encounter {
    std::set<int> members, dead;
    bool sealed = false, stageEnding = false, cleared = false;
};
class Model {
    struct Ticket { std::uint64_t encounter, death; };
    std::map<std::uint32_t, Ticket> pending;
    std::uint64_t deathSequence = 0, clearedCount = 0;
public:
    // Disconnected waiting actors retain tombstones so a ghost cannot regain
    // movement/attacks merely because its connection disappeared.
    std::map<std::uint32_t, Waiting> waiting;
    std::map<std::uint32_t, std::uint32_t> graceUntil;
    std::map<std::uint64_t, Encounter> encounters;
    void Reset() { waiting.clear(); graceUntil.clear(); encounters.clear(); pending.clear(); deathSequence = clearedCount = 0; }
    bool IsDowned(std::uint32_t id) const { return waiting.find(id) != waiting.end(); }
    bool HasGrace(std::uint32_t id, std::uint32_t frame) const {
        const auto entry = graceUntil.find(id);
        return entry != graceUntil.end() && frame < entry->second;
    }
    std::uint64_t ClearedCount() const { return clearedCount; }
    static bool Valid(const Player& p) {
        return p.id != noPlayer && p.connected && p.live && std::isfinite(p.x) && std::isfinite(p.y) &&
            std::isfinite(p.hp) && std::isfinite(p.maximum) && p.maximum > 0;
    }
    bool Down(std::uint32_t id, const std::vector<Player>& players, std::uint32_t) {
        if (IsDowned(id)) return true;
        if (waiting.size() >= 4 || deathSequence == UINT64_MAX) return false;
        const auto target = std::find_if(players.begin(), players.end(), [&](const auto& p) { return p.id == id && Valid(p); });
        if (target == players.end()) return false;
        std::set<std::uint32_t> connected;
        for (const auto& p : players) if (Valid(p)) connected.insert(p.id);
        if (connected.size() < 2 && waiting.empty()) return false;
        waiting.emplace(id, Waiting{id,target->x,target->y,true,++deathSequence});
        graceUntil.erase(id); pending.erase(id); return true;
    }
    // Membership comes from verified native encounter metadata. A partially
    // observed spawn wave cannot clear until its producer explicitly seals it.
    bool RegisterEncounter(std::uint64_t key, const std::vector<int>& members, bool sealed, bool stageEnding) {
        if (key == 0 || members.empty() || members.size() > 64) return false;
        std::set<int> ids;
        for (const int id : members) if (id < 0 || !ids.insert(id).second) return false;
        auto found = encounters.find(key);
        if (found == encounters.end()) {
            // This also bounds replay history in extremely long endless runs.
            // Unknown encounters fail closed rather than reusing a cleared key.
            if (encounters.size() == 256) return false;
            Encounter entry; entry.members = ids; entry.sealed = sealed; entry.stageEnding = stageEnding;
            encounters.emplace(key,std::move(entry)); return true;
        }
        auto& encounter = found->second;
        if (encounter.cleared) return encounter.members == ids && encounter.stageEnding == stageEnding;
        if (encounter.sealed && encounter.members != ids) return false;
        auto combined = encounter.members;
        combined.insert(ids.begin(),ids.end());
        if (combined.size() > 64) return false;
        encounter.members = std::move(combined);
        encounter.sealed = encounter.sealed || sealed;
        encounter.stageEnding = encounter.stageEnding || stageEnding;
        Complete(key,encounter); return true;
    }
    bool BossDied(int instance) {
        bool known = false;
        for (auto& entry : encounters) {
            auto& encounter = entry.second;
            if (encounter.cleared || encounter.members.find(instance) == encounter.members.end()) continue;
            known = true; encounter.dead.insert(instance); Complete(entry.first,encounter);
        }
        return known;
    }
    bool CommitRestore(std::uint32_t id, std::uint64_t encounter, std::uint32_t frame) {
        const auto ticket = pending.find(id);
        const auto actor = waiting.find(id);
        if (ticket == pending.end() || actor == waiting.end() || ticket->second.encounter != encounter ||
            ticket->second.death != actor->second.death) return false;
        pending.erase(ticket); waiting.erase(actor);
        graceUntil[id] = frame <= UINT32_MAX - graceFrames ? frame + graceFrames : UINT32_MAX;
        return true;
    }
    Update Tick(const std::vector<Player>& players, std::uint32_t frame, bool stageEnded = false) {
        Update result;
        std::map<std::uint32_t,Player> current;
        for (const auto& p : players) if (Valid(p) && current.size() < 4) current.emplace(p.id,p);
        for (auto& entry : waiting) {
            const auto actor = current.find(entry.first);
            entry.second.connected = actor != current.end();
            if (actor != current.end()) { entry.second.x = actor->second.x; entry.second.y = actor->second.y; }
        }
        for (auto it=graceUntil.begin();it!=graceUntil.end();) {
            if (current.find(it->first)==current.end() || frame>=it->second) it=graceUntil.erase(it); else ++it;
        }
        if (stageEnded) { pending.clear(); return result; }
        bool healthy = false;
        for (const auto& actor : current) if (!IsDowned(actor.first) && actor.second.hp>0) { healthy=true; break; }
        if (!waiting.empty() && !healthy) { result.defeat=true; pending.clear(); return result; }
        for (const auto& entry : pending) {
            const auto actor = waiting.find(entry.first);
            if (actor != waiting.end() && actor->second.connected && actor->second.death == entry.second.death)
                result.ready.push_back({entry.first,entry.second.encounter});
        }
        return result;
    }
private:
    void Complete(std::uint64_t key, Encounter& encounter) {
        if (!encounter.sealed || encounter.cleared || encounter.dead.size()!=encounter.members.size()) return;
        encounter.cleared=true; ++clearedCount;
        if (encounter.stageEnding) { pending.clear(); return; }
        // Capture exactly the actors already waiting when the encounter clears.
        // An old clear can never revive somebody who dies afterwards.
        for (const auto& actor : waiting) pending[actor.first]={key,actor.second.death};
    }
};
}
