#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include "nlohmann/json.hpp"

namespace YYTK { struct CInstance; struct RValue; }

namespace TeamRunStats {
// Pure helpers shared with the native regression checks. Values are effective
// health changes, so overkill and overheal never inflate the report.
inline double DamageDelta(double before, double after) {
    if (!std::isfinite(before) || !std::isfinite(after)) return 0;
    return (std::max)(0.0, (std::max)(0.0, before) - (std::max)(0.0, after));
}
inline double HealingDelta(double before, double after, double maximum) {
    if (!std::isfinite(before) || !std::isfinite(after) || !std::isfinite(maximum) || maximum <= 0) return 0;
    return (std::max)(0.0, (std::min)(maximum, (std::max)(0.0, after)) - (std::max)(0.0, before));
}
inline double ExclusiveDelta(double total, double alreadyCountedInChildren) {
    if (!std::isfinite(total) || !std::isfinite(alreadyCountedInChildren)) return 0;
    return (std::max)(0.0, total - (std::max)(0.0, alreadyCountedInChildren));
}

void BeginRun();
bool RegisterCoinPayoutHooks();
void FinishRun();
void Tick();
void Draw();
bool IsVisible();
bool HasFinalReport();
void SetVisible(bool visible);
std::uint64_t RunOrdinal();
nlohmann::json Snapshot();
bool ValidateRemote(const nlohmann::json& report);
bool ApplyRemote(const nlohmann::json& report);
// A disconnected guest retains its last report; the next host snapshot replaces
// it transactionally. This does not reset or credit any gameplay state.
void ResetRemoteSession();
void BeginDamage(YYTK::CInstance* victim, std::uint32_t resolvedPlayerID, bool victimIsPlayer);
void EndDamage(YYTK::CInstance* victim);
void BeginHeal(const YYTK::RValue& recipient, std::uint32_t recipientID);
void EndHeal();
void RecordRescue(std::uint32_t rescuerID);
}
