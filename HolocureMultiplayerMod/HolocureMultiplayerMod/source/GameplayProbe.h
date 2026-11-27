#pragma once
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
#include "nlohmann/json.hpp"
namespace GameplayProbe { nlohmann::json Snapshot(); }
#endif
