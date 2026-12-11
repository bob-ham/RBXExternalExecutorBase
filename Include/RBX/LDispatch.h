#pragma once
#include "LRunScript.h"
#include "../SDK/Sdk.h"

#include <chrono>
#include <thread>
#include <winnt.h>

namespace {
    /*
     * Waits until Script leaves the not-running/loading states.
     *
     * @in-> Script: script whose VmState is polled.
     *
     * Returns true when the script reached a terminal state, false on timeout.
     */
    inline bool WaitForModuleLoad(Instance Script) {
        for (int Tick = 0; Tick < 100; ++Tick) {
            const auto State = Memory->Read<Offsets::ModuleScript::VmStateValue>(
                Script.Self + Offsets::ModuleScript::VmState);
            if (State == Offsets::ModuleScript::VM_LOADED_CACHED ||
                State == Offsets::ModuleScript::VM_ERROR) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return false;
    }
}

/*
 * Clears Script's VM state, spoofs both identities so the VM dispatches the
 * payload, nudges it with ESC, waits for the load to finish, then puts Donor's
 * identity back so it can close.
 *
 * Script stays spoofed; the payload thread depends on it.
 *
 * @in-> Script: script whose bytecode is dispatched.
 * @in-> Donor:  script whose identity is borrowed for the dispatch.
 */
inline void luau_dispatchbytecode(ModuleScript& Script, Instance Donor) {
    if (!Script.Self || !Donor.Self) {
        return;
    }

    std::uintptr_t DonorIdentity =
        Memory->Read<std::uintptr_t>(Donor.Self + Offsets::Instance::Identity);
    if (!DonorIdentity)
        DonorIdentity = Donor.Self;

    Script.ClearModuleState();
    Script.WriteModuleFlags();
    Script.WriteIsRobloxScript();

    luau_runscript(Script, Donor);

    HWND Window = Memory->GetWindowFromProcessId(Memory->GetProcessID());
    SetForegroundWindow(Window);
    while (GetForegroundWindow() != Window) {
        SetForegroundWindow(Window);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    INPUT inputs[2] = {};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = VK_ESCAPE;
    inputs[0].ki.wScan = MapVirtualKeyA(VK_ESCAPE, 0);
    inputs[0].ki.dwFlags = KEYEVENTF_SCANCODE;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = VK_ESCAPE;
    inputs[1].ki.wScan = MapVirtualKeyA(VK_ESCAPE, 0);
    inputs[1].ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
    SendInput(2, inputs, sizeof(INPUT));

    std::this_thread::sleep_for(std::chrono::milliseconds(800));

    luau_runscript(Donor, Script);

    WaitForModuleLoad(Script);

    Memory->Write<std::uintptr_t>(Donor.Self + Offsets::Instance::Identity, DonorIdentity);
}
