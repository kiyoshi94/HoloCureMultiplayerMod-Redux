#pragma once
#include "ModuleMain.h"
#include "nlohmann/json.hpp"

namespace CombatFeedback {
bool Initialize();
int Receive(uint32_t sender);
void Tick();
void Reset();
nlohmann::json Snapshot();
}
