// Diagnostic heap allocation-site profiler (legacy #3858). Injected by eawr_heaprun; never part of a kit or the player.
// Records every live heap block and direct VirtualAlloc commit with its call stack and writes per-stack totals.
//
// Environment (read once, at load):
//   EAWR_HEAPPROF_OUT  output path prefix; a dump is written to <prefix>.<seconds>.txt
//   EAWR_HEAPPROF_AT   comma-separated seconds after load to dump at (default 240)
// The viewer also asks for a dump at each load mark (--eawr-memory-attribution), written to <prefix>.<mark>.txt.
//
// Nothing here may allocate from a process heap: all storage comes from VirtualAlloc made by this module, whose
// import table is left unpatched.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>

#include <cstddef>
#include <cstdint>
#include <initializer_list>

namespace {

constexpr std::uint32_t kMaxFrames = 32;
constexpr std::uint32_t kShards = 64;
constexpr std::uint32_t kHeadsPerShard = 1u << 18;
constexpr std::uint32_t kNodesPerShard = 1u << 21;
constexpr std::uint32_t kStackSlots = 1u << 22;
constexpr std::uint32_t kStacks = 1u << 21;
constexpr std::size_t kFrameArena = std::size_t{kStacks} * 24;
constexpr std::uint32_t kKindHeap = 0;
constexpr std::uint32_t kKindVirtual = 1;

using AllocFn = PVOID(NTAPI*)(PVOID, ULONG, SIZE_T);
using ReallocFn = PVOID(NTAPI*)(PVOID, ULONG, PVOID, SIZE_T);
using FreeFn = BOOLEAN(NTAPI*)(PVOID, ULONG, PVOID);
using VirtualAllocFn = LPVOID(WINAPI*)(LPVOID, SIZE_T, DWORD, DWORD);
using VirtualFreeFn = BOOL(WINAPI*)(LPVOID, SIZE_T, DWORD);

AllocFn real_alloc;
ReallocFn real_realloc;
FreeFn real_free;
VirtualAllocFn real_virtual_alloc;
VirtualFreeFn real_virtual_free;

struct Stack {
    std::uint64_t hash;
    std::uint64_t first_frame;
    std::uint32_t frames;
    std::uint32_t kind;
    std::uint32_t size_class; // floor(log2(bytes)): one record per stack and class, so class totals are exact
    volatile LONG64 live_bytes;
    volatile LONG64 live_count;
    volatile LONG64 total_bytes;
    volatile LONG64 total_count;
};

struct Node {
    std::uintptr_t address;
    std::uint64_t size;
    std::uint32_t stack;
    std::uint32_t next; // index + 1; 0 ends the chain
};

// A reservation that commits in 1 MiB steps.
struct Arena {
    std::uint8_t* base;
    std::size_t reserved;
    std::size_t committed;
};

struct Shard {
    SRWLOCK lock;
    std::uint32_t* heads;
    Arena nodes;
    std::uint32_t used;
    std::uint32_t free_list;
};

Shard shards[kShards];
SRWLOCK stack_lock = SRWLOCK_INIT;
std::uint32_t* stack_slots; // index + 1
Stack* stacks;
std::uint32_t stack_count;
std::uintptr_t* frame_arena;
std::uint64_t frame_count;
Arena stack_arena;
Arena frame_commit;
volatile LONG64 own_committed;
volatile LONG64 untracked_frees;
volatile LONG64 dropped;
DWORD guard_slot = TLS_OUT_OF_INDEXES;
HMODULE self_module;
char output_prefix[1024];
char dump_at[256];

void* reserve(const std::size_t bytes) {
    return real_virtual_alloc(nullptr, bytes, MEM_RESERVE, PAGE_READWRITE);
}

void* commit_all(const std::size_t bytes) {
    void* memory = real_virtual_alloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (memory) InterlockedAdd64(&own_committed, static_cast<LONG64>(bytes));
    return memory;
}

bool commit_to(Arena& arena, const std::size_t bytes) {
    if (bytes <= arena.committed) return true;
    if (bytes > arena.reserved) return false;
    constexpr std::size_t step = std::size_t{1} << 20;
    std::size_t target = (bytes + step - 1) & ~(step - 1);
    if (target > arena.reserved) target = arena.reserved;
    if (!real_virtual_alloc(arena.base + arena.committed, target - arena.committed, MEM_COMMIT, PAGE_READWRITE))
        return false;
    InterlockedAdd64(&own_committed, static_cast<LONG64>(target - arena.committed));
    arena.committed = target;
    return true;
}

std::uint64_t mix(std::uint64_t value) {
    value ^= value >> 33;
    value *= 0xff51afd7ed558ccdULL;
    value ^= value >> 33;
    return value;
}

std::uint32_t log2_floor(std::size_t bytes) {
    std::uint32_t result = 0;
    while (bytes > 1) {
        bytes >>= 1;
        ++result;
    }
    return result;
}

// Returns stack index + 1, or 0 when a table is full.
std::uint32_t intern_stack(const std::uint32_t kind, const std::uint32_t size_class) {
    void* frames[kMaxFrames];
    const std::uint32_t count = RtlCaptureStackBackTrace(2, kMaxFrames, frames, nullptr);
    std::uint64_t hash = mix((std::uint64_t{size_class} << 8) + kind + 1);
    for (std::uint32_t index = 0; index < count; ++index)
        hash = mix(hash ^ reinterpret_cast<std::uintptr_t>(frames[index]));
    std::uint32_t slot = static_cast<std::uint32_t>(hash) & (kStackSlots - 1);

    // Lock-free lookup: a slot is published (interlocked) only after its stack is complete, and entries never change.
    for (std::uint32_t probe = slot;; probe = (probe + 1) & (kStackSlots - 1)) {
        const std::uint32_t found = static_cast<std::uint32_t>(
            InterlockedCompareExchange(reinterpret_cast<volatile LONG*>(&stack_slots[probe]), 0, 0));
        if (!found) break;
        if (stacks[found - 1].hash == hash) return found;
    }

    AcquireSRWLockExclusive(&stack_lock);
    while (stack_slots[slot] && stacks[stack_slots[slot] - 1].hash != hash) slot = (slot + 1) & (kStackSlots - 1);
    std::uint32_t result = stack_slots[slot];
    if (!result && stack_count < kStacks && commit_to(stack_arena, std::size_t{stack_count + 1} * sizeof(Stack))
        && commit_to(frame_commit, (frame_count + count) * sizeof(std::uintptr_t))) {
        Stack& stack = stacks[stack_count];
        stack.hash = hash;
        stack.first_frame = frame_count;
        stack.frames = count;
        stack.kind = kind;
        stack.size_class = size_class;
        for (std::uint32_t index = 0; index < count; ++index)
            frame_arena[frame_count + index] = reinterpret_cast<std::uintptr_t>(frames[index]);
        frame_count += count;
        result = ++stack_count;
        InterlockedExchange(reinterpret_cast<volatile LONG*>(&stack_slots[slot]), static_cast<LONG>(result));
    }
    ReleaseSRWLockExclusive(&stack_lock);
    return result;
}

void add(const void* address, const std::size_t size, const std::uint32_t kind) {
    const std::uint32_t id = intern_stack(kind, log2_floor(size));
    if (!id) {
        InterlockedIncrement64(&dropped);
        return;
    }
    const auto key = reinterpret_cast<std::uintptr_t>(address);
    const std::uint64_t hash = mix(key);
    Shard& shard = shards[hash % kShards];
    const std::uint32_t head = static_cast<std::uint32_t>(hash >> 32) & (kHeadsPerShard - 1);
    AcquireSRWLockExclusive(&shard.lock);
    std::uint32_t index = shard.free_list;
    Node* nodes = reinterpret_cast<Node*>(shard.nodes.base);
    if (index) {
        shard.free_list = nodes[index - 1].next;
    } else if (shard.used < kNodesPerShard && commit_to(shard.nodes, std::size_t{shard.used + 1} * sizeof(Node))) {
        index = ++shard.used;
    }
    if (index) {
        nodes[index - 1] = {key, size, id, shard.heads[head]};
        shard.heads[head] = index;
    }
    ReleaseSRWLockExclusive(&shard.lock);
    if (!index) {
        InterlockedIncrement64(&dropped);
        return;
    }
    Stack& stack = stacks[id - 1];
    InterlockedAdd64(&stack.live_bytes, static_cast<LONG64>(size));
    InterlockedIncrement64(&stack.live_count);
    InterlockedAdd64(&stack.total_bytes, static_cast<LONG64>(size));
    InterlockedIncrement64(&stack.total_count);
}

struct Removed {
    std::uint64_t size;
    std::uint32_t stack; // 0: the block was not tracked
};

Removed remove(const void* address) {
    const auto key = reinterpret_cast<std::uintptr_t>(address);
    const std::uint64_t hash = mix(key);
    Shard& shard = shards[hash % kShards];
    const std::uint32_t head = static_cast<std::uint32_t>(hash >> 32) & (kHeadsPerShard - 1);
    Removed removed{0, 0};
    AcquireSRWLockExclusive(&shard.lock);
    Node* nodes = reinterpret_cast<Node*>(shard.nodes.base);
    std::uint32_t* link = &shard.heads[head];
    while (*link) {
        const std::uint32_t index = *link;
        Node& node = nodes[index - 1];
        if (node.address == key) {
            removed = {node.size, node.stack};
            *link = node.next;
            node.next = shard.free_list;
            shard.free_list = index;
            break;
        }
        link = &node.next;
    }
    ReleaseSRWLockExclusive(&shard.lock);
    if (removed.stack) {
        Stack& stack = stacks[removed.stack - 1];
        InterlockedAdd64(&stack.live_bytes, -static_cast<LONG64>(removed.size));
        InterlockedDecrement64(&stack.live_count);
    }
    return removed;
}

bool enter() {
    if (TlsGetValue(guard_slot)) return false;
    TlsSetValue(guard_slot, reinterpret_cast<void*>(1));
    return true;
}
void leave() { TlsSetValue(guard_slot, nullptr); }

// The hooks keep the caller's last-error value: the profiler's own TlsGetValue and commits would change it.
PVOID NTAPI hook_alloc(PVOID heap, ULONG flags, SIZE_T size) {
    PVOID result = real_alloc(heap, flags, size);
    const DWORD error = GetLastError();
    if (result && enter()) {
        add(result, size, kKindHeap);
        leave();
    }
    SetLastError(error);
    return result;
}

PVOID NTAPI hook_realloc(PVOID heap, ULONG flags, PVOID block, SIZE_T size) {
    const DWORD before = GetLastError();
    const bool tracking = enter();
    // Removed before the real call: afterwards another thread may already own the old address.
    const Removed old = tracking && block ? remove(block) : Removed{0, 0};
    SetLastError(before);
    PVOID result = real_realloc(heap, flags, block, size);
    const DWORD error = GetLastError();
    if (tracking) {
        if (result) add(result, size, kKindHeap);
        else if (old.stack) add(block, static_cast<std::size_t>(old.size), kKindHeap);
        leave();
    }
    SetLastError(error);
    return result;
}

BOOLEAN NTAPI hook_free(PVOID heap, ULONG flags, PVOID block) {
    const DWORD error = GetLastError();
    if (block && enter()) {
        if (!remove(block).stack) InterlockedIncrement64(&untracked_frees);
        leave();
    }
    SetLastError(error);
    return real_free(heap, flags, block);
}

LPVOID WINAPI hook_virtual_alloc(LPVOID address, SIZE_T size, DWORD type, DWORD protect) {
    LPVOID result = real_virtual_alloc(address, size, type, protect);
    const DWORD error = GetLastError();
    // Commits only: a bare reservation costs no private bytes. A later commit inside it is recorded at its address.
    if (result && (type & MEM_COMMIT) && enter()) {
        remove(result);
        add(result, size, kKindVirtual);
        leave();
    }
    SetLastError(error);
    return result;
}

BOOL WINAPI hook_virtual_free(LPVOID address, SIZE_T size, DWORD type) {
    const DWORD error = GetLastError();
    if (address && (type & MEM_RELEASE) && enter()) {
        remove(address);
        leave();
    }
    SetLastError(error);
    return real_virtual_free(address, size, type);
}

struct Patch {
    void* from;
    void* to;
};
Patch patches[16];
std::uint32_t patch_count;

void add_patch(const wchar_t* module, const char* name, void* hook) {
    const HMODULE handle = GetModuleHandleW(module);
    if (!handle || patch_count == 16) return;
    void* address = reinterpret_cast<void*>(GetProcAddress(handle, name));
    if (address) patches[patch_count++] = {address, hook};
}

// Replaces import address table slots that resolve to a hooked function.
void patch_module(HMODULE module) {
    if (!module || module == self_module) return;
    if (module == GetModuleHandleW(L"ntdll.dll") || module == GetModuleHandleW(L"kernel32.dll")
        || module == GetModuleHandleW(L"kernelbase.dll")) return;
    auto* base = reinterpret_cast<std::uint8_t*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const auto& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IAT];
    if (!directory.VirtualAddress || !directory.Size) return;
    auto** slot = reinterpret_cast<void**>(base + directory.VirtualAddress);
    const std::size_t count = directory.Size / sizeof(void*);
    for (std::size_t index = 0; index < count; ++index) {
        for (std::uint32_t patch = 0; patch < patch_count; ++patch) {
            if (slot[index] != patches[patch].from) continue;
            DWORD protect = 0;
            if (VirtualProtect(&slot[index], sizeof(void*), PAGE_READWRITE, &protect)) {
                InterlockedExchangePointer(&slot[index], patches[patch].to);
                VirtualProtect(&slot[index], sizeof(void*), protect, &protect);
            }
            break;
        }
    }
}

struct LoadedData {
    ULONG flags;
    const void* full_name;
    const void* base_name;
    PVOID base;
    ULONG size;
};
using DllNotification = VOID(CALLBACK*)(ULONG, const LoadedData*, PVOID);
using RegisterNotification = LONG(NTAPI*)(ULONG, DllNotification, PVOID, PVOID*);

VOID CALLBACK on_dll(ULONG reason, const LoadedData* data, PVOID) {
    if (reason == 1) patch_module(static_cast<HMODULE>(data->base)); // 1: loaded, imports already resolved
}

struct Writer {
    HANDLE file;
    char buffer[1 << 16];
    std::size_t used;
    void flush() {
        DWORD written = 0;
        if (used) WriteFile(file, buffer, static_cast<DWORD>(used), &written, nullptr);
        used = 0;
    }
    void put(char c) {
        if (used == sizeof(buffer)) flush();
        buffer[used++] = c;
    }
    void text(const char* value) {
        while (*value) put(*value++);
    }
    void number(std::uint64_t value, const unsigned radix = 10) {
        char digits[24];
        int length = 0;
        do {
            digits[length++] = "0123456789abcdef"[value % radix];
            value /= radix;
        } while (value);
        while (length) put(digits[--length]);
    }
    void field(const char* name, const std::uint64_t value) {
        text("T ");
        text(name);
        put(' ');
        number(value);
        put('\n');
    }
};
Writer writer;
SRWLOCK dump_lock = SRWLOCK_INIT; // one dump at a time; it owns the writer
ULONGLONG began_ms;

// The calling thread must have the reentrancy guard set.
void dump(const char* label) {
    char path[1100];
    std::size_t length = 0;
    while (output_prefix[length] && length < sizeof(output_prefix)) {
        path[length] = output_prefix[length];
        ++length;
    }
    path[length++] = '.';
    for (std::size_t index = 0; label[index] && index < 48; ++index) path[length++] = label[index];
    for (const char* suffix = ".txt"; *suffix; ++suffix) path[length++] = *suffix;
    path[length] = 0;
    writer.file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (writer.file == INVALID_HANDLE_VALUE) return;
    writer.used = 0;
    writer.text("eawr-heapprof 1\n");
    writer.field("milliseconds", GetTickCount64() - began_ms);
    FILETIME time{};
    GetSystemTimeAsFileTime(&time);
    const std::uint64_t ticks = (std::uint64_t{time.dwHighDateTime} << 32) | time.dwLowDateTime;
    writer.field("unix_us", (ticks - 116444736000000000ULL) / 10);
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
        writer.field("private_bytes", counters.PrivateUsage);
        writer.field("working_set", counters.WorkingSetSize);
    }
    writer.field("profiler_bytes", static_cast<std::uint64_t>(own_committed));
    writer.field("untracked_frees", static_cast<std::uint64_t>(untracked_frees));
    writer.field("dropped", static_cast<std::uint64_t>(dropped));
    HMODULE modules[1024];
    DWORD needed = 0;
    if (EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) {
        for (DWORD index = 0; index < needed / sizeof(HMODULE) && index < 1024; ++index) {
            MODULEINFO info{};
            char name[MAX_PATH * 2];
            if (!GetModuleInformation(GetCurrentProcess(), modules[index], &info, sizeof(info))) continue;
            if (!GetModuleFileNameA(modules[index], name, sizeof(name))) continue;
            writer.text("M ");
            writer.number(reinterpret_cast<std::uintptr_t>(info.lpBaseOfDll), 16);
            writer.put(' ');
            writer.number(info.SizeOfImage, 16);
            writer.put(' ');
            writer.text(name);
            writer.put('\n');
        }
    }
    const std::uint32_t count = static_cast<std::uint32_t>(InterlockedCompareExchange(reinterpret_cast<volatile LONG*>(&stack_count), 0, 0));
    // S kind size_class live_bytes live_count total_bytes total_count frames... (leaf first)
    for (std::uint32_t index = 0; index < count; ++index) {
        const Stack& stack = stacks[index];
        const auto live = static_cast<std::uint64_t>(stack.live_bytes);
        const auto total = static_cast<std::uint64_t>(stack.total_bytes);
        // Churn-only stacks under 1 MiB in total are noise.
        if (!stack.live_count && total < (1u << 20)) continue;
        writer.text("S ");
        writer.number(stack.kind);
        writer.put(' ');
        writer.number(stack.size_class);
        writer.put(' ');
        writer.number(live);
        writer.put(' ');
        writer.number(static_cast<std::uint64_t>(stack.live_count));
        writer.put(' ');
        writer.number(total);
        writer.put(' ');
        writer.number(static_cast<std::uint64_t>(stack.total_count));
        for (std::uint32_t frame = 0; frame < stack.frames; ++frame) {
            writer.put(' ');
            writer.number(frame_arena[stack.first_frame + frame], 16);
        }
        writer.put('\n');
    }
    writer.text("END\n");
    writer.flush();
    CloseHandle(writer.file);
}

void locked_dump(const char* label) {
    AcquireSRWLockExclusive(&dump_lock);
    dump(label);
    ReleaseSRWLockExclusive(&dump_lock);
}

DWORD WINAPI dump_thread(LPVOID) {
    TlsSetValue(guard_slot, reinterpret_cast<void*>(1)); // this thread's own calls are not recorded
    const char* cursor = dump_at;
    while (*cursor) {
        std::uint32_t seconds = 0;
        char label[16];
        std::size_t length = 0;
        while (*cursor >= '0' && *cursor <= '9' && length < 9) {
            label[length++] = *cursor;
            seconds = seconds * 10 + static_cast<std::uint32_t>(*cursor++ - '0');
        }
        label[length] = 0;
        while (*cursor && (*cursor < '0' || *cursor > '9')) ++cursor;
        const ULONGLONG due = began_ms + ULONGLONG{seconds} * 1000;
        const ULONGLONG now = GetTickCount64();
        if (due > now) Sleep(static_cast<DWORD>(due - now));
        if (length) locked_dump(label);
    }
    return 0;
}

bool start() {
    if (!GetEnvironmentVariableA("EAWR_HEAPPROF_OUT", output_prefix, sizeof(output_prefix))) return false;
    if (!GetEnvironmentVariableA("EAWR_HEAPPROF_AT", dump_at, sizeof(dump_at))) lstrcpyA(dump_at, "240");
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    real_alloc = reinterpret_cast<AllocFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlAllocateHeap")));
    real_realloc = reinterpret_cast<ReallocFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlReAllocateHeap")));
    real_free = reinterpret_cast<FreeFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlFreeHeap")));
    // This module's import table is never patched, so these stay the system functions.
    real_virtual_alloc = reinterpret_cast<VirtualAllocFn>(reinterpret_cast<void*>(GetProcAddress(kernel, "VirtualAlloc")));
    real_virtual_free = reinterpret_cast<VirtualFreeFn>(reinterpret_cast<void*>(GetProcAddress(kernel, "VirtualFree")));
    if (!real_alloc || !real_realloc || !real_free || !real_virtual_alloc || !real_virtual_free) return false;
    began_ms = GetTickCount64();
    guard_slot = TlsAlloc();
    if (guard_slot == TLS_OUT_OF_INDEXES) return false;

    stack_slots = static_cast<std::uint32_t*>(commit_all(std::size_t{kStackSlots} * sizeof(std::uint32_t)));
    stack_arena = {static_cast<std::uint8_t*>(reserve(std::size_t{kStacks} * sizeof(Stack))), std::size_t{kStacks} * sizeof(Stack), 0};
    frame_commit = {static_cast<std::uint8_t*>(reserve(kFrameArena * sizeof(std::uintptr_t))), kFrameArena * sizeof(std::uintptr_t), 0};
    stacks = reinterpret_cast<Stack*>(stack_arena.base);
    frame_arena = reinterpret_cast<std::uintptr_t*>(frame_commit.base);
    if (!stack_slots || !stacks || !frame_arena) return false;
    for (Shard& shard : shards) {
        InitializeSRWLock(&shard.lock);
        shard.heads = static_cast<std::uint32_t*>(commit_all(std::size_t{kHeadsPerShard} * sizeof(std::uint32_t)));
        shard.nodes = {static_cast<std::uint8_t*>(reserve(std::size_t{kNodesPerShard} * sizeof(Node))),
            std::size_t{kNodesPerShard} * sizeof(Node), 0};
        if (!shard.heads || !shard.nodes.base) return false;
    }

    add_patch(L"ntdll.dll", "RtlAllocateHeap", reinterpret_cast<void*>(&hook_alloc));
    add_patch(L"ntdll.dll", "RtlReAllocateHeap", reinterpret_cast<void*>(&hook_realloc));
    add_patch(L"ntdll.dll", "RtlFreeHeap", reinterpret_cast<void*>(&hook_free));
    // The kernel32 names are forwarders or own stubs, depending on the function and the Windows build.
    for (const wchar_t* module : {L"kernel32.dll", L"kernelbase.dll"}) {
        add_patch(module, "HeapAlloc", reinterpret_cast<void*>(&hook_alloc));
        add_patch(module, "HeapReAlloc", reinterpret_cast<void*>(&hook_realloc));
        add_patch(module, "HeapFree", reinterpret_cast<void*>(&hook_free));
        add_patch(module, "VirtualAlloc", reinterpret_cast<void*>(&hook_virtual_alloc));
        add_patch(module, "VirtualFree", reinterpret_cast<void*>(&hook_virtual_free));
    }
    const auto notify = reinterpret_cast<RegisterNotification>(
        reinterpret_cast<void*>(GetProcAddress(ntdll, "LdrRegisterDllNotification")));
    PVOID cookie = nullptr;
    if (notify) notify(0, &on_dll, nullptr, &cookie);
    HMODULE modules[1024];
    DWORD needed = 0;
    if (EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed))
        for (DWORD index = 0; index < needed / sizeof(HMODULE) && index < 1024; ++index) patch_module(modules[index]);
    const HANDLE thread = CreateThread(nullptr, 0, &dump_thread, nullptr, 0, nullptr);
    if (thread) CloseHandle(thread);
    return true;
}

} // namespace

// Called by the viewer's load marks (memory_attribution.hpp) when this module is loaded.
extern "C" __declspec(dllexport) void eawr_heapprof_dump(const char* label) {
    if (!label || !enter()) return;
    locked_dump(label);
    leave();
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        self_module = instance;
        // The hooks stay for the life of the process, so the module must never unload.
        HMODULE pinned = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<const wchar_t*>(instance), &pinned);
        return start() ? TRUE : FALSE;
    }
    return TRUE;
}
