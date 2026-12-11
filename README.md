Created with love from _exthk. I wrote all the code, AI did all the comments/documentation. Hope you find it useful.

# RobloxExternalExecutorBase

External Luau executor base for Roblox. Reads and writes the target process through indirect syscalls, compiles Luau source locally, signs and compresses the bytecode, installs it into an existing `ModuleScript`, and forces the VM to dispatch it.

---

## Layout

```
rexec/
├── CMakeLists.txt              build, dependency fetches, Luau patches, clangd config
├── CMakePresets.json           clang-cl preset
├── Source/
│   └── main.cpp                example driver
└── Include/
    ├── Globals/
    │   └── Offsets.h           versioned remote offsets
    ├── SDK/
    │   ├── Memory.h            process handle, read/write, module lookup
    │   ├── Syscall.h           indirect syscalls + halo's gate
    │   └── Sdk.h               Instance, ModuleScript, Globals resolvers
    └── RBX/
        ├── LCompileBytecode.h  compile -> sign -> compress
        ├── LInitScript.h       init source, %CLIENT_PID% substitution, compile cache
        ├── LSetScriptBytecode.h installs bytecode into a ModuleScript
        ├── LRunScript.h        identity write primitive
        ├── LDispatch.h         module state + identity spoof + ESC + load wait
        ├── LReplaceBytecode.h  dispatch and revert
        └── LExecuteActor.h     dispatch and keep
```

Everything under `Include/RBX/signer` is the portable BLAKE3 + signer implementation.

---

## Build

Requirements:

- Windows 11 x64
- LLVM / clang-cl
- Ninja
- CMake 3.25+
- Visual Studio 2022 (Windows SDK + linker)

Configure and build:

```
cmake --preset clang-cl
cmake --build --preset clang-cl
```

Output: `Build/clang-cl/rexec.exe`.

The `clang-cl` preset writes `Build/clang-cl/compile_commands.json`, and a `rexec_compile_commands` target copies it to the repo root so clangd finds it without extra configuration. CMake also generates `.clangd` with the full include list, so headers resolve the same way as `.cpp` files. Delete `.cache/clangd` if flags ever look stale.

### Dependencies

Fetched with `FetchContent`, built static:

| Dependency | Version | Notes |
| --- | --- | --- |
| Luau | 0.749 | compiler + bytecode builder |
| xxHash | 0.8.4 | `XXH_INLINE_ALL`, header-only use |
| zstd | 1.6.0 | `SOURCE_SUBDIR build/cmake` |
| BLAKE3 | vendored | portable sources only, `BLAKE3_NO_SSE2/SSE41/AVX2/AVX512` |

Headers are available as `<xxhash.h>` and `<zstd.h>` to every target that links them.

---

## Luau integration

The vendored Luau is patched at configure time (idempotent string replacement, re-applied on a fresh clone) to expose an encoder hook.

`BytecodeBuilder.h` gains:

```cpp
class BytecodeEncoder
{
public:
    virtual ~BytecodeEncoder() = default;
    virtual void encode(uint32_t* data, size_t count) = 0;
};
```

and `BytecodeBuilder` gains a virtual `encode` that forwards to an optional external encoder:

```cpp
virtual void encode(uint32_t* data, size_t count)
{
    if (encoder)
        encoder->encode(data, count);
}

public:
    void setEncoder(BytecodeEncoder* enc) { encoder = enc; }

protected:
    BytecodeEncoder* encoder = nullptr;
```

`Compiler.h` / `Compiler.cpp` gain a defaulted fourth parameter:

```cpp
std::string compile(
    const std::string& source,
    const CompileOptions& options = {},
    const ParseOptions& parseOptions = {},
    BytecodeEncoder* encoder = nullptr);
```

`compile` calls `bcb.setEncoder(encoder)`, and `BytecodeBuilder::writeFunction` invokes `encode(insns.data(), insns.size())` on the live instruction buffer of every proto before it is serialized. Existing three-argument calls still resolve.

---

## Bytecode pipeline

`luau_compilebytecode(source)` runs three stages:

1. **Compile** — `Luau::compile(source, options, {}, &encoder)` with `debugLevel = 2`, `optimizationLevel = 0`, and the mutable globals list the target environment expects. The encoder scales every opcode byte in place by 227:

   ```cpp
   for (auto i = 0ul; i < count;) {
       auto& OpCode = *reinterpret_cast<std::uint8_t*>(data + i);
       i += Luau::getOpLength(LuauOpcode(OpCode));
       OpCode *= 227;
   }
   ```

   227 is odd, so the transform is invertible: `227⁻¹ mod 256 = 203`. The loader must multiply by 203.

2. **Sign** — `GetSigner().sign(bytes)` over the encoded bytecode via the BLAKE3-backed signer.

3. **Compress** — zstd at max level, wrapped in a small header:

   ```
   'RSB1' | uncompressed size (u32 LE) | zstd payload
   ```

   The whole buffer is then XOR-obfuscated with an xxh32 key derived from itself:

   ```cpp
   HashKey = XXH32(buffer, size, 42);
   buffer[i] ^= (HashKeyBytes[i % 4] + i * 41) & 0xFF;
   ```

   XOR is an involution, so the loader reverses it with the same loop, then reads the XORed hash back out.

Public entry point:

```cpp
inline std::pair<bool, std::string> luau_compilebytecode(const std::string& Source);
```

Returns `{true, payload}` on success, `{false, compiler error}` otherwise.

---

## SDK

### Memory

`Memory_t` owns the remote handle. Every read/write goes through indirect syscalls.

```cpp
Memory->Init();                            // resolve PID/module, attach, init syscalls
Memory->GetProcessID();
Memory->GetModuleAddress();
Memory->GetProcess();                      // null when attach failed
Memory->Read<T>(address);
Memory->Write<T>(address, value);
Memory->ReadString(address);               // remote std::string, max 255 bytes
Memory->GetWindowFromProcessId(pid);
```

`Init` no-ops on failure. A non-null `GetProcess()` is the attach check.

### Syscall

`Syscall::Init()` locates a `syscall; ret` gadget in `ntdll`'s `.text` and resolves SSNs from the export table. When a stub is hooked it walks neighbouring exports (halo's gate) and corrects the number. Stubs are built once in an executable page and cached by SSN, so return addresses stay out of `ntdll`.

### Instance / ModuleScript

`Instance` is a remote handle: `Self` plus `Name()`, `Children()`, `FindFirstChild()`, `Valid()`.

`ModuleScript` adds bytecode control:

```cpp
void ClearModuleState() const;      // VmState = VM_NOT_RUNNING
void WriteModuleFlags() const;      // VmFlags = MaxVmFlags
void WriteIsRobloxScript() const;   // IsRobloxScript = 1
void SpoofWith(std::uintptr_t);     // identity = instance
void SetBytecode(const std::string&);
void RevertBytecode();
```

`SetBytecode` reads the script's embedded bytecode container (`+0x120`), saves the original pointer/size, allocates remote memory, writes the blob, and repoints the container. `RevertBytecode` restores the pointer/size and frees the allocation.

### Globals

```cpp
Globals::PopulateGlobals();   // after Memory->Init()
```

Resolves and caches:

| Global | Path |
| --- | --- |
| `DataModel` | arbiter global in the Roblox module |
| `EventConnection` | `CoreGui.RobloxGui.Modules.Common.EventConnection` |
| `PlayerListManager` | `CoreGui.RobloxGui.Modules.PlayerList.PlayerListManager` |

---

## RBX layer

| Function | Signature | Purpose |
| --- | --- | --- |
| `luau_compilebytecode` | `(const std::string&) -> pair<bool,string>` | compile, sign, compress |
| `luau_substitutepid` | `(string&, const string&)` | replace `%CLIENT_PID%` in place |
| `luau_readinitscript` | `(const std::string&) -> bool` | substitute PID into `InitScript::Source`, compile into `InitScript::Compiled` |
| `luau_writeinitscript` | `(ModuleScript&)` | install `InitScript::Compiled` |
| `luau_setscriptbytecode` | `(ModuleScript&, const std::string&)` | install an arbitrary payload |
| `luau_runscript` | `(Instance, Instance)` | write `Script.identity = Script2.Self` |
| `luau_dispatchbytecode` | `(ModuleScript&, Instance)` | state writes, identity spoof, ESC, wait, donor restore |
| `luau_replacebytecode` | `(ModuleScript&, Instance, const std::string&)` | compile, dispatch, revert |
| `luau_replacebytecode` | `(Instance, Instance)` | dispatch `InitScript::Compiled` and revert |
| `luau_executeactor` | `(ModuleScript&, Instance, const std::string&)` | compile, dispatch, keep payload installed |
| `luau_executeactor` | `(ModuleScript&, Instance)` | dispatch `InitScript::Compiled`, keep payload |

---

## Example

`Source/main.cpp`:

```cpp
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
    )");

    std::puts("done");
    return 0;
}
```

Order matters:

1. `Memory->Init()` — attach and syscall setup.
2. `Globals::PopulateGlobals()` — needs the attached module to resolve instances.
3. `luau_readinitscript` — compile init payload.
4. `luau_replacebytecode` / `luau_executeactor` — dispatch.

Before step 3 every `luau_` call would read through a null handle.

---

## Dispatch semantics

`luau_dispatchbytecode` is the shared engine for replace and execute:

```cpp
Script.ClearModuleState();
Script.WriteModuleFlags();
Script.WriteIsRobloxScript();

luau_runscript(Script, Donor);          // Script.identity = Donor.Self

// focus the game window, send ESC, sleep 800ms

luau_runscript(Donor, Script);          // Donor.identity = Script.Self

WaitForModuleLoad(Script);              // VmState == VM_LOADED_CACHED or VM_ERROR

Memory->Write<std::uintptr_t>(
    Donor.Self + Offsets::Instance::Identity, DonorIdentity);
```

Two writes, two different jobs:

- **`Script.identity = Donor`** — the script whose bytecode was replaced executes in the donor's context.
- **`Donor.identity = Script`** — what makes the VM pick the script up on the next dispatch.

The donor's original identity is saved at the start and restored only after `VmState` reports the module actually loaded. Restoring earlier aborts the load; never restoring leaves `PlayerListManager` cross-linked to the payload and it will not close.

The script's own identity is intentionally left pointing at the donor. The running thread depends on it.

`luau_replacebytecode` reverts the bytecode container after dispatch. `luau_executeactor` does not — the payload stays installed.

---

## Offsets

`Include/Globals/Offsets.h`, RobloxPlayerBeta `0.742.0.7421053`.

| Name | Value |
| --- | --- |
| `DataModelArbiter` | `0x9B1EF88` |
| `ArbiterToDataModel` | `0x1F8` |
| `Instance::NameContainer` | `0x68` |
| `Instance::Name` | `0x0` |
| `Instance::ChildrenStart` | `0x70` |
| `Instance::ChildrenEnd` | `0x8` |
| `Instance::ChildStride` | `0x10` |
| `Instance::Identity` | `0x8` |
| `ByteCode::Pointer` | `0x18` |
| `ByteCode::Size` | `0x28` |
| `ByteCode::ModuleScriptByteCode` | `0x120` |
| `ModuleScript::VmFlags` | `0x12C` |
| `ModuleScript::IsRobloxScript` | `0x130` |
| `ModuleScript::VmState` | `0x138` |
| `ModuleScript::MaxVmFlags` | `0x100000000` |

`VmStateValue`: `VM_NOT_RUNNING = 0`, `VM_LOADING = 1`, `VM_ERROR = 2`, `VM_LOADED_CACHED = 3`.

Offsets change every Roblox update. Update this file, not call sites.

---

## Troubleshooting

**Exits 1 immediately.** No `RobloxPlayerBeta.exe` found or attach failed. `Memory->GetProcess()` is null.

**Nothing executes and `WaitForModuleLoad` always times out.** `VmState` never leaves `VM_NOT_RUNNING`, so the dispatch never started. The usual missing piece is the load-module flag write (`Memory->Write(Memory->GetModuleAddress() + FFlag::EnableLoadModule, 1)`) before dispatch. That offset is not in `Offsets.h` yet.

**Executes but the game hangs on close.** The donor identity was never restored, or was restored before load. Check the `WaitForModuleLoad` result and the restore write.

**Loads but payload does nothing.** The bytecode transform and the loader must match: `op * 227` on write, `op * 203` on read, plus the `RSB1` header and the xxh32 XOR undo. A mismatch shows up as an immediate VM error, not a silent no-op.

**clangd shows stale flags.** Delete `.cache/clangd`, regenerate with `cmake --preset clang-cl`.
