#include "../../HolocureMultiplayerMod/HolocureMultiplayerMod/source/DuetSpecials.h"
#include <cassert>
#include <iostream>
#include <limits>

int main() {
    using namespace DuetSpecials;
    Model::Matcher model;
    const auto event = [](std::uint32_t player, std::uint64_t token, std::uint64_t frame,
        double x = 0, double y = 0, std::uint64_t run = 1) {
        return Model::Activation{player, run, token, frame, x, y};
    };
    model.Reset(1);
    assert(!model.Record(event(0, 1, 100)));
    const auto paired = model.Record(event(1, 2, 220, 160));
    assert(paired && paired->first.player == 0 && paired->second.player == 1); // Inclusive bounds.
    assert(!model.Record(event(0, 1, 220))); // A paired token cannot be replayed.
    assert(!model.Record(event(1, 2, 220)));
    for (const auto& pending : model.Pending()) assert(!pending);

    model.Reset(1);
    assert(!model.Record(event(0, 1, 0)));
    assert(!model.Record(event(0, 2, 1))); // A player cannot duet with themself.
    assert(!model.Record(event(1, 3, 122))); // The latest A token is now 121 frames old.

    model.Reset(1);
    assert(!model.Record(event(0, 1, 100)));
    assert(!model.Record(event(1, 2, 101, 160.001))); // Outside radius.
    model.UpdatePosition(0, 100, 0); // Validate current positions, not activation origin.
    assert(model.Record(event(2, 3, 102, 200)));
    assert(!model.Record(event(0, 1, 102, 100))); // Still consumed after a third player pairs it.

    model.Reset(1);
    assert(!model.Record(event(0, 1, 500)));
    model.Advance(499); // A clock reset invalidates pending timing.
    assert(!model.Record(event(1, 2, 500)));
    model.Remove(1); // Disconnect/down removes its pending token.
    assert(!model.Record(event(0, 3, 501)));
    model.Reset(2);
    assert(!model.Record(event(0, 4, 1, 0, 0, 1))); // Old run cannot trigger a new run.
    assert(!model.Record(event(0, 1, 1, 0, 0, 2)));
    assert(model.Record(event(1, 2, 1, 0, 0, 2)));

    model.Reset(1);
    assert(!model.Record(event(0, 0, 0))); // Zero token is never accepted.
    assert(!model.Record(event(0, 1, 0, std::numeric_limits<double>::quiet_NaN())));
    assert(!model.Record(event(0, 1, 0, std::numeric_limits<double>::infinity())));
    assert(!model.Record(event(0, 1, 0)));
    model.UpdatePosition(0, std::numeric_limits<double>::infinity(), 0);
    assert(!model.Record(event(1, 2, 1)));

    model.Reset(1);
    for (std::uint32_t player = 0; player < 4; ++player)
        assert(!model.Record(event(player, player + 1, 0, player * 1000.0)));
    assert(!model.Record(event(4, 5, 0, 3000))); // Storage cap cannot create a fifth peer.
    unsigned pending = 0;
    for (const auto& entry : model.Pending()) pending += entry.has_value();
    assert(pending == 4);
    model.ClearPending();
    for (const auto& entry : model.Pending()) assert(!entry);

    std::cout << "PASS: duet window/range, distinct peers, consumed tokens, run/reset/disconnect and bounded state\n";
}
