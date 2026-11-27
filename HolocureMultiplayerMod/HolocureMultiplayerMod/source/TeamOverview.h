#pragma once
#include <cstdint>
#include <string>
#include "nlohmann/json.hpp"
namespace YYTK { struct CInstance; }

// Call Tick from the input step and Draw at the end of a Draw GUI event.
// All calls, including the optional test controls, belong to the game thread.
namespace TeamOverview {
void Tick();
void Draw(YYTK::CInstance* manager);
void SetVisible(bool visible);
bool IsVisible();
std::string PlayerName(std::uint32_t id);
nlohmann::json Snapshot();
// Main-thread only. Remote data is validated before replacing the visible rows.
bool ApplyRemote(const nlohmann::json& snapshot);
bool ValidateRemote(const nlohmann::json& snapshot);
void ResetRemoteSession();
}
