#pragma once
#include "LCompileBytecode.h"
#include "LInitScript.h"
#include "LDispatch.h"
#include "LSetScriptBytecode.h"
#include "../SDK/Sdk.h"

#include <string>

/*
 * Compiles Source into Actor's bytecode slot, dispatches it under Donor's
 * identity and leaves the payload installed so the loop keeps running.
 *
 * @in-> Actor: ModuleScript that receives and runs the payload.
 * @in-> Donor: script whose identity is borrowed for the dispatch.
 * @in-> Source: Luau source compiled into the payload.
 */
inline void luau_executeactor(ModuleScript& Actor, Instance Donor, const std::string& Source) {
    if (!Actor.Self || !Donor.Self) {
        return;
    }

    auto [Ok, Payload] = luau_compilebytecode(Source);
    if (!Ok) {
        return;
    }

    luau_setscriptbytecode(Actor, Payload);
    luau_dispatchbytecode(Actor, Donor);
}

/*
 * Executes InitScript::Compiled on Actor.
 *
 * @in-> Actor: ModuleScript that receives and runs the payload.
 * @in-> Donor: script whose identity is borrowed for the dispatch.
 */
inline void luau_executeactor(ModuleScript& Actor, Instance Donor) {
    if (!Actor.Self || !Donor.Self || InitScript::Compiled.empty()) {
        return;
    }

    luau_setscriptbytecode(Actor, InitScript::Compiled);
    luau_dispatchbytecode(Actor, Donor);
}
