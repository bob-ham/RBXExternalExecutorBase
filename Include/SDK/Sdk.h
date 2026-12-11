#pragma once
#include "Memory.h" 
#include <string>
#include <vector>

#include "../Globals/Offsets.h"

/*
 * Thin handle around a remote Roblox Instance; Self is the remote address.
 */
class Instance {
public:
    std::uintptr_t Self = 0x0;

    Instance() = default;
    explicit Instance(std::uintptr_t a) : Self(a) {}

    bool Valid() const { return this->Self != 0 && Memory->IsValid(this->Self); }

    explicit operator bool() const { return this->Valid(); }
    bool operator==(const Instance& OtherInstance) const { return this->Self == OtherInstance.Self; }
    bool operator!=(const Instance& OtherInstance) const { return this->Self != OtherInstance.Self; }

    /* Returns the instance name, or "" when the handle is invalid. */
    std::string Name() const {
        if (!this->Valid()) return {};
        auto NameContainer = Memory->Read<std::uintptr_t>(this->Self + Offsets::Instance::NameContainer);
        if (!Memory->IsValid(NameContainer)) return {};
        return Memory->ReadString(NameContainer + Offsets::Instance::Name);
    }

    /* Returns every child, skipping entries that are not readable. */
    std::vector<Instance> Children() const {
        std::vector<Instance> out;
        if (!this->Valid()) return out;

        auto Container = Memory->Read<std::uintptr_t>(this->Self + Offsets::Instance::ChildrenStart);
        if (!Memory->IsValid(Container)) return out;

        auto start = Memory->Read<std::uintptr_t>(Container);
        auto end = Memory->Read<std::uintptr_t>(Container + Offsets::Instance::ChildrenEnd);

        if (!start || !end || end <= start || (end - start) > 0x10000) return out;

        for (auto ptr = start; ptr < end; ptr += 0x8) {
            auto child = Memory->Read<std::uintptr_t>(ptr);
            if (!child || !Memory->IsValid(child)) continue;
            out.emplace_back(child);
        }
        return out;
    }

    /*
     * @in-> nm: child name to search for.
     *
     * Returns the first direct child with that name, or an empty Instance.
     */
    Instance FindFirstChild(const std::string& nm) const {
        for (auto& c : this->Children()) {
            if (c.Name() == nm) return c;
        }
        return {};
    }

    /* Reinterprets the handle as another Instance-derived type. */
    template <typename T> T As() const { return T(Self); }
};

/*
 * ModuleScript handle: bytecode swap plus the state writes the VM needs before
 * it will load the script again.
 */
class ModuleScript final : public Instance {
private:
    std::uintptr_t MaxFlags = Offsets::ModuleScript::MaxVmFlags;
    std::uintptr_t Embedded = 0;
    std::uintptr_t OriginalPtr = 0;
    std::uint64_t OriginalSize = 0;
    LPVOID NewMem = nullptr;

public:
    ModuleScript(const Instance &instance) : Instance(instance) {}
    explicit ModuleScript(std::uintptr_t A) : Instance(A) {}

    /* Marks the script as not running so the VM reloads it on next dispatch. */
    inline void ClearModuleState() const {
        if (!this->Valid())
            return;
        Memory->Write<Offsets::ModuleScript::VmStateValue>(
            this->Self + Offsets::ModuleScript::VmState,
            Offsets::ModuleScript::VmStateValue::VM_NOT_RUNNING);
    }

    /* Sets every VM flag bit. */
    inline void WriteModuleFlags() const {
        if (!this->Valid())
            return;
        Memory->Write<std::uintptr_t>(
            this->Self + Offsets::ModuleScript::VmFlags, this->MaxFlags);
    }

    /* Allows the ModuleScript to run as if it were a Roblox script. */
    inline void WriteIsRobloxScript() const {
        if (!this->Valid())
            return;
        Memory->Write<std::uintptr_t>(
            this->Self + Offsets::ModuleScript::IsRobloxScript, 0x1);
    }

    /*
     * @in-> instance: address written into the script identity field.
     */
    void SpoofWith(std::uintptr_t instance);

    /*
     * @in-> bytecode: blob to install; the previous pointer/size are kept for
     *                 RevertBytecode().
     */
    void SetBytecode(const std::string &bytecode);

    /* Restores the original bytecode pointer/size and frees the copy. */
    void RevertBytecode();
};

inline void ModuleScript::SetBytecode(const std::string &bytecode) {
  if (!Valid())
    return;

  auto bytes = std::vector<char>(bytecode.begin(), bytecode.end());
  size_t size = bytes.size();

  Embedded =
      Memory->Read<uintptr_t>(Self + Offsets::ByteCode::ModuleScriptByteCode);
  OriginalPtr = Memory->Read<uintptr_t>(Embedded + Offsets::ByteCode::Pointer);
  OriginalSize = Memory->Read<uint64_t>(Embedded + Offsets::ByteCode::Size);

  NewMem = VirtualAllocEx(Memory->GetProcess(), nullptr, size,
                          MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  if (!NewMem)
    return;

  SIZE_T written;
  if (!WriteProcessMemory(Memory->GetProcess(), NewMem, bytes.data(), size,
                          &written)) {
    VirtualFreeEx(Memory->GetProcess(), NewMem, 0, MEM_RELEASE);
    NewMem = nullptr;
    return;
  }

  Memory->Write<uintptr_t>(Embedded + Offsets::ByteCode::Pointer,
                           reinterpret_cast<uintptr_t>(NewMem));
  Memory->Write<uint64_t>(Embedded + Offsets::ByteCode::Size,
                          static_cast<uint64_t>(size));
}

inline void ModuleScript::RevertBytecode() {
  if (!Embedded || !NewMem)
    return;

  Memory->Write<std::uintptr_t>(Embedded + Offsets::ByteCode::Pointer,
                                OriginalPtr);
  Memory->Write<std::uint64_t>(Embedded + Offsets::ByteCode::Size,
                               OriginalSize);
  VirtualFreeEx(Memory->GetProcess(), NewMem, 0, MEM_RELEASE);

  Embedded = 0;
  OriginalSize = 0;
  OriginalPtr = 0;
  NewMem = nullptr;
}

inline void ModuleScript::SpoofWith(std::uintptr_t instance) {
  Memory->Write<std::uintptr_t>(Self + Offsets::Instance::Identity, instance);
}

namespace Globals {
    /* Resolves the DataModel from the arbiter global in the Roblox module. */
    inline Instance GetDataModel() {
        std::uintptr_t Arbiter = Memory->Read<std::uintptr_t>(Memory->GetModuleAddress() + Offsets::DataModelArbiter);
        return Instance(Memory->Read<std::uintptr_t>(Arbiter + Offsets::ArbiterToDataModel));
    }
    /* Resolves CoreGui.RobloxGui.Modules.Common.EventConnection. */
    inline Instance GetEventConnection() {
        return GetDataModel()
        .FindFirstChild("CoreGui")
        .FindFirstChild("RobloxGui")
        .FindFirstChild("Modules")
        .FindFirstChild("Common")
        .FindFirstChild("EventConnection");
    }
    /* Resolves CoreGui.RobloxGui.Modules.PlayerList.PlayerListManager. */
    inline Instance GetPlayerListManager() {
        return GetDataModel()
        .FindFirstChild("CoreGui")
        .FindFirstChild("RobloxGui")
        .FindFirstChild("Modules")
        .FindFirstChild("PlayerList")
        .FindFirstChild("PlayerListManager");
    }
    inline Instance DataModel = Instance(0);
    inline Instance PlayerListManager = Instance(0);
    inline Instance EventConnection = Instance(0);
    /* Caches the instances above; call once after the game is attached. */
    inline void PopulateGlobals() {
        DataModel = GetDataModel();
        EventConnection = GetEventConnection();
        PlayerListManager = GetPlayerListManager();
    }
}
