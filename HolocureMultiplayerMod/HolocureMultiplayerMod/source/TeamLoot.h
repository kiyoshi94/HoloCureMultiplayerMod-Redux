#pragma once
#include "TeamLootModel.h"
#include "nlohmann/json.hpp"

namespace YYTK { struct CInstance; }
namespace TeamLoot {
void BeginRun();
void Reset();
void Tick();
void Draw();
// The owner of the open reward may hand it off once, before making a choice.
bool CanTransfer(std::uint32_t sender, std::uint64_t run, std::uint64_t ticket,
    std::uint64_t revision, std::uint32_t recipient);
std::optional<Ticket> Transfer(std::uint32_t sender, std::uint64_t run, std::uint64_t ticket,
    std::uint64_t revision, std::uint32_t recipient);
bool RequestPass(std::uint32_t recipient);
bool BlocksNativeConfirm();
// Claim before native generation or consumption. A failed claim changes no loot.
std::optional<Ticket> Claim(Kind kind, YYTK::CInstance* world, std::uint32_t opener);
bool BeginReward(std::uint64_t ticket, unsigned rewardCount);
bool CanTakeReward(std::uint32_t sender, std::uint64_t run, std::uint64_t ticket, unsigned slot);
// Call only AFTER normal host-side option/cost checks and BEFORE application.
// TCP/action requests must carry run + ticket, not infer them from current state.
bool TakeReward(std::uint32_t sender, std::uint64_t run, std::uint64_t ticket, unsigned slot);
bool Complete(std::uint64_t ticket, bool reuseWorld = false);
bool CancelBeforeReward(std::uint64_t ticket);
std::optional<Ticket> ActiveTicket();
const char* LastError();
nlohmann::json Snapshot();
bool ValidateRemote(const nlohmann::json& value);
bool ApplyRemote(const nlohmann::json& value);
}
