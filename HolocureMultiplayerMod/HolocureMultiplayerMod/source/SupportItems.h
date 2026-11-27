#pragma once
#include <cstdint>

namespace YYTK { struct CInstance; }

namespace SupportItems {
enum Selection : std::uint8_t { None, Potion, Dash, Shield, Net, Count };

bool LocalUnlocked();
const char* Label(std::uint8_t selection);
bool Available(std::uint8_t selection);
void EquipLocal(YYTK::CInstance* manager);
void Reset();
void TickHost();
void TrackGuestMovement(std::uint32_t playerID, int horizontal, int vertical);
void ReadGuestInput(YYTK::CInstance* manager);
bool RequestGuest();
bool ApplyGuest(std::uint32_t playerID);
short Remaining(std::uint32_t playerID);
void SetRemoteRemaining(short frames);
}
