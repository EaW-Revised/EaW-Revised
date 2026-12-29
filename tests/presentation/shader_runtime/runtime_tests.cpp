#include "eawr/presentation/shader_runtime.hpp"
#include "eawr/core/sha256.hpp"
#include <array>
#include <chrono>
#include <bit>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <thread>
#include <vector>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#endif

namespace eawr::presentation::shader_runtime {
struct RuntimeTestAccess {
    using Step = Runtime::Step;
    static Status open(Runtime& runtime, const std::filesystem::path& directory, std::span<const RuntimeFile> identity,
                       void (*at_step)(void*, Step), void* context) {
        return runtime.open_checked(directory, identity, at_step, context);
    }
};
}

using namespace eawr::presentation::shader_runtime;
namespace {
void require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
#ifdef _WIN32
// Players send their logs: no folder's name may be in a reason, because it can be the name of an account. The test's own names are
// looked for: no reason uses these words, and those of the PC it runs on could be any word.
void require_no_path(const std::string& reason, const std::filesystem::path& place) {
    require(!reason.empty(), "a refusal has a reason");
    for (const auto& name : {place.filename().string(), std::string("chain"), std::string("active"), std::string("outer"), std::string("inner"), std::string("twin")})
        require(reason.find(name) == std::string::npos, ("a folder's name is in the reason: " + reason).c_str());
    require(reason.find('\\') == std::string::npos, "no Windows path is in the reason");
}
// A drive letter for a folder, for this session only.
struct SubstitutedDrive {
    std::wstring name;
    std::wstring target;
    explicit SubstitutedDrive(const std::filesystem::path& folder) : target(folder.wstring()) {
        for (wchar_t letter = L'Z'; letter >= L'G'; --letter) {
            const std::wstring next{letter, L':'};
            wchar_t used[4]{};
            if (QueryDosDeviceW(next.c_str(), used, 4U) || GetLastError() != ERROR_FILE_NOT_FOUND) continue;
            if (DefineDosDeviceW(DDD_NO_BROADCAST_SYSTEM, next.c_str(), target.c_str())) { name = next; return; }
        }
    }
    ~SubstitutedDrive() {
        if (!name.empty()) DefineDosDeviceW(DDD_NO_BROADCAST_SYSTEM | DDD_REMOVE_DEFINITION | DDD_EXACT_MATCH_ON_REMOVE, name.c_str(), target.c_str());
    }
    SubstitutedDrive(const SubstitutedDrive&) = delete;
    SubstitutedDrive& operator=(const SubstitutedDrive&) = delete;
};
// An administrator's remote session can open any folder for a backup. A player's game cannot, so the test gives that up.
bool without_backup_rights() {
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return false;
    bool done = true;
    for (const auto* name : {L"SeBackupPrivilege", L"SeRestorePrivilege"}) {
        TOKEN_PRIVILEGES off{1U, {{{}, 0U}}};
        done = LookupPrivilegeValueW(nullptr, name, &off.Privileges[0].Luid) && AdjustTokenPrivileges(token, FALSE, &off, 0U, nullptr, nullptr) && done;
    }
    CloseHandle(token);
    return done;
}
// Leaves everyone only the rights to rename and delete one folder, not to open it for reading, and gives the others back at the
// end. What is in the folder keeps its rights. A link itself is meant, not its target.
struct NoRights {
    std::filesystem::path path;
    std::vector<std::byte> before;
    bool set{};
    explicit NoRights(std::filesystem::path folder) : path(std::move(folder)), before(65536U) {
        DWORD size{}, sid_size = SECURITY_MAX_SID_SIZE;
        std::array<std::byte, SECURITY_MAX_SID_SIZE> everyone{};
        alignas(ACL) std::array<std::byte, 256U> list{};
        auto* const acl = reinterpret_cast<ACL*>(list.data());
        SECURITY_DESCRIPTOR few{};
        const auto handle = open();
        set = handle != INVALID_HANDLE_VALUE
            && GetKernelObjectSecurity(handle, DACL_SECURITY_INFORMATION, before.data(), static_cast<DWORD>(before.size()), &size)
            && CreateWellKnownSid(WinWorldSid, nullptr, everyone.data(), &sid_size)
            && InitializeAcl(acl, static_cast<DWORD>(list.size()), ACL_REVISION)
            && AddAccessAllowedAce(acl, ACL_REVISION, DELETE | SYNCHRONIZE, everyone.data())
            && InitializeSecurityDescriptor(&few, SECURITY_DESCRIPTOR_REVISION) && SetSecurityDescriptorDacl(&few, TRUE, acl, FALSE)
            && SetSecurityDescriptorControl(&few, SE_DACL_PROTECTED, SE_DACL_PROTECTED)
            && SetKernelObjectSecurity(handle, DACL_SECURITY_INFORMATION, &few);
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); // an open folder would keep the ones above it in place
    }
    ~NoRights() {
        if (!set) return;
        const auto handle = open(); // the owner may always change the rights
        if (handle == INVALID_HANDLE_VALUE) return;
        SetKernelObjectSecurity(handle, DACL_SECURITY_INFORMATION, before.data());
        CloseHandle(handle);
    }
    NoRights(const NoRights&) = delete;
    NoRights& operator=(const NoRights&) = delete;
private:
    [[nodiscard]] HANDLE open() const {
        return CreateFileW(path.c_str(), READ_CONTROL | WRITE_DAC, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    }
};
// A reparse point that is no link: its tag only says who looks after a folder, as the cloud tags of OneDrive do. An ordinary account
// may set one of its own. A folder with content takes only a tag with the directory bit, and Windows then opens what is below it.
struct Marked {
    static constexpr std::uint32_t folder_tag = 0x1000EA17U, file_tag = 0x0000EA17U;
    std::filesystem::path path;
    std::uint32_t tag;
    bool set{};
    Marked(std::filesystem::path place, const std::uint32_t value) : path(std::move(place)), tag(value) { set = send(FSCTL_SET_REPARSE_POINT, 4U); }
    ~Marked() { if (set) static_cast<void>(send(FSCTL_DELETE_REPARSE_POINT, 0U)); }
    Marked(const Marked&) = delete;
    Marked& operator=(const Marked&) = delete;
private:
    [[nodiscard]] bool send(const DWORD code, const std::uint16_t size) const {
        struct Buffer { std::uint32_t tag; std::uint16_t length, reserved; GUID owner; std::uint32_t data; };
        static_assert(sizeof(Buffer) == 28U);
        Buffer buffer{tag, size, 0U, {0x6f1c2a0eU, 0x3d0bU, 0x4a53U, {0x9fU, 0x0eU, 0x2fU, 0x4bU, 0x7aU, 0x1dU, 0x5cU, 0x11U}}, 0U};
        const auto handle = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return false;
        DWORD returned{};
        const auto done = DeviceIoControl(handle, code, &buffer, 24U + size, nullptr, 0U, &returned, nullptr);
        CloseHandle(handle);
        return done != FALSE;
    }
};
// Right after a library was loaded and released, Windows can refuse to rename the folder around it for some milliseconds, although no
// program has it open. A step of the test's own that has to work then gets a few seconds. What the loader refuses or keeps in place
// is asked once only.
template <typename Step> bool soon(const Step& step) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
        if (step()) return true;
        const auto error = GetLastError();
        const bool in_use = error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION || error == ERROR_USER_MAPPED_FILE;
        if (!in_use || std::chrono::steady_clock::now() >= until) {
            std::cerr << "a step of the test failed with Windows error " << error << '\n';
            return false;
        }
        Sleep(50U);
    }
}
bool move_soon(const std::filesystem::path& from, const std::filesystem::path& to) {
    return soon([&] { return MoveFileExW(from.c_str(), to.c_str(), 0) != FALSE; });
}
bool replace_soon(const std::filesystem::path& from, const std::filesystem::path& to) {
    return soon([&] { return CopyFileW(from.c_str(), to.c_str(), FALSE) != FALSE; });
}
bool damage_soon(const std::filesystem::path& file) {
    return soon([&] {
        const auto handle = CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return false;
        DWORD written{};
        const bool done = WriteFile(handle, "x", 1U, &written, nullptr) && written == 1U;
        CloseHandle(handle);
        return done;
    });
}
// The control for "cannot be renamed": without open files below it the same rename works.
bool can_be_renamed(const std::filesystem::path& folder, const std::filesystem::path& other) {
    return move_soon(folder, other) && move_soon(other, folder);
}
// Asked once: a library the loader kept would stay, however long the test waits.
bool nothing_loaded() {
    return !GetModuleHandleW(L"libvkd3d-shader-1.dll") && !GetModuleHandleW(L"libspirv-cross-c-shared.dll");
}
bool make_junction(const std::filesystem::path& link, const std::filesystem::path& target) {
    if (!CreateDirectoryW(link.c_str(), nullptr)) return false;
    const auto handle = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    const auto substitute = L"\\??\\" + std::filesystem::absolute(target).wstring();
    const auto print = std::filesystem::absolute(target).wstring();
    struct Header {
        std::uint32_t tag;
        std::uint16_t length, reserved, substitute_offset, substitute_length, print_offset, print_length;
    };
    static_assert(sizeof(Header) == 16);
    const auto path_bytes = (substitute.size() + print.size() + 2) * sizeof(wchar_t);
    if (path_bytes > 16000) { CloseHandle(handle); return false; }
    const Header header{IO_REPARSE_TAG_MOUNT_POINT, static_cast<std::uint16_t>(path_bytes + 8), 0, 0,
        static_cast<std::uint16_t>(substitute.size() * sizeof(wchar_t)),
        static_cast<std::uint16_t>((substitute.size() + 1) * sizeof(wchar_t)),
        static_cast<std::uint16_t>(print.size() * sizeof(wchar_t))};
    std::vector<std::byte> buffer(sizeof(header) + path_bytes);
    std::memcpy(buffer.data(), &header, sizeof(header));
    std::memcpy(buffer.data() + sizeof(header), substitute.data(), substitute.size() * sizeof(wchar_t));
    std::memcpy(buffer.data() + sizeof(header) + header.print_offset, print.data(), print.size() * sizeof(wchar_t));
    DWORD returned{};
    const auto result = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, buffer.data(), static_cast<DWORD>(buffer.size()),
                                       nullptr, 0, &returned, nullptr);
    CloseHandle(handle);
    return result != FALSE;
}
#endif
}
int main(int argc, char** argv) {
    try {
        Runtime runtime;
        require(runtime.status() == Status::disabled, "construction must not activate translation");
        require(runtime.verified_lock_sha256().empty(), "disabled runtime has no pin attestation");
        require(!runtime.public_export(Backend::vkd3d, "vkd3d_shader_compile"), "disabled export");
        std::filesystem::path real_package;
        if (argc == 3 && std::string_view(argv[1]) == "--package") real_package = argv[2];
#ifdef _WIN32
        if (argc == 2 && std::string_view(argv[1]) == "--package-env") {
            std::wstring value(32768, L'\0');
            const auto length = GetEnvironmentVariableW(L"EAWR_SHADER_RUNTIME_TEST_PACKAGE", value.data(), static_cast<DWORD>(value.size()));
            if (!length) { std::cout << "optional offline shader package absent\n"; return 77; }
            require(length < value.size(), "offline package environment path too long");
            value.resize(length);
            real_package = value;
        }
#endif
        if (!real_package.empty()) {
            const auto loaded = runtime.open(real_package);
            require(loaded == Status::ready, runtime.diagnostic().c_str());
            require(runtime.verified_lock_sha256() == "913a7c12268954cd4aa184d7b1c55fab3719cc6512764c0bd890532f352573f3", "complete reviewed package attested");
            Runtime second;
            require(second.open(real_package) == Status::ready, "second package owner");
#ifdef _WIN32
            const auto directory = CreateFileW(real_package.c_str(), GENERIC_WRITE | DELETE,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            require(directory != INVALID_HANDLE_VALUE, "ancestor write/delete guards released immediately after load");
            CloseHandle(directory);
#endif
            runtime.close();
            using Version = const char* (*)(unsigned int*, unsigned int*);
            const auto version = std::bit_cast<Version>(second.public_export(Backend::vkd3d, "vkd3d_shader_get_version"));
            unsigned int major{}, minor{};
            require(version && version(&major, &minor) && major == 2 && minor == 1, "module lifetime across owners");
            require(!second.public_export(Backend::vkd3d, "private_symbol"), "only public C exports");
            std::cout << "real package load and independent module lifetimes passed\n";
            return 0;
        }
        const auto root = std::filesystem::temp_directory_path() / ("eawr-shader-runtime-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(root);
        struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); } } cleanup{root};
        require(runtime.open(root / "absent") == Status::missing_package, "missing optional package");
        require(runtime.open(root) != Status::ready, "empty optional package");
#ifdef _WIN32
        {
            const auto inert = root / "inert";
            std::filesystem::create_directory(inert);
            const std::vector<std::uint8_t> bytes{'n', 'o', 't', '-', 'a', '-', 'P', 'E'};
            const auto hash = eawr::core::sha256_hex(bytes);
            for (const auto* name : {"libvkd3d-shader-1.dll", "libspirv-cross-c-shared.dll"}) {
                std::ofstream file(inert / name, std::ios::binary);
                file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            }
            const std::array<RuntimeFile, 2> identity{{{"libvkd3d-shader-1.dll", hash, bytes.size()}, {"libspirv-cross-c-shared.dll", hash, bytes.size()}}};
            require(runtime.verify(inert, identity) == Status::verified, "the files are checked without loading them");
            require(!runtime.public_export(Backend::vkd3d, "vkd3d_shader_compile") && runtime.verified_lock_sha256().empty(),
                    "a verified replacement has no functions and no pin attestation");
            require(MoveFileExW((inert / "libvkd3d-shader-1.dll").c_str(), (inert / "moved.dll").c_str(), 0) != FALSE
                    && runtime.verify(inert, identity) == Status::integrity_failure
                    && MoveFileExW((inert / "moved.dll").c_str(), (inert / "libvkd3d-shader-1.dll").c_str(), 0) != FALSE,
                    "no file stays locked after the check, and a missing one is refused");
            require(runtime.open(inert, identity) == Status::load_failure, "native load failure differs from missing export");
            require(runtime.verified_lock_sha256().empty(), "refused runtime has no pin attestation");
            const auto hold = [&] {
                const auto handle = CreateFileW(inert.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
                require(handle != INVALID_HANDLE_VALUE, "hold the package directory open for writing");
                return handle;
            };
            const auto held = hold();
            const auto busy = runtime.open(inert, identity);
            CloseHandle(held);
            require(busy == Status::integrity_failure, "a held package directory is refused");
            require(runtime.diagnostic().find("another program is using the translator package's folder") != std::string::npos
                    && runtime.diagnostic().ends_with("Windows error 32"), "a busy directory names its Windows error");
            const auto brief = hold();
            std::thread release([brief] { Sleep(20); CloseHandle(brief); });
            const auto second = runtime.open(inert, identity);
            release.join();
            require(second == Status::load_failure, "a directory that is busy for a moment is tried once more");
        }
        if (argc == 4) {
            const std::filesystem::path fake(argv[1]);
            std::ifstream input(fake, std::ios::binary);
            const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(input), {}};
            const auto hash = eawr::core::sha256_hex(bytes);
            std::filesystem::copy_file(fake, root / "libvkd3d-shader-1.dll");
            std::filesystem::copy_file(fake, root / "libspirv-cross-c-shared.dll");
            const std::array<RuntimeFile, 2> identity{{
                {"libvkd3d-shader-1.dll", hash, bytes.size()}, {"libspirv-cross-c-shared.dll", hash, bytes.size()}}};
            std::filesystem::create_directories(root / "nested");
            std::filesystem::copy_file(fake, root / "nested" / "member.bin");
            const std::array<RuntimeFile, 3> nested_identity{{identity[0], identity[1], {"nested/member.bin", hash, bytes.size()}}};
            const auto nested_status = runtime.open(root, nested_identity);
            require(nested_status == Status::abi_mismatch, runtime.diagnostic().c_str());
            require(damage_soon(root / "nested" / "member.bin"), "damage the nested member");
            require(runtime.open(root, nested_identity) == Status::integrity_failure, "replaced nested member refused");
            const auto mismatch_status = runtime.open(root, identity);
            require(mismatch_status == Status::abi_mismatch, runtime.diagnostic().c_str());
            require(!runtime.public_export(Backend::vkd3d, "vkd3d_shader_compile"), "refusal releases libraries");
            require(nothing_loaded(), "a refusal after the load unloads both libraries");
            for (int index = 2; index <= 3; ++index) {
                require(replace_soon(argv[index], root / "libvkd3d-shader-1.dll"), "put another library in its place");
                std::ifstream other(argv[index], std::ios::binary);
                const std::vector<std::uint8_t> other_bytes{std::istreambuf_iterator<char>(other), {}};
                const auto other_hash = eawr::core::sha256_hex(other_bytes);
                const std::array<RuntimeFile, 2> changed{{
                    {"libvkd3d-shader-1.dll", other_hash, other_bytes.size()},
                    {"libspirv-cross-c-shared.dll", hash, bytes.size()}}};
                require(runtime.open(root, changed) == (index == 2 ? Status::abi_mismatch : Status::missing_export),
                        "vkd3d mismatch/missing public export refused");
                require(nothing_loaded(), "a mismatch and a missing export unload both libraries too");
            }
            require(replace_soon(fake, root / "libvkd3d-shader-1.dll") && damage_soon(root / "libspirv-cross-c-shared.dll"),
                    "put the first library back and damage the second");
            require(runtime.open(root, identity) == Status::integrity_failure, "replaced DLL refused before load");
            require(soon([&] { return DeleteFileW((root / "libvkd3d-shader-1.dll").c_str()) != FALSE; }), "delete a library");
            require(runtime.open(root, identity) == Status::integrity_failure, "missing dependency refused");
            const std::array<RuntimeFile, 1> traversal{{{"../outside.dll", hash, 0}}};
            require(runtime.open(root, traversal) == Status::integrity_failure, "unsafe identity refused");
            const auto chain = root / "chain";
            const auto active = chain / "active";
            const auto bad = root / "bad";
            std::filesystem::create_directories(active);
            std::filesystem::create_directories(bad / "active");
            std::filesystem::copy_file(fake, active / "libvkd3d-shader-1.dll");
            std::filesystem::copy_file(fake, active / "libspirv-cross-c-shared.dll");
            { std::ofstream inert(bad / "active" / "libvkd3d-shader-1.dll"); inert << "inert replacement, never executable"; }
            require(make_junction(root / "junction", chain), "create safe ancestor junction fixture");
            require(runtime.open(root / "junction" / "active", identity) == Status::integrity_failure,
                    "pre-existing ancestor junction refused before loading");
            require(runtime.diagnostic().find("the game's folder is a link (junction/symlink)") == 0U, "clear linked-package fallback diagnostic");
            require_no_path(runtime.diagnostic(), root);
            // On some PCs Windows itself follows no link that an ordinary account made. The loader then refuses earlier, with Windows' error.
            const auto through_link = CreateFileW((root / "junction" / "active").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            const bool links_blocked = through_link == INVALID_HANDLE_VALUE && GetLastError() == ERROR_UNTRUSTED_MOUNT_POINT;
            if (through_link != INVALID_HANDLE_VALUE) CloseHandle(through_link);
            require(links_blocked || through_link != INVALID_HANDLE_VALUE, "the junction leads to the folder, or Windows blocks it");
            if (links_blocked) std::cout << "Windows follows no link of this account here\n";
            const auto blocked_reason = "Windows error " + std::to_string(ERROR_UNTRUSTED_MOUNT_POINT);
            std::filesystem::create_directories(chain / "game" / "active");
            require(runtime.open(root / "junction" / "game" / "active", identity) == Status::integrity_failure
                && runtime.diagnostic().find("the folder 1 level above the game's folder is a link") == 0U, "a folder is named by its place");
            require_no_path(runtime.diagnostic(), root);
            require(RemoveDirectoryW((root / "junction").c_str()) != FALSE, "remove own junction fixture");
            struct Swap { std::filesystem::path chain, renamed, replacement; bool attempted{}, moved{}, junction{}, writable{}; };
            Swap swap{chain, root / "chain-old", bad};
            using Step = RuntimeTestAccess::Step;
            const auto swap_chain = +[](void* context, const Step step) {
                if (step != Step::checked) return;
                auto& state = *static_cast<Swap*>(context);
                state.attempted = true;
                const auto writer = CreateFileW(state.chain.c_str(), GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
                state.writable = writer != INVALID_HANDLE_VALUE;
                if (state.writable) CloseHandle(writer);
                state.moved = MoveFileExW(state.chain.c_str(), state.renamed.c_str(), 0) != FALSE;
                if (state.moved) state.junction = make_junction(state.chain, state.replacement);
            };
            const auto result = RuntimeTestAccess::open(runtime, active, identity, swap_chain, &swap);
            require(swap.attempted && !swap.moved && !swap.junction && !swap.writable,
                    "ancestor cannot be renamed or opened for reparse writes at hash/load barrier");
            require(result == Status::abi_mismatch, "verified fake reached ABI check after blocked junction swap");
            require(nothing_loaded(), "both libraries are unloaded after the refusal");
            require(can_be_renamed(chain, swap.renamed), "the same rename works when nothing is open");
            {
                // Folders that a cloud program looks after are no links, above the package as well as its own.
                const Marked above(chain, Marked::folder_tag);
                require(above.set && (GetFileAttributesW(chain.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT), "the fixture folder has a reparse point");
                Swap tagged{chain, root / "chain-old", bad};
                const auto opened = RuntimeTestAccess::open(runtime, active, identity, swap_chain, &tagged);
                require(opened == Status::abi_mismatch, runtime.diagnostic().c_str());
                require(tagged.attempted && !tagged.moved && !tagged.junction && !tagged.writable, "such a folder is held in place like any other");
                {
                    const Marked own(active, Marked::folder_tag);
                    const auto both = runtime.verify(active, identity);
                    require(own.set && both == Status::verified, runtime.diagnostic().c_str());
                    require(RuntimeTestAccess::open(runtime, active, identity, nullptr, nullptr) == Status::abi_mismatch, "the libraries load from it");
                }
                const auto busy = CreateFileW(chain.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
                const auto in_use = runtime.verify(active, identity);
                if (busy != INVALID_HANDLE_VALUE) CloseHandle(busy);
                require(busy != INVALID_HANDLE_VALUE && in_use == Status::verified, "a cloud program at work in the folder does not stop the package");
                // A marked file of the package is refused before it is read, whatever its tag and although its content is right.
                const Marked file(active / "libvkd3d-shader-1.dll", Marked::file_tag);
                require(file.set && runtime.verify(active, identity) == Status::integrity_failure
                    && runtime.diagnostic().find("shader package file is a link or belongs to a cloud folder") == 0U
                    && runtime.diagnostic().find("it helps to move it") != std::string::npos, "a marked file is refused, with what helps");
                require_no_path(runtime.diagnostic(), root);
            }
            require(runtime.verify(active, identity) == Status::verified, "the marks are gone again");
            require(can_be_renamed(chain, swap.renamed), "nothing holds the folder before the next refusal is tried");
            {
                // A folder above the package that this account may pass but not open: a lab folder, or one of another account.
                require(without_backup_rights(), "the test runs with a player's rights");
                NoRights closed(chain);
                require(closed.set && CreateFileW(chain.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_FLAG_BACKUP_SEMANTICS, nullptr) == INVALID_HANDLE_VALUE, "the fixture folder cannot be opened");
                require(runtime.verify(active, identity) == Status::verified, runtime.diagnostic().c_str());
                Swap denied{chain, root / "chain-old", bad};
                require(RuntimeTestAccess::open(runtime, active, identity, swap_chain, &denied) == Status::abi_mismatch,
                        "a package below a closed folder reaches the ABI check");
                require(denied.attempted && !denied.moved && !denied.junction, "the closed folder cannot be swapped while the files are open");
                require(can_be_renamed(chain, denied.renamed), "the closed folder can be renamed when nothing is open");
            }
            {
                const auto busy = CreateFileW(chain.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
                require(busy != INVALID_HANDLE_VALUE, "another program holds the folder above the package");
                const auto above = runtime.verify(active, identity);
                Swap held{chain, root / "chain-old", bad};
                const auto opened = RuntimeTestAccess::open(runtime, active, identity, swap_chain, &held);
                const auto free_again = can_be_renamed(chain, held.renamed);
                // Exchanged between the first look and the opening, and put back before the second look. The other place has the very
                // same files, so only the final path tells. While the folder around it is held, Windows exchanges nothing in it, so
                // another program has that one open too.
                const auto twin = root / "twin";
                std::filesystem::create_directories(twin / "active");
                for (const auto* name : {"libvkd3d-shader-1.dll", "libspirv-cross-c-shared.dll"}) std::filesystem::copy_file(fake, twin / "active" / name);
                struct Between { std::filesystem::path chain, renamed, twin; bool put_back, held; bool away{}, back{}, checked{}; };
                const auto exchange = +[](void* context, const Step step) {
                    auto& state = *static_cast<Between*>(context);
                    if (step == Step::folders_seen)
                        state.away = (state.held ? MoveFileExW(state.chain.c_str(), state.renamed.c_str(), 0) != FALSE
                                                 : move_soon(state.chain, state.renamed)) && make_junction(state.chain, state.twin);
                    if (step == Step::files_open && state.put_back)
                        state.back = RemoveDirectoryW(state.chain.c_str()) && move_soon(state.renamed, state.chain);
                    if (step == Step::checked) state.checked = true;
                };
                {
                    Between guarded{chain, root / "chain-old", twin, true, true};
                    require(RuntimeTestAccess::open(runtime, active, identity, exchange, &guarded) == Status::abi_mismatch && !guarded.away,
                            "a held folder keeps the busy one in it in place");
                }
                const auto around = CreateFileW(root.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
                require(around != INVALID_HANDLE_VALUE, "another program holds the folder around it");
                for (const bool put_back : {true, false}) {
                    Between between{chain, root / "chain-old", twin, put_back, false};
                    const auto exchanged = RuntimeTestAccess::open(runtime, active, identity, exchange, &between);
                    const auto reason = runtime.diagnostic();
                    if (between.away && !between.back) static_cast<void>(RemoveDirectoryW(chain.c_str()) && move_soon(between.renamed, chain));
                    require(between.away && between.back == (put_back && !links_blocked), "the folder is exchanged before the package is opened, and put back");
                    require(exchanged == Status::integrity_failure && !between.checked
                                && reason.find(links_blocked ? blocked_reason : "junction/symlink") != std::string::npos,
                            "a folder exchanged in between is refused before anything is loaded");
                    require_no_path(reason, root);
                }
                CloseHandle(around);
                CloseHandle(busy);
                require(free_again, "the busy folder can be renamed when nothing below it is open");
                require(runtime.verify(active, identity) == Status::verified, "the fixture is in place again");
                require(above == Status::verified && opened == Status::abi_mismatch, "a busy folder above the package does not stop it");
                require(held.attempted && !held.moved && !held.junction, "the busy folder cannot be swapped while the files are open");
            }
            {
                const auto busy = CreateFileW(active.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
                require(busy != INVALID_HANDLE_VALUE, "another program holds the package's own folder");
                const auto own = runtime.verify(active, identity);
                CloseHandle(busy);
                require(own == Status::integrity_failure && runtime.diagnostic().find("another program is using") != std::string::npos
                    && runtime.diagnostic().find("the translator package's folder") != std::string::npos, "the package's own folder stays strict and is named");
                require_no_path(runtime.diagnostic(), root);
            }
            {
                NoRights closed(active);
                require(closed.set && runtime.verify(active, identity) == Status::integrity_failure
                    && runtime.diagnostic().find("Windows does not let the game open the translator package's folder") != std::string::npos,
                    "the package's own folder without rights is refused");
                require_no_path(runtime.diagnostic(), root);
            }
            require(make_junction(root / "junction", chain), "create the junction again");
            {
                NoRights closed(root / "junction");
                require(closed.set && runtime.verify(root / "junction" / "active", identity) == Status::integrity_failure
                    && runtime.diagnostic().find("junction/symlink") != std::string::npos, "a link that cannot be opened is seen and refused");
                require_no_path(runtime.diagnostic(), root);
            }
            require(RemoveDirectoryW((root / "junction").c_str()) != FALSE, "remove the junction again");
            // Two closed folders, one in the other: the inner one does not even show what it is, only the final path tells.
            const auto outer = std::filesystem::canonical(root) / "outer folder with a long name";
            const auto inner = outer / "inner";
            std::filesystem::create_directories(inner / "active");
            for (const auto* name : {"libvkd3d-shader-1.dll", "libspirv-cross-c-shared.dll"}) std::filesystem::copy_file(fake, inner / "active" / name);
            require(make_junction(outer / "link", chain), "create a junction in the closed folder");
            std::wstring short_name(32768, L'\0');
            short_name.resize(GetShortPathNameW(outer.c_str(), short_name.data(), static_cast<DWORD>(short_name.size())));
            const std::filesystem::path short_outer(short_name);
            {
                NoRights inner_closed(inner), link_closed(outer / "link"), outer_closed(outer);
                require(inner_closed.set && link_closed.set && outer_closed.set
                    && GetFileAttributesW(inner.c_str()) == INVALID_FILE_ATTRIBUTES, "the inner folder hides what it is");
                const auto straight = runtime.verify(inner / "active", identity);
                require(straight == Status::verified, runtime.diagnostic().c_str());
                Swap concealed{outer, root / "outer-old", bad};
                require(RuntimeTestAccess::open(runtime, inner / "active", identity, swap_chain, &concealed) == Status::abi_mismatch
                    && concealed.attempted && !concealed.moved, "the package below them opens, and they cannot be swapped");
                require(can_be_renamed(outer, concealed.renamed), "the hidden folders can be renamed when nothing is open");
                require(runtime.verify(outer / "link" / "active", identity) == Status::integrity_failure
                    && runtime.diagnostic().find(links_blocked ? blocked_reason : "the game cannot tell whether a folder above it is a link") != std::string::npos,
                    "a hidden link is refused by the final path");
                require_no_path(runtime.diagnostic(), root);
                // The same folder by its short name, and through a drive made with `subst`: the system's own path is spelled otherwise.
                if (!short_outer.empty() && short_outer != outer) {
                    const auto by_short_name = runtime.verify(short_outer / "inner" / "active", identity);
                    require(by_short_name == Status::verified, runtime.diagnostic().c_str());
                } else std::cout << "this volume makes no short names\n";
                SubstitutedDrive drive(outer.parent_path());
                require(!drive.name.empty(), "a free drive letter for the test");
                const auto by_drive = runtime.verify(std::filesystem::path(drive.name + L"\\") / outer.filename() / "inner" / "active", identity);
                require(by_drive == Status::verified, runtime.diagnostic().c_str());
                require(runtime.verify(std::filesystem::path(drive.name + L"\\") / outer.filename() / "link" / "active", identity) == Status::integrity_failure,
                        "a hidden link is refused through such a drive too");
                require_no_path(runtime.diagnostic(), root);
            }
            require(RemoveDirectoryW((outer / "link").c_str()) != FALSE, "remove the hidden junction");
            const auto foreign = LoadLibraryExW((active / "libvkd3d-shader-1.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            require(foreign != nullptr, "load independent invented module owner");
            const auto refused = runtime.open(active, identity);
            FreeLibrary(foreign);
            require(refused == Status::abi_mismatch && runtime.diagnostic().find("outside verified package ownership") != std::string::npos,
                    "untracked existing image cannot be trusted by pathname equality");
        }
#endif
        static_cast<void>(argc);
        static_cast<void>(argv);
        runtime.close();
        require(runtime.status() == Status::disabled, "close disables route");
        std::cout << "optional package, ownership and refusal controls passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
