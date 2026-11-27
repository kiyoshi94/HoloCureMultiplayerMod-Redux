#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include "nlohmann/json.hpp"

namespace YYTK { struct CInstance; struct RValue; }

namespace DuetSpecials {
constexpr std::uint64_t WindowFrames = 120;
constexpr double PairRange = 160.0;
constexpr double DamageBonus = 1.5;

// Bounded pure pairing model. Only the host adapter can create accepted tokens;
// receiving a special-request packet is never an activation in this model.
namespace Model {
struct Activation {
    std::uint32_t player = 0;
    std::uint64_t run = 0, token = 0, frame = 0;
    double x = 0, y = 0;
};
struct Pair { Activation first, second; };
class Matcher {
    struct Slot {
        bool known = false;
        std::uint32_t player = 0;
        std::uint64_t lastToken = 0;
        std::optional<Activation> pending;
    };
    std::array<Slot, 4> slots{};
    std::uint64_t run = 0, clock = 0;
public:
    void Reset(std::uint64_t nextRun) { slots = {}; run = nextRun; clock = 0; }
    void Advance(std::uint64_t frame) {
        for (auto& slot : slots)
            if (slot.pending && (frame < clock || frame < slot.pending->frame || frame - slot.pending->frame > WindowFrames)) slot.pending.reset();
        clock = frame;
    }
    void ClearPending() { for (auto& slot : slots) slot.pending.reset(); }
    void Remove(std::uint32_t player) {
        for (auto& slot : slots) if (slot.known && slot.player == player) slot.pending.reset();
    }
    void UpdatePosition(std::uint32_t player, double x, double y) {
        for (auto& slot : slots) if (slot.known && slot.player == player && slot.pending) {
            if (!std::isfinite(x) || !std::isfinite(y)) slot.pending.reset();
            else { slot.pending->x = x; slot.pending->y = y; }
        }
    }
    std::array<std::optional<Activation>, 4> Pending() const {
        std::array<std::optional<Activation>, 4> result{};
        for (std::size_t i = 0; i < slots.size(); ++i) result[i] = slots[i].pending;
        return result;
    }
    std::optional<Pair> Record(const Activation& event) {
        if (!run || event.run != run || !event.token || !std::isfinite(event.x) || !std::isfinite(event.y)) return {};
        Advance(event.frame);
        Slot* own = nullptr;
        for (auto& slot : slots) if (slot.known && slot.player == event.player) { own = &slot; break; }
        if (!own) for (auto& slot : slots) if (!slot.known) { own = &slot; slot.known = true; slot.player = event.player; break; }
        if (!own || event.token <= own->lastToken) return {};
        own->lastToken = event.token;
        own->pending.reset(); // A later real special replaces an unmatched one.
        Slot* partner = nullptr;
        for (auto& slot : slots) {
            if (!slot.pending || slot.player == event.player || event.frame < slot.pending->frame ||
                event.frame - slot.pending->frame > WindowFrames ||
                std::hypot(event.x - slot.pending->x, event.y - slot.pending->y) > PairRange) continue;
            if (!partner || slot.pending->frame < partner->pending->frame ||
                (slot.pending->frame == partner->pending->frame && slot.player < partner->player)) partner = &slot;
        }
        if (!partner) { own->pending = event; return {}; }
        const Pair result{*partner->pending, event};
        partner->pending.reset(); // Both accepted tokens are consumed exactly once.
        return result;
    }
};

}

YYTK::RValue& BeforeApplyDamage(YYTK::CInstance*, YYTK::CInstance*, YYTK::RValue&, int, YYTK::RValue**);
YYTK::RValue& AfterApplyDamage(YYTK::CInstance*, YYTK::CInstance*, YYTK::RValue&, int, YYTK::RValue**);
void BeginSpecial(std::uint32_t playerID);
void EndSpecial(std::uint32_t playerID);
void ObserveAttackCreated(YYTK::CInstance* attack);
void ObserveAttackReady(YYTK::CInstance* attack);
void ForgetAttack(YYTK::CInstance* attack);
void Tick();
void Draw();
void Reset();
nlohmann::json Snapshot();
bool ValidateRemote(const nlohmann::json& snapshot);
bool ApplyRemote(const nlohmann::json& snapshot);
}
