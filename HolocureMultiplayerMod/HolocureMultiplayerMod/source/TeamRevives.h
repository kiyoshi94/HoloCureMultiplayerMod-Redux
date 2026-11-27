#pragma once
#include <YYToolkit/YYTK_Shared.hpp>
#include "nlohmann/json.hpp"
#include <cstdint>
#include <vector>

namespace TeamRevives {
void Tick();
void Draw();
void DrawPlayer(YYTK::CInstance* player);
void BeforePlayerDraw(YYTK::CInstance* player);
void BeginRun();
void Reset();
bool SetEnabled(bool enabled);
bool IsEnabled();
bool IsDowned(std::uint32_t player);
bool IsResolvingDefeat();
bool IsSpectating(std::uint32_t player);
bool IsUntargetable(std::uint32_t player);
bool CanAct(std::uint32_t player);
bool CanPickup(std::uint32_t player);
std::uint32_t SpectatorTarget();
bool CycleSpectator(int direction);
bool UpdateCamera(YYTK::CInstance* camera);
// Only native-verified classification/group metadata may call registration.
// Membership must be sealed after the entire encounter has spawned.
bool RegisterBossEncounter(std::uint64_t encounter, const std::vector<int>& members,
    bool membershipComplete, bool endsStage);
void ObserveBossDeath(YYTK::CInstance* boss);
void SetDeathOriginal(YYTK::PFUNC_YYGMLScript original);
void AfterNativeDeath(YYTK::CInstance* self, YYTK::CInstance* other, int count);
bool BeforeDamage(YYTK::CInstance* self);
// Paired with every BeforeDamage, including cancelled/nested calls. True means
// the matching BeforeDamage blocked the original and skipped the mod's swaps.
bool AfterDamage(YYTK::CInstance* self);
nlohmann::json Snapshot();
bool ValidateRemote(const nlohmann::json& value);
bool ApplyRemote(const nlohmann::json& value);
}
