#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

namespace TeamLoot {
enum class Kind : std::uint8_t { Box = 0, Anvil = 1, GoldenAnvil = 2, Stamp = 4 };
struct Ticket {
    std::uint64_t run = 0, id = 0, revision = 0;
    std::uint32_t opener = 0, recipient = 0;
    std::int32_t world_instance = -1;
    Kind kind = Kind::Box;
};

namespace Model {
constexpr std::size_t PartyCap = 4;
constexpr std::size_t InteractionCap = 4096;
enum class Phase : std::uint8_t { Reserved, Offered, Consumed, Closed };
struct Interaction {
    Ticket ticket;
    Phase phase = Phase::Reserved;
    unsigned reward_count = 0, consumed_mask = 0;
    std::size_t history_slot = 0, previous_count = 0;
    std::int32_t previous_world = -1;
};

// Game-thread owned. No actors, item definitions or rewards live in this model;
// the adapter validates live identities and native requirements before use.
class Router {
    std::uint64_t run = 0, serial = 0;
    std::array<std::uint32_t, PartyCap> members{};
    std::size_t memberCount = 0;
    std::array<std::int32_t, InteractionCap> claimedWorlds{};
    std::size_t worldCount = 0, nextWorld = 0;
    std::optional<Interaction> current;

    void ReleaseWorldClaim() {
        claimedWorlds[current->history_slot] = current->previous_world;
        worldCount = current->previous_count;
        nextWorld = current->history_slot;
    }
public:
    void Reset(std::uint64_t nextRun) {
        run = nextRun;
        members = {}; memberCount = 0;
        claimedWorlds.fill(-1); worldCount = nextWorld = 0; current.reset();
        // Ticket serial is never reset, including between runs.
    }
    bool Contains(std::uint32_t id) const {
        for (std::size_t i = 0; i < memberCount; ++i) if (members[i] == id) return true;
        return false;
    }
    bool SetMembers(std::span<const std::uint32_t> next) {
        if (next.empty() || next.size() > PartyCap) return false;
        for (std::size_t i = 0; i < next.size(); ++i)
            for (std::size_t j = 0; j < i; ++j) if (next[i] == next[j]) return false;
        members = {}; memberCount = next.size();
        for (std::size_t i = 0; i < next.size(); ++i) members[i] = next[i];
        return true;
    }
    std::uint64_t Run() const { return run; }
    const std::optional<Interaction>& Current() const { return current; }
    std::size_t ClaimedCount() const { return worldCount; }
    std::optional<Ticket> Claim(Kind kind, std::int32_t world, std::uint32_t opener) {
        if (!run || !Contains(opener) || world < 0 ||
            (kind != Kind::Box && kind != Kind::Anvil && kind != Kind::GoldenAnvil && kind != Kind::Stamp) ||
            serial == (std::numeric_limits<std::uint64_t>::max)() ||
            (current && current->phase != Phase::Closed && current->phase != Phase::Consumed)) return {};
        for (const auto previous : claimedWorlds) if (previous == world) return {};
        Ticket ticket{run, ++serial, 0, opener, opener, world, kind};
        current = Interaction{ticket};
        current->history_slot = nextWorld;
        current->previous_count = worldCount;
        current->previous_world = claimedWorlds[nextWorld];
        claimedWorlds[nextWorld] = world;
        nextWorld = (nextWorld + 1) % InteractionCap;
        if (worldCount < InteractionCap) ++worldCount;
        return ticket;
    }
    bool Offer(std::uint64_t ticket, unsigned count) {
        if (!current || current->ticket.id != ticket || current->ticket.run != run ||
            current->phase != Phase::Reserved || count < 1 || count > 3) return false;
        if (current->ticket.kind != Kind::Box && count != 1) return false;
        current->reward_count = count;
        current->phase = Phase::Offered;
        return true;
    }
    bool CanTransfer(std::uint32_t sender, std::uint64_t requestRun, std::uint64_t ticket,
        std::uint64_t revision, std::uint32_t recipient) const {
        return current && requestRun == run && current->ticket.id == ticket && current->ticket.run == run &&
            current->phase == Phase::Offered && current->consumed_mask == 0 && revision == 0 &&
            current->ticket.revision == revision && current->ticket.recipient == sender &&
            sender != recipient && Contains(sender) && Contains(recipient);
    }
    std::optional<Ticket> Transfer(std::uint32_t sender, std::uint64_t requestRun, std::uint64_t ticket,
        std::uint64_t revision, std::uint32_t recipient) {
        if (!CanTransfer(sender, requestRun, ticket, revision, recipient)) return {};
        current->ticket.recipient = recipient;
        ++current->ticket.revision;
        return current->ticket;
    }
    bool CanTake(std::uint32_t sender, std::uint64_t requestRun, std::uint64_t ticket, unsigned slot) const {
        return current && requestRun == run && current->ticket.run == run && current->ticket.id == ticket &&
            current->phase == Phase::Offered && current->ticket.recipient == sender && Contains(sender) &&
            slot < current->reward_count && (current->consumed_mask & (1u << slot)) == 0;
    }
    bool Take(std::uint32_t sender, std::uint64_t requestRun, std::uint64_t ticket, unsigned slot) {
        if (!CanTake(sender, requestRun, ticket, slot)) return false;
        current->consumed_mask |= 1u << slot;
        if (current->consumed_mask == (1u << current->reward_count) - 1u) current->phase = Phase::Consumed;
        return true;
    }
    bool Complete(std::uint64_t ticket, bool reuseWorld = false) {
        if (!current || current->ticket.id != ticket || current->phase == Phase::Closed) return false;
        if (reuseWorld) {
            if (current->ticket.kind == Kind::Box) return false;
            ReleaseWorldClaim();
        }
        current->phase = Phase::Closed;
        return true;
    }
    bool CancelBeforeOffer(std::uint64_t ticket) {
        if (!current || current->ticket.id != ticket || current->phase != Phase::Reserved) return false;
        ReleaseWorldClaim();
        current.reset();
        return true;
    }
};
}
}
