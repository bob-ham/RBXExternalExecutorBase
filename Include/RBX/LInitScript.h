#pragma once
#include "LCompileBytecode.h"
#include "LSetScriptBytecode.h"
#include "../SDK/Sdk.h"

#include <string>
#include <utility>

/*
 * Holds the init script source and the compiled payload. Source may contain
 * %CLIENT_PID%, which luau_readinitscript replaces before compiling.
 */
namespace InitScript {
    inline std::string Source = R"(warn("hi guys") while true do _task.wait(9e9) end)";
    inline std::string Compiled;
}

/*
 * Replaces every %CLIENT_PID% in Text with Pid.
 *
 * @in-> Text: source text, mutated in place.
 * @in-> Pid:  value substituted for the placeholder.
 */
inline void luau_substitutepid(std::string& Text, const std::string& Pid) {
    static constexpr char Placeholder[] = "%CLIENT_PID%";
    constexpr std::size_t PlaceholderSize = sizeof(Placeholder) - 1;

    std::size_t Pos = Text.find(Placeholder);
    while (Pos != std::string::npos) {
        Text.replace(Pos, PlaceholderSize, Pid);
        Pos = Text.find(Placeholder, Pos + Pid.size());
    }
}

/*
 * Substitutes Pid into InitScript::Source, compiles it and stores the payload
 * in InitScript::Compiled.
 *
 * @in-> Pid: process id written into the %CLIENT_PID% placeholder.
 *
 * Returns false when compilation fails, leaving Compiled untouched.
 */
inline bool luau_readinitscript(const std::string& Pid) {
    std::string Script = InitScript::Source;
    luau_substitutepid(Script, Pid);

    auto [Ok, Bytecode] = luau_compilebytecode(Script);
    if (!Ok)
        return false;

    InitScript::Compiled = std::move(Bytecode);
    return true;
}

/*
 * Installs InitScript::Compiled into Script.
 *
 * @in-> Script: ModuleScript that receives the compiled payload.
 */
inline void luau_writeinitscript(ModuleScript& Script) {
    if (InitScript::Compiled.empty())
        return;
    luau_setscriptbytecode(Script, InitScript::Compiled);
}
