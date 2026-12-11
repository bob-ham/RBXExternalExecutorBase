#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include <string>
#include "Syscall.h"

/*
 * Remote process handle for RobloxPlayerBeta; every read/write goes through
 * indirect syscalls.
 */
class Memory_t final {
public:
    Memory_t() = default;
    ~Memory_t();

    static constexpr bool IsValid(std::uintptr_t Address) {
        return Address >= 0x10000 && Address <= 0x7FFFFFFEFFFF;
    }

    /* Resolves RobloxPlayerBeta.exe and attaches; no-op on failure. */
    void Init();

    /*
     * @in-> ProcessName: image name to match, e.g. "RobloxPlayerBeta.exe".
     *
     * Returns the PID, or 0 when no match is found.
     */
    std::uint32_t FindProcessID(const char* ProcessName);

    /*
     * @in-> ModuleName: module to match, e.g. "RobloxPlayerBeta.exe".
     *
     * Returns the module base, or 0 when no match is found.
     */
    std::uint64_t FindModuleAddress(const char* ModuleName);

    /*
     * @in-> PID: process whose top-level window to look up.
     *
     * Returns the visible owner window, or nullptr.
     */
    HWND GetWindowFromProcessId(DWORD PID);

    /*
     * Opens the target with PROCESS_ALL_ACCESS, falling back to duplicating a
     * handle out of the system handle table. Returns false on failure.
     */
    bool AttachToGame();

    /*
     * @in-> Address: address of a remote std::string.
     *
     * Returns at most 255 bytes, or "" when unreadable.
     */
    std::string ReadString(std::uintptr_t Address);

    /*
     * @in-> Address: remote address to read sizeof(T) bytes from.
     *
     * Returns a zero-initialised T when the read fails.
     */
    template <typename T>
    T Read(std::uintptr_t Address);

    /*
     * @in-> Address: remote address to write sizeof(T) bytes to.
     * @in-> Value:   value copied into the target.
     */
    template <typename T>
    void Write(std::uintptr_t Address, T Value);

    std::uint32_t GetProcessID();
    std::uint64_t GetModuleAddress();
    HANDLE GetProcess();

private:
    DWORD PID = 0;
    std::uint64_t BaseAddress = 0x0;
    HANDLE GameHandle = nullptr;
};


inline std::uint32_t Memory_t::GetProcessID() { return this->PID; }

inline bool Memory_t::AttachToGame() {
    HANDLE direct = OpenProcess(PROCESS_ALL_ACCESS, FALSE, this->PID);
    if (direct) {
        this->GameHandle = direct;
        return true;
    }

    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    typedef NTSTATUS(NTAPI* _RtlAdjustPrivilege)(ULONG, BOOLEAN, BOOLEAN, PBOOLEAN);
    auto RtlAdjustPrivilege = (_RtlAdjustPrivilege)GetProcAddress(ntdll, "RtlAdjustPrivilege");

    BOOLEAN old_priv;
    if (RtlAdjustPrivilege)
        RtlAdjustPrivilege(20, TRUE, FALSE, &old_priv);

    NTSTATUS Status = 0;
    ULONG    Size = 0x10000;
    Syscall::PSYSTEM_HANDLE_INFORMATION hInfo = nullptr;

    do {
        if (hInfo) VirtualFree(hInfo, 0, MEM_RELEASE);
        Size *= 2;
        hInfo = (Syscall::PSYSTEM_HANDLE_INFORMATION)VirtualAlloc(NULL, Size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!hInfo) return false;

        ULONG ReturnLength = 0;
        Status = Syscall::QuerySystemInformation(Syscall::SystemHandleInformation, hInfo, Size, &ReturnLength);
    } while (Status == (NTSTATUS)0xC0000004);

    if (!NT_SUCCESS(Status)) {
        VirtualFree(hInfo, 0, MEM_RELEASE);
        return false;
    }

    HANDLE Result = nullptr;
    Syscall::OBJECT_ATTRIBUTES ObjAttr = { sizeof(Syscall::OBJECT_ATTRIBUTES), nullptr, nullptr, 0, nullptr, nullptr };

    for (ULONG i = 0; i < hInfo->HandleCount; i++) {
        Syscall::SYSTEM_HANDLE SH = hInfo->Handles[i];
        if (!SH.Handle) continue;

        Syscall::CLIENT_ID CID = { (HANDLE)(ULONG_PTR)SH.ProcessId, nullptr };
        HANDLE OwnerHandle = nullptr;

        Status = Syscall::OpenProcess(&OwnerHandle, PROCESS_DUP_HANDLE, &ObjAttr, &CID);
        if (!NT_SUCCESS(Status) || !OwnerHandle) continue;

        HANDLE DupHandle = nullptr;
        Status = Syscall::DuplicateObject(OwnerHandle, (HANDLE)(ULONG_PTR)SH.Handle, GetCurrentProcess(), &DupHandle, PROCESS_ALL_ACCESS, 0, 0);
        Syscall::Close(OwnerHandle);

        if (NT_SUCCESS(Status) && DupHandle && GetProcessId(DupHandle) == this->PID) {
            Result = DupHandle;
            break;
        }
        if (DupHandle) Syscall::Close(DupHandle);
    }

    VirtualFree(hInfo, 0, MEM_RELEASE);
    this->GameHandle = Result;
    return this->GameHandle != nullptr;
}

inline HANDLE Memory_t::GetProcess() { return this->GameHandle; }

inline std::uint64_t Memory_t::FindModuleAddress(const char *ModuleName) {
    HANDLE hSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, this->PID);
    if (hSnapshot == INVALID_HANDLE_VALUE) return 0;

    MODULEENTRY32 ModEntry;
    ModEntry.dwSize = sizeof(MODULEENTRY32);

    std::uint64_t BaseAddr = 0;

    if (Module32First(hSnapshot, &ModEntry)) {
        do {
            if (_stricmp(ModEntry.szModule, ModuleName) == 0) {
                BaseAddr = reinterpret_cast<std::uint64_t>(ModEntry.modBaseAddr);
                break;
            }
        } while (Module32Next(hSnapshot, &ModEntry));
    }

    CloseHandle(hSnapshot);
    this->BaseAddress = BaseAddr;
    return BaseAddr;
}

inline std::uint64_t Memory_t::GetModuleAddress() { return this->BaseAddress; }

template <typename T>
inline T Memory_t::Read(std::uintptr_t Address) {
    T Buffer{};
    NTSTATUS Status = Syscall::ReadVirtualMemory(this->GameHandle, (PVOID)Address, &Buffer, sizeof(T), nullptr);
    if (Status >= 0) return Buffer;
    return T{};   
}

template <typename T>
inline void Memory_t::Write(std::uintptr_t Address, T Value) {
    SIZE_T BytesWritten;
    Syscall::WriteVirtualMemory(this->GameHandle, (PVOID)Address, &Value, sizeof(T), &BytesWritten);
}

inline Memory_t::~Memory_t() {
    if (this->GameHandle) Syscall::Close(this->GameHandle);
}

inline std::uint32_t Memory_t::FindProcessID(const char *ProcessName) {
    HANDLE Snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (Snapshot == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32 Entry;
    Entry.dwSize = sizeof(PROCESSENTRY32);

    if (Process32First(Snapshot, &Entry)) {
        do {
            if (_stricmp(Entry.szExeFile, ProcessName) == 0) {
                CloseHandle(Snapshot);
                this->PID = Entry.th32ProcessID;
                return this->PID;
            }
        } while (Process32Next(Snapshot, &Entry));
    }

    CloseHandle(Snapshot);
    return 0;
}

inline std::string Memory_t::ReadString(std::uintptr_t Address) {
    if (!Address || !IsValid(Address)) return "";
    int Size = Read<int>(Address + 0x10);
    if (Size <= 0 || Size > 255) return "";
    std::uintptr_t PStr = (Size >= 16) ? Read<std::uintptr_t>(Address) : Address;
    if (!PStr || !IsValid(PStr)) return "";
    char Buf[256] = { 0 };
    Syscall::ReadVirtualMemory(this->GameHandle, (PVOID)PStr, Buf, Size, nullptr);
    return std::string(Buf, Size);
}

inline void Memory_t::Init() {
    Syscall::Init();
    this->FindProcessID("RobloxPlayerBeta.exe");
    this->FindModuleAddress("RobloxPlayerBeta.exe");
    if (!this->AttachToGame()) return;
}

inline HWND Memory_t::GetWindowFromProcessId(DWORD PID) {
    struct HandleData {
        DWORD ProcessId;
        HWND  WindowHandle;
    };

    HandleData Data = { PID, nullptr };

    auto EnumWindowsCallback = [](HWND Hwnd, LPARAM LParam) -> BOOL {
        HandleData& Data = *reinterpret_cast<HandleData*>(LParam);
        DWORD WindowPid = 0;
        GetWindowThreadProcessId(Hwnd, &WindowPid);

        if (WindowPid == Data.ProcessId) {
            if (IsWindowVisible(Hwnd) && GetWindow(Hwnd, GW_OWNER) == nullptr) {
                Data.WindowHandle = Hwnd;
                return FALSE;
            }
        }
        return TRUE;
        };

    EnumWindows(EnumWindowsCallback, reinterpret_cast<LPARAM>(&Data));
    return Data.WindowHandle;
}

inline Memory_t* GetMemory() {
    static Memory_t Instance;
    return &Instance;
}

#define Memory GetMemory()
