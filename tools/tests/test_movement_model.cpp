#include "../../HolocureMultiplayerMod/HolocureMultiplayerMod/source/MovementModel.h"
#include <algorithm>
#include <array>
#include <deque>
#include <iostream>
#include <stdexcept>

namespace {
void check(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

bool near(double first, double second) {
    return std::abs(first - second) < 0.000001;
}

void immediatePrediction() {
    MovementModel::Predictor client;
    client.Rebase(1, 0, 10, 20, 2.5);
    client.Predict(1, 0);
    check(near(client.x, 12.5) && near(client.serverX, 10),
        "Local movement must happen before any server acknowledgement");
    check(client.acknowledged == 0 && client.pending.size() == 1,
        "The first predicted input must remain available for reconciliation");
}

void delayedCommandsAndSnapshots() {
    struct Command { int due; uint32_t sequence; int horizontal, vertical; };
    struct Snapshot { int due; uint32_t acknowledged; double x, y; };
    std::deque<Command> commands;
    std::deque<Snapshot> snapshots;
    MovementModel::Predictor client;
    client.Rebase(1, 0, 0, 0, 2.5);
    double expectedX = 0, expectedY = 0, hostX = 0, hostY = 0;
    uint32_t hostAck = 0;
    size_t maximumPending = 0;
    bool movedBeforeAck = false;
    struct Phase { int endFrame, horizontal, vertical; };
    const std::array<Phase, 5> phases = {{{40, 1, 0}, {60, 0, 0}, {100, -1, 0},
        {140, 1, 1}, {240, 0, 0}}};
    size_t phase = 0;

    for (int frame = 0; frame < 240; ++frame) {
        const int now = frame * 16;
        while (!snapshots.empty() && snapshots.front().due <= now) {
            const auto snapshot = snapshots.front();
            snapshots.pop_front();
            check(client.Reconcile(1, snapshot.acknowledged, snapshot.x, snapshot.y, 2.5),
                "An ordered snapshot must reconcile");
        }

        if (frame == phases[phase].endFrame) ++phase;
        const int horizontal = phases[phase].horizontal;
        const int vertical = phases[phase].vertical;
        const auto sequence = client.Predict(horizontal, vertical);
        expectedX += horizontal * 2.5;
        expectedY += vertical * 2.5;
        check(near(client.x, expectedX) && near(client.y, expectedY),
            "Prediction and replay must not lose or double-apply movement");
        movedBeforeAck = movedBeforeAck || (horizontal != 0 && client.acknowledged == 0 && client.x != 0);
        maximumPending = (std::max)(maximumPending, client.pending.size());

        int due = now + 80 + (static_cast<int>(sequence) * 17 % 31) - 15;
        if (!commands.empty()) due = (std::max)(due, commands.back().due);
        commands.push_back({due, sequence, horizontal, vertical});
        for (int step = 0; step < 2 && !commands.empty() && commands.front().due <= now; ++step) {
            const auto command = commands.front();
            commands.pop_front();
            check(command.sequence == hostAck + 1, "The host must consume each command once, in order");
            hostX += command.horizontal * 2.5;
            hostY += command.vertical * 2.5;
            hostAck = command.sequence;
        }
        due = now + 80 + (frame * 11 % 31) - 15;
        if (!snapshots.empty()) due = (std::max)(due, snapshots.back().due);
        snapshots.push_back({due, hostAck, hostX, hostY});
    }
    check(movedBeforeAck, "Simulated 160 ms RTT must still allow immediate local movement");
    check(maximumPending >= 8 && maximumPending < 30,
        "Both delay queues must retain a realistic, bounded number of inputs");
    check(near(hostX, client.x) && near(hostY, client.y),
        "Stopping after delayed reversal and diagonal input must converge");
}

void speedChangeAndReusedAcknowledgement() {
    MovementModel::Predictor client;
    client.Rebase(1, 0, 0, 0, 2);
    client.Predict(1, 0);
    client.Predict(1, 0);
    client.Predict(1, 0);
    check(client.Reconcile(1, 1, 2, 0, 4), "A speed update must reconcile");
    check(near(client.x, 10) && client.pending.size() == 2,
        "Unacknowledged commands must replay using the confirmed movement speed");
    check(client.Reconcile(1, 1, 5, 0, 4), "A same-ack position correction must be accepted");
    check(near(client.x, 13), "Position corrections must preserve unacknowledged input");
}

void staleStateAndEpochChange() {
    MovementModel::Predictor client;
    client.Rebase(4, 0, 0, 0, 2);
    client.Predict(1, 0);
    client.Predict(1, 0);
    check(client.Reconcile(4, 1, 2, 0, 2), "First acknowledgement must reconcile");
    const double before = client.x;
    check(!client.Reconcile(4, 0, -100, 0, 2) && near(client.x, before),
        "An older acknowledgement must not move the client backwards");
    check(!client.Reconcile(4, 3, 100, 0, 2) && near(client.x, before),
        "An acknowledgement for an unsent input must be rejected");
    check(client.Reconcile(5, 0, 500, 100, 3), "A new movement epoch must rebase");
    check(client.pending.empty() && client.sent == 0 && near(client.x, 500),
        "Pause or stage resets must clear the old input history");
    check(!client.Reconcile(4, 2, 4, 0, 2) && near(client.x, 500),
        "Delayed snapshots from before a reset must not restore the old movement epoch");
}

void hostDropsOldQueuedInputs() {
    MovementModel::Predictor client;
    client.Rebase(1, 0, 0, 0, 2);
    for (int index = 0; index < 240; ++index) client.Predict(1, 0);
    check(client.pending.size() == 240, "The cap regression must start with a full input history");
    // The host can discard old commands under a long stall. Its cumulative
    // acknowledgement covers the discarded commands as well as the applied ones.
    check(client.Reconcile(1, 240, 80, 0, 2), "A cumulative acknowledgement may skip old queued commands");
    check(client.pending.empty() && near(client.x, 80),
        "Dropped host inputs must not remain replayed on the guest");
    check(client.Predict(1, 0) == 241 && near(client.x, 82),
        "Input must continue after recovering from a full history");
    check(client.Reconcile(1, 241, 82, 0, 2) && client.pending.empty(),
        "The next normal acknowledgement must clear its input");
}
}

int main() {
    try {
        immediatePrediction();
        delayedCommandsAndSnapshots();
        speedChangeAndReusedAcknowledgement();
        staleStateAndEpochChange();
        hostDropsOldQueuedInputs();
        std::cout << "PASS: immediate movement, 160 ms RTT with jitter, reversal, diagonal, speed changes, stale snapshots and skipped acknowledgements\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
