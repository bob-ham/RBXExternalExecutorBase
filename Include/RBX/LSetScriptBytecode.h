#pragma once
#include "../SDK/Sdk.h"

/*
 * Installs Bytecode into Script and keeps the previous pointer/size so
 * RevertBytecode() can put them back.
 *
 * @in-> Script:   ModuleScript that receives the blob.
 * @in-> Bytecode: bytecode to install.
 */
inline void luau_setscriptbytecode(ModuleScript& Script, const std::string& Bytecode) {
    Script.SetBytecode(Bytecode);
}
