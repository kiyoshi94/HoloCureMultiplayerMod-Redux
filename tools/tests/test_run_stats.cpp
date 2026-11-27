#include "../../HolocureMultiplayerMod/HolocureMultiplayerMod/source/TeamRunStats.h"
#include <cassert>
#include <limits>
#include <iostream>

int main() {
    using namespace TeamRunStats;
    assert(DamageDelta(10, -90) == 10); // 100 requested damage, only 10 effective.
    assert(DamageDelta(10, 10) == 0);   // Invulnerability/blocked hit.
    assert(DamageDelta(-10, -20) == 0);
    assert(HealingDelta(95, 130, 100) == 5);
    assert(HealingDelta(100, 130, 100) == 0);
    assert(HealingDelta(95, 80, 100) == 0);
    assert(DamageDelta(std::numeric_limits<double>::quiet_NaN(), 0) == 0);
    assert(HealingDelta(10, 20, std::numeric_limits<double>::infinity()) == 0);
    // A nested 20 HP hit inside an outer 50 HP change is attributed 20+30,
    // rather than 20+50. Overlapping/redundant observations cannot go negative.
    const auto inner = DamageDelta(90, 70);
    const auto outer = DamageDelta(100, 50);
    assert(inner + ExclusiveDelta(outer, inner) == 50);
    assert(ExclusiveDelta(10, 20) == 0);
    assert(ExclusiveDelta(HealingDelta(80, 110, 100), 7) == 13);
    std::cout << "PASS: effective HP clipping, blocked changes, invalid data, nested exclusive attribution\n";
}
