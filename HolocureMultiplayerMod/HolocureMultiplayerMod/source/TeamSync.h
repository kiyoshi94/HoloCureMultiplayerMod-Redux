#pragma once
#include <cstdint>
#include "nlohmann/json.hpp"

// Preview protocol: every participant must use this same expansion build.
// Receive is the only receiver-thread entry; all other calls are game-thread only.
namespace TeamSync {
int Receive(std::uint32_t sender);
int ReceiveAction(std::uint32_t sender);
bool SendAction(const nlohmann::json& action);
void Tick();
void Flush();
void MarkCoinPayout(std::uint64_t run);
inline void PublishNow() { Flush(); }
void Reset();
nlohmann::json Snapshot();
}
