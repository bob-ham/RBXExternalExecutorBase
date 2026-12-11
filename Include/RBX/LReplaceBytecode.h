#pragma once
#include "LCompileBytecode.h"
#include "LInitScript.h"
#include "LDispatch.h"
#include "LSetScriptBytecode.h"
#include "../SDK/Sdk.h"

#include <string>

/*
 * Compiles Source, installs it into Script, forces the VM to reload the script,
 * then restores the original bytecode.
 *
 * @in-> Script: ModuleScript to replace and re-run.
 * @in-> Donor:  script used to spoof the identity for the re-run.
 * @in-> Source: Luau source compiled into the replacement payload.
 */
inline void luau_replacebytecode(ModuleScript& Script, Instance Donor, const std::string& Source) {
    if (!Script.Self || !Donor.Self) {
        return;
    }

    auto [Ok, Payload] = luau_compilebytecode(Source);
    if (!Ok) {
        return;
    }

    luau_setscriptbytecode(Script, Payload);
    luau_dispatchbytecode(Script, Donor);
    Script.RevertBytecode();
}

/*
 * Replaces Script's bytecode with InitScript::Compiled, compiling
 * InitScript::Source first when nothing has been prepared.
 *
 * @in-> Script: ModuleScript to replace and re-run.
 * @in-> Donor:  script used to spoof the identity for the re-run.
 */
inline void luau_replacebytecode(Instance Script, Instance Donor) {
    if (!Script.Self || !Donor.Self) {
        return;
    }

    if (InitScript::Compiled.empty()) {
        if (!luau_readinitscript(std::to_string(Memory->GetProcessID()))) {
            return;
        }
    }

    ModuleScript Module(Script);
    luau_writeinitscript(Module);
    luau_dispatchbytecode(Module, Donor);
    Module.RevertBytecode();
}
