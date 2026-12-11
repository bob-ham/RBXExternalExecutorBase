#include "RBX/LExecuteActor.h"
#include "RBX/LInitScript.h"
#include "RBX/LReplaceBytecode.h"

#include <cstdio>
#include <string>

int main()
{
    Memory->Init();
    if (!Memory->GetProcess())
        return 1;

    Globals::PopulateGlobals();
    if (!Globals::EventConnection.Valid() || !Globals::PlayerListManager.Valid())
        return 1;

    const std::string Pid = std::to_string(Memory->GetProcessID());
    if (!luau_readinitscript(Pid))
        return 1;

    luau_replacebytecode(Globals::EventConnection, Globals::PlayerListManager);

    ModuleScript Actor(Globals::EventConnection.Self);
    luau_executeactor(Actor, Globals::PlayerListManager, R"(
        warn("executed in actor")
        while true do task.wait(9e9) end
    )");

    std::puts("done");
    return 0;
}
