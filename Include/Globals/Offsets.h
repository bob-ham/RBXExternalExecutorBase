/*
 * Offsets.h
 * Remote offsets for RobloxPlayerBeta 0.742.0.7421053.
 */
#pragma once
#include <cstdint>

namespace Offsets {
    inline constexpr std::uintptr_t DataModelArbiter = 0x9B1EF88;
    inline constexpr std::uintptr_t ArbiterToDataModel = 0x1F8;

    namespace Instance {
        inline constexpr std::uintptr_t NameContainer = 0x68;
        inline constexpr std::uintptr_t Name = 0x0;
        inline constexpr std::uintptr_t ChildrenStart = 0x70;
        inline constexpr std::uintptr_t ChildrenEnd = 0x8;
        inline constexpr std::uintptr_t ChildStride = 0x10;
        /* Script self reference; swapping it redirects VM dispatch. */
        inline constexpr std::uintptr_t Identity = 0x8;
    }

    namespace ByteCode {
        inline constexpr std::uintptr_t Pointer = 0x18;
        inline constexpr std::uintptr_t Size = 0x28;
        inline constexpr std::uintptr_t ModuleScriptByteCode = 0x120;
    }

    namespace ModuleScript {
        inline constexpr std::uintptr_t VmFlags = 0x12C;
        inline constexpr std::uintptr_t IsRobloxScript = 0x130;
        inline constexpr std::uintptr_t VmState = 0x138;
        inline constexpr std::uintptr_t MaxVmFlags = 0x100000000;

        enum VmStateValue {
            VM_NOT_RUNNING = 0,
            VM_LOADING = 1,
            VM_ERROR = 2,
            VM_LOADED_CACHED = 3,
        };
    }
}
