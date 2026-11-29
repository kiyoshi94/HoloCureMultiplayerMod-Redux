#pragma once
#include "ModuleMain.h"
#include "MessageStructs.h"
#include "nlohmann/json.hpp"

namespace MovementPrediction {
void Tick();
void Reset();
void ResetHostInputs();
uint32_t HostEpoch();
void HostProcessed(uint32_t player, uint32_t sequence);
void FillHostState(playerData& state, const RValue& actor);
int SubmitInput(MessageTypes kind, float direction, unsigned char held);
bool ObservePlayer(const playerData& state);
void ObserveEntity(const RValue& actor);
void ForgetEntity(const RValue& actor);
void BeginEntityDraw(CInstance* actor);
void EndEntityDraw(CInstance* actor);
nlohmann::json Snapshot();
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
void TestSetLatency(unsigned oneWayMs, unsigned jitterMs);
#endif
}
