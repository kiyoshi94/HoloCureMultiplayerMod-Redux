#pragma once

// This API and its implementation do not exist in ordinary player builds.
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
namespace YYTK { struct RValue; struct CInstance; }
namespace CoopTestBridge {
void ValidateStartup();
void MarkHooksReady();
void Tick();
YYTK::RValue& InputCheckPressedAfter(YYTK::CInstance* self, YYTK::CInstance* other,
    YYTK::RValue& value, int argumentCount, YYTK::RValue** arguments);
}
#endif
