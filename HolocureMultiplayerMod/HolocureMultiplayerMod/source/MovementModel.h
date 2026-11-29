#pragma once
#include <cmath>
#include <cstdint>
#include <deque>

namespace MovementModel {
struct Input {
    uint32_t sequence;
    int horizontal;
    int vertical;
};

class Predictor {
public:
    double x = 0, y = 0;
    double serverX = 0, serverY = 0;
    double speed = 0;
    uint32_t epoch = 0, sent = 0, acknowledged = 0;
    std::deque<Input> pending;

    void Rebase(uint32_t nextEpoch, uint32_t ack, double nextX, double nextY, double nextSpeed) {
        epoch = nextEpoch;
        sent = acknowledged = ack;
        x = serverX = nextX;
        y = serverY = nextY;
        speed = nextSpeed;
        pending.clear();
    }

    uint32_t Predict(int horizontal, int vertical) {
        const auto sequence = ++sent;
        pending.push_back({sequence, horizontal, vertical});
        x += horizontal * speed;
        y += vertical * speed;
        return sequence;
    }

    bool Reconcile(uint32_t nextEpoch, uint32_t ack, double nextX, double nextY, double nextSpeed) {
        if (epoch && nextEpoch < epoch) return false;
        if (!epoch || nextEpoch != epoch) {
            Rebase(nextEpoch, ack, nextX, nextY, nextSpeed);
            return true;
        }
        if (ack < acknowledged || ack > sent) return false;
        acknowledged = ack;
        while (!pending.empty() && pending.front().sequence <= ack) pending.pop_front();
        x = serverX = nextX;
        y = serverY = nextY;
        speed = nextSpeed;
        for (const auto& input : pending) {
            x += input.horizontal * speed;
            y += input.vertical * speed;
        }
        return true;
    }
};
}
