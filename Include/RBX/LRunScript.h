#pragma once
#include "../SDK/Sdk.h"

/*
 * Points Script's script identity at Script2 for the next VM dispatch, which
 * runs Script's bytecode in Script2's context (external execution).
 *
 * @in-> Script:  script whose identity field is overwritten.
 * @in-> Script2: script whose identity is written into Script.
 */
inline void luau_runscript(Instance Script, Instance Script2) {
    Memory->Write<std::uintptr_t>(Script.Self + Offsets::Instance::Identity, Script2.Self);
}
