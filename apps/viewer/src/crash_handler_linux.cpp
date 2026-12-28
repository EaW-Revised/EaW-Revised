// The Linux side of crash_handler.hpp: crash-report.txt beside the log when a signal ends the game (#1843). There is no
// dump: the kernel's core file, if the player's system keeps one, serves that purpose.
#ifdef __linux__
#include "crash_handler.hpp"

#include <atomic>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <execinfo.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <unistd.h>

namespace eawr::presentation::godot_backend {
namespace {
constexpr int handled[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
constexpr std::size_t handled_count = sizeof(handled) / sizeof(handled[0]);
constexpr int max_frames = 64;
constexpr unsigned report_seconds = 10;

// Everything the handler uses is reserved here before it is installed: it must not allocate.
struct CrashState {
    char log[PATH_MAX]{}, report[PATH_MAX]{}, build[256]{}, home[PATH_MAX]{};
    char tail[16384]{}, text[32768]{}, maps[4096]{}, line[PATH_MAX + 256]{};
    alignas(16) char stack[128 * 1024]{};
    std::size_t home_size{};
    struct sigaction previous[handled_count]{};
    stack_t previous_stack{};
    void* frames[max_frames]{};
    std::atomic<int> crashing_thread{};
    bool installed{};
} state;

// Fixed-size byte writer: no formatting library, locale, heap, or Godot calls.
struct Text {
    char* data;
    std::size_t capacity;
    std::size_t size{};
    void byte(char value) noexcept { if (size < capacity) data[size++] = value; }
    void literal(const char* value) noexcept { for (; *value; ++value) byte(*value); }
    void hex(std::uint64_t value) noexcept {
        literal("0x");
        bool started = false;
        for (int shift = 60; shift >= 0; shift -= 4) {
            const auto digit = static_cast<unsigned>((value >> shift) & 15U);
            if (digit || started || !shift) { byte("0123456789abcdef"[digit]); started = true; }
        }
    }
};

void redacted(Text& out, const char* input, std::size_t count) noexcept {
    for (std::size_t at = 0; at < count;) {
        std::size_t same = 0;
        while (same < state.home_size && at + same < count && input[at + same] == state.home[same]) ++same;
        // A concurrent log write can leave the tail ending inside a home path: hold back that prefix too.
        const bool partial = same != 0 && at + same == count;
        if (state.home_size && (same == state.home_size || partial)) { out.literal("<home>"); at += same; }
        else { const char value = input[at++]; out.byte(value ? value : '?'); }
    }
}

void write_bytes(int file, const char* bytes, std::size_t count) noexcept {
    while (file >= 0 && count) {
        const ssize_t written = write(file, bytes, count);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) break;
        bytes += written; count -= static_cast<std::size_t>(written);
    }
}

void write_report(const Text& text) noexcept {
    const int file = open(state.report, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    write_bytes(file, text.data, text.size);
    if (file >= 0) { fsync(file); close(file); }
}

bool read_hex(const char*& at, std::uintptr_t& value) noexcept {
    const char* const begin = at;
    for (value = 0;; ++at) {
        unsigned digit{};
        if (*at >= '0' && *at <= '9') digit = static_cast<unsigned>(*at - '0');
        else if (*at >= 'a' && *at <= 'f') digit = static_cast<unsigned>(*at - 'a') + 10U;
        else return at != begin;
        value = value * 16U + digit;
    }
}

// "<address> <module>+<offset>", as in the Windows report. addr2line takes the offset for a library or a PIE program,
// and the address for a program linked at a fixed address, as the engine can be. The module comes from /proc/self/maps
// because dladdr takes the loader's lock, which the crashed thread may hold.
bool frame(Text& out, std::uintptr_t address) noexcept {
    out.hex(address); out.literal(" ");
    const int file = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    std::uintptr_t base = 0; // the first mapping of the file being read; its later mappings follow it directly
    char name[256]{};        // that file's name without its folder
    bool found = false, passed = false;
    std::size_t length = 0;
    for (ssize_t got = 0; file >= 0 && !found && !passed && (got = read(file, state.maps, sizeof(state.maps))) > 0;) {
        for (ssize_t index = 0; index < got && !found && !passed; ++index) {
            const char value = state.maps[index];
            if (value != '\n') { if (length < sizeof(state.line) - 1) state.line[length++] = value; continue; }
            state.line[length] = 0;
            length = 0;
            const char* at = state.line;
            std::uintptr_t begin{}, end{};
            if (!read_hex(at, begin) || *at++ != '-' || !read_hex(at, end)) continue;
            const char* path = std::strchr(at, '/');
            if (!path) { passed = address < end; continue; } // memory that belongs to no file
            path = std::strrchr(path, '/') + 1;
            if (std::strncmp(name, path, sizeof(name) - 1) != 0) {
                base = begin;
                std::size_t size = 0;
                for (; size < sizeof(name) - 1 && path[size]; ++size) name[size] = path[size];
                name[size] = 0;
            }
            found = address >= begin && address < end;
        }
    }
    if (file >= 0) close(file);
    if (found) { out.literal(name); out.literal("+"); out.hex(address - base); }
    else out.literal("<unknown module>");
    out.literal("\n");
    return found;
}

std::uintptr_t fault_instruction(const void* context) noexcept {
    const auto& machine = static_cast<const ucontext_t*>(context)->uc_mcontext;
#if defined(__x86_64__)
    return static_cast<std::uintptr_t>(machine.gregs[REG_RIP]);
#elif defined(__aarch64__)
    return static_cast<std::uintptr_t>(machine.pc);
#else
    static_cast<void>(machine);
    return 0;
#endif
}

// Where a call through a bad pointer would have returned to. The stack is read as a file: a bad address there is an error
// and not a second crash.
std::uintptr_t return_address(const void* context) noexcept {
    const auto& machine = static_cast<const ucontext_t*>(context)->uc_mcontext;
#if defined(__x86_64__)
    std::uintptr_t value = 0;
    const int memory = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
    if (memory < 0) return 0;
    if (pread(memory, &value, sizeof(value), static_cast<off_t>(machine.gregs[REG_RSP])) != sizeof(value)) value = 0;
    close(memory);
    return value;
#elif defined(__aarch64__)
    return static_cast<std::uintptr_t>(machine.regs[30]);
#else
    static_cast<void>(machine);
    return 0;
#endif
}

const char* signal_name(int signal) noexcept {
    switch (signal) {
    case SIGSEGV: return "SIGSEGV (memory it had no access to)";
    case SIGBUS: return "SIGBUS (memory it had no access to)";
    case SIGILL: return "SIGILL (invalid instruction)";
    case SIGFPE: return "SIGFPE (arithmetic error)";
    default: return "SIGABRT (failed check or uncaught exception)";
    }
}

void save_crash(int signal, const siginfo_t& info, const void* context) noexcept {
    const std::uintptr_t instruction = fault_instruction(context);
    Text out{state.text, sizeof(state.text)};
    out.literal("EAWR crash report\nBuild: "); out.literal(state.build);
    out.literal("\nSignal: "); out.hex(static_cast<std::uint64_t>(signal)); out.literal(" "); out.literal(signal_name(signal));
    out.literal("\nAddress: "); out.hex(instruction);
    // si_addr is only set by the kernel, for a fault.
    if (info.si_code > 0) { out.literal("\nFault address: "); out.hex(reinterpret_cast<std::uintptr_t>(info.si_addr)); }
    out.literal("\nFiles stay on this computer; share only if you choose.\nFrames (module+offset):\n");
    // Code outside every module cannot be unwound, so name its caller here.
    std::uintptr_t caller = 0;
    if (!frame(out, instruction) && (caller = return_address(context)) != 0) frame(out, caller);
    // Persist this much before unwinding: the walk can fail in a damaged process.
    write_report(out);
    const int count = backtrace(state.frames, max_frames);
    // The walk starts in this handler; the crashed code's callers follow the interrupted instruction.
    int first = 0;
    for (int index = 0; index < count; ++index)
        if (reinterpret_cast<std::uintptr_t>(state.frames[index]) == instruction) { first = index + 1; break; }
    for (int index = first; index < count; ++index) frame(out, reinterpret_cast<std::uintptr_t>(state.frames[index]));
    write_report(out);

    out.literal("\nLast log bytes (home redacted):\n");
    // Without a known home folder the tail could leak it.
    const int log = state.home_size ? open(state.log, O_RDONLY | O_CLOEXEC) : -1;
    if (log >= 0) {
        const off_t size = lseek(log, 0, SEEK_END);
        const off_t offset = size > static_cast<off_t>(sizeof(state.tail)) ? size - static_cast<off_t>(sizeof(state.tail)) : 0;
        const ssize_t got = pread(log, state.tail, sizeof(state.tail), offset);
        close(log);
        if (got > 0) {
            const auto end = static_cast<std::size_t>(got);
            std::size_t begin = 0;
            // Drop the partial first line: a truncated home prefix cannot leak.
            if (offset) while (begin < end && state.tail[begin++] != '\n') {}
            redacted(out, state.tail + begin, end - begin);
        }
    }
    write_report(out);

    Text notice{state.text, sizeof(state.text)};
    notice.literal("\nEAWR crash files (local only): ");
    if (state.home_size) redacted(notice, state.report, std::strlen(state.report));
    else notice.literal("crash-report.txt beside the active Godot log");
    notice.literal("\n");
    const int append = open(state.log, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
    write_bytes(append, notice.data, notice.size);
    if (append >= 0) close(append);
}

void restore_previous() noexcept {
    for (std::size_t index = 0; index < handled_count; ++index) sigaction(handled[index], &state.previous[index], nullptr);
}

void on_signal(int signal, siginfo_t* info, void* context) noexcept {
    const int saved_errno = errno;
    int expected = 0;
    if (!state.crashing_thread.compare_exchange_strong(expected, gettid())) {
        // Another thread is writing its report and then ends the process. The same thread: the report itself failed.
        if (expected == gettid()) _exit(128 + signal);
        for (;;) pause();
    }
    // A report that gets stuck must not turn the crash into a hang (#11449).
    struct sigaction expire{};
    expire.sa_handler = SIG_DFL;
    sigaction(SIGALRM, &expire, nullptr);
    sigset_t alarm_only;
    sigemptyset(&alarm_only);
    sigaddset(&alarm_only, SIGALRM);
    pthread_sigmask(SIG_UNBLOCK, &alarm_only, nullptr);
    alarm(report_seconds);
    save_crash(signal, *info, context);
    alarm(0);
    // The engine's own handler, or the default action with its core file, still gets the crash: a fault happens again when
    // this returns, a sent signal is sent again.
    restore_previous();
    if (info->si_code <= 0) raise(signal);
    errno = saved_errno;
}
} // namespace

bool install_crash_handler(const NativePathChar* log_path, const char* build_id) noexcept {
    if (state.installed) return true;
    if (!log_path || !build_id) return false;
    constexpr char name[] = "crash-report.txt";
    // An absolute path: the working directory can change before a crash.
    Text log{state.log, sizeof(state.log) - sizeof(name)};
    if (*log_path != '/') {
        if (!getcwd(state.report, sizeof(state.report))) return false;
        log.literal(state.report); log.byte('/');
    }
    log.literal(log_path);
    if (log.size == log.capacity) return false;
    log.data[log.size] = 0;
    std::memcpy(state.report, state.log, log.size + 1);
    char* const file = std::strrchr(state.report, '/') + 1;
    *file = 0;
    // The log directory normally exists already; also support the crash test before Godot writes its first line.
    mkdir(state.report, 0700);
    struct stat directory{};
    if (stat(state.report, &directory) != 0 || !S_ISDIR(directory.st_mode)) return false;
    std::memcpy(file, name, sizeof(name));

    std::size_t count = 0;
    for (; build_id[count] && count < sizeof(state.build) - 1; ++count) {
        const char value = build_id[count];
        state.build[count] = ((value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z')
            || (value >= '0' && value <= '9') || value == '.' || value == '+' || value == '-' || value == '_') ? value : '_';
    }
    state.build[count] = 0;
    state.home_size = 0;
    if (const char* home = std::getenv("HOME"); home && *home == '/') {
        std::size_t size = std::strlen(home);
        while (size > 1 && home[size - 1] == '/') --size;
        if (size > 1 && size < sizeof(state.home)) { std::memcpy(state.home, home, size); state.home_size = size; }
    }
    state.crashing_thread = 0;
    // The first call loads the unwinder, which allocates: do it now.
    static_cast<void>(backtrace(state.frames, max_frames));
    // A stack overflow leaves no room for the handler. The alternate stack is per thread, so this covers the main thread.
    stack_t stack{};
    stack.ss_sp = state.stack;
    stack.ss_size = sizeof(state.stack);
    sigaltstack(&stack, &state.previous_stack);
    struct sigaction action{};
    action.sa_sigaction = on_signal;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    for (std::size_t index = 0; index < handled_count; ++index) {
        if (sigaction(handled[index], &action, &state.previous[index]) != 0) {
            while (index-- > 0) sigaction(handled[index], &state.previous[index], nullptr);
            sigaltstack(&state.previous_stack, nullptr);
            return false;
        }
    }
    state.installed = true;
    return true;
}

void uninstall_crash_handler() noexcept {
    if (!state.installed) return;
    restore_previous();
    sigaltstack(&state.previous_stack, nullptr);
    state.installed = false;
}

void deliberate_test_crash() noexcept { raise(SIGSEGV); }
void end_process_now(const int exit_code) noexcept { std::_Exit(exit_code); }
void end_hung_exit(const int exit_code, const char*) noexcept { std::_Exit(exit_code); }
} // namespace eawr::presentation::godot_backend
#endif
