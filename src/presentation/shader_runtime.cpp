#include "eawr/presentation/shader_runtime.hpp"
#include "eawr/core/sha256.hpp"
#include "../../third_party/shader_runtime/identities.hpp"
#include <algorithm>
#include <bit>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <vector>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace eawr::presentation::shader_runtime {
#ifdef _WIN32
namespace {
struct ModuleTrust {
    std::mutex mutex;
    std::map<HMODULE, std::pair<std::string, std::size_t>> modules;
};
ModuleTrust& module_trust() {
    // Keep the tiny registry alive through static Runtime destruction. Entries
    // disappear with their module references; no function pointer is retained.
    static auto* trust = new ModuleTrust;
    return *trust;
}
}
#endif
struct Runtime::Impl {
    Status status{Status::disabled};
    std::string diagnostic;
    bool pinned_identity{};
#ifdef _WIN32
    std::vector<HANDLE> pinned_files;
    std::vector<HANDLE> pinned_directories;
    std::vector<HMODULE> libraries;
    HMODULE vkd3d{};
    HMODULE cross{};
    ~Impl() {
        for (auto it = libraries.rbegin(); it != libraries.rend(); ++it) {
            auto& trust = module_trust();
            {
                const std::lock_guard guard(trust.mutex);
                const auto found = trust.modules.find(*it);
                if (found != trust.modules.end() && --found->second.second == 0) trust.modules.erase(found);
            }
            FreeLibrary(*it);
        }
        for (const auto file : pinned_files) CloseHandle(file);
        for (auto it = pinned_directories.rbegin(); it != pinned_directories.rend(); ++it) CloseHandle(*it);
    }
#endif
};
Runtime::Runtime() : impl_(std::make_unique<Impl>()) {}
Runtime::~Runtime() = default;
Runtime::Runtime(Runtime&&) noexcept = default;
Runtime& Runtime::operator=(Runtime&&) noexcept = default;
void Runtime::close() noexcept { impl_.reset(); }
Status Runtime::status() const noexcept { return impl_ ? impl_->status : Status::disabled; }
const std::string& Runtime::diagnostic() const noexcept {
    static const std::string empty;
    return impl_ ? impl_->diagnostic : empty;
}
std::string_view Runtime::verified_lock_sha256() const noexcept {
    return impl_ && (impl_->status == Status::ready || impl_->status == Status::verified) && impl_->pinned_identity ? pinned::lock_sha256 : std::string_view{};
}
Function Runtime::public_export(const Backend backend, const char* name) const noexcept {
#ifdef _WIN32
    if (!impl_ || !name) return nullptr;
    const std::string_view symbol(name);
    if (!symbol.starts_with(backend == Backend::vkd3d ? "vkd3d_shader_" : "spvc_")) return nullptr;
    const auto module = backend == Backend::vkd3d ? impl_->vkd3d : impl_->cross;
    if (!module) return nullptr;
    return std::bit_cast<Function>(GetProcAddress(module, name));
#else
    static_cast<void>(backend);
    static_cast<void>(name);
    return nullptr;
#endif
}
#ifdef _WIN32
namespace {
// The spelling the system itself uses: the real drive behind one made with `subst`, and long names for short ones (8.3). What
// cannot be found out stays as it is, so a comparison with it fails.
std::filesystem::path system_spelling(std::filesystem::path path) {
    for (int step = 0; step < 8; ++step) {
        std::wstring target(32768, L'\0');
        const auto size = QueryDosDeviceW(path.root_name().c_str(), target.data(), static_cast<DWORD>(target.size()));
        if (!size) break;
        target.resize(target.find(L'\0')); // the first of a list is the one in use
        constexpr std::wstring_view substituted = L"\\??\\";
        if (!target.starts_with(substituted)) break;
        path = std::filesystem::path(target.substr(substituted.size())) / path.relative_path();
    }
    auto result = path.root_path();
    for (const auto& part : path.relative_path()) {
        WIN32_FIND_DATAW found{};
        const auto search = FindFirstFileExW((result / part).c_str(), FindExInfoBasic, &found, FindExSearchNameMatch, nullptr, 0);
        if (search == INVALID_HANDLE_VALUE) { result /= part; continue; }
        FindClose(search);
        result /= found.cFileName;
    }
    return result.make_preferred();
}
// A link leads somewhere else: the tag of its reparse point stands for another name (symbolic link, junction, mount point). Other
// tags only mark who looks after a folder, such as the cloud tags of OneDrive.
enum class Mark { none, other, link };
Mark mark_of(const HANDLE handle, const DWORD attributes) {
    if (!(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return Mark::none;
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &info, sizeof(info))) return Mark::link; // unknown is refused
    return IsReparseTagNameSurrogate(info.ReparseTag) ? Mark::link : Mark::other;
}
} // namespace
#endif
Status Runtime::open(const std::filesystem::path& directory) { return open(directory, pinned::files); }
Status Runtime::open(const std::filesystem::path& directory, const std::span<const RuntimeFile> identity) {
    return open_checked(directory, identity, nullptr, nullptr);
}
Status Runtime::verify(const std::filesystem::path& directory) { return verify(directory, pinned::files); }
Status Runtime::verify(const std::filesystem::path& directory, const std::span<const RuntimeFile> identity) {
    return open_checked(directory, identity, nullptr, nullptr, false);
}
Status Runtime::open_checked(const std::filesystem::path& directory, const std::span<const RuntimeFile> identity,
                             void (*at_step)(void*, Step), void* context, const bool load) {
    impl_ = std::make_unique<Impl>();
    const auto fail = [&](const Status result, std::string reason) {
        // Unload every partially loaded module before reporting a refusal.
        impl_ = std::make_unique<Impl>();
        impl_->status = result;
        impl_->diagnostic = std::move(reason);
        return result;
    };
    std::error_code error;
    const bool exists = std::filesystem::is_directory(directory, error);
#ifdef _WIN32
    // An untrusted junction can prevent the preliminary directory lookup. Let
    // the component-by-component guard identify and refuse the reparse point.
    if (!exists && error.value() != ERROR_UNTRUSTED_MOUNT_POINT)
#else
    if (!exists)
#endif
        return fail(Status::missing_package, "shader package unavailable");
    error.clear();
#ifdef _WIN32
    auto absolute = std::filesystem::absolute(directory, error).lexically_normal();
    if (!absolute.has_filename() && absolute.has_relative_path()) absolute = absolute.parent_path(); // "folder/" is that folder
    if (error || identity.empty()) return fail(Status::integrity_failure, "invalid shader package identity");
    // Qualify local volumes only. Pin every directory BEFORE opening a child:
    // deny write/delete so neither junction contents nor directory names can
    // change while hashing/loading. A final-file lock alone cannot do this.
    const auto drive = absolute.root_name().wstring();
    if (drive.size() != 2 || drive[1] != L':')
        return fail(Status::integrity_failure, "shader package needs a local drive path");
    std::set<std::filesystem::path> directories;
    // Folders above the package that this account may pass but not open, or that another program holds open for writing.
    std::vector<std::filesystem::path> unpinned;
    bool marked{}; // a folder has a reparse point that is no link: the final paths have to show that it leads nowhere else
    std::string directory_problem;
    bool waited{};
    constexpr std::string_view elsewhere = "; it helps to move the game to another folder, for example C:/Games";
    constexpr std::string_view cloud = "; if the game lies in a cloud folder such as OneDrive, it helps to move it to another folder, for example C:/Games";
    // What a folder is, without the right to list it. It asks about a link itself, not about its target.
    enum class Look { folder, link, hidden };
    const auto look_at = [](const std::filesystem::path& path) {
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) return Look::hidden;
        if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return Look::link;
        if (!(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return Look::folder;
        WIN32_FIND_DATAW found{}; // the folder above tells the tag
        const auto search = FindFirstFileExW(path.c_str(), FindExInfoBasic, &found, FindExSearchNameMatch, nullptr, 0);
        if (search == INVALID_HANDLE_VALUE) return Look::link;
        FindClose(search);
        return (found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && !IsReparseTagNameSurrogate(found.dwReserved0) ? Look::folder : Look::link;
    };
    // A folder by its place, never by its name: players send their logs, and a path can hold the name of an account.
    const auto place_of = [&](const std::filesystem::path& path) -> std::string {
        const auto parts = [](const std::filesystem::path& whole) { return std::distance(whole.begin(), whole.end()); };
        if (path == absolute.root_path()) return "the top folder of the drive";
        if (path == absolute || parts(path) > parts(absolute)) return "the translator package's folder";
        const auto above = parts(absolute) - parts(path);
        return above == 1 ? "the game's folder" : "the folder " + std::to_string(above - 1) + (above == 2 ? " level" : " levels") + " above the game's folder";
    };
    const auto linked = [&](const std::string& display) {
        directory_problem = display + " is a link (junction/symlink)" + std::string(elsewhere);
        return false;
    };
    const auto pin_directory = [&](const std::filesystem::path& path, const bool above_package = false) {
        if (directories.contains(path)) return true;
        const auto display = place_of(path);
        // Attribute-only opens are exempt from some Windows sharing checks;
        // GENERIC_READ is required to exclude reparse-data writers as well.
        const auto open_directory = [&] {
            return CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        };
        auto handle = open_directory();
        if (handle == INVALID_HANDLE_VALUE && !above_package && GetLastError() == ERROR_SHARING_VIOLATION && !waited) {
            // Another program has the package's folder open for a moment: one short second try for the whole package.
            waited = true;
            Sleep(250);
            handle = open_directory();
        }
        if (handle == INVALID_HANDLE_VALUE) {
            const auto windows_error = GetLastError();
            // Above the package that is no reason to refuse. The final path of the opened package folder has to show then that no
            // link leads elsewhere, and once the package's files are open, Windows renames no folder above them.
            if (above_package && (windows_error == ERROR_ACCESS_DENIED || windows_error == ERROR_SHARING_VIOLATION)) {
                const auto look = look_at(path);
                if (look == Look::link) return linked(display);
                unpinned.push_back(path);
                directories.insert(path);
                return true;
            }
            directory_problem = windows_error == ERROR_SHARING_VIOLATION
                ? "another program is using " + display + "; it helps to close that program or to start Windows again"
                : "Windows does not let the game open " + display + std::string(elsewhere);
            directory_problem += "; Windows error " + std::to_string(windows_error);
            return false;
        }
        directory_problem = display + " cannot be read" + std::string(elsewhere);
        impl_->pinned_directories.push_back(handle);
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(handle, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
        const auto mark = mark_of(handle, info.dwFileAttributes);
        if (mark == Mark::link) return linked(display);
        marked |= mark == Mark::other;
        directories.insert(path);
        return true;
    };
    auto ancestor = absolute.root_path();
    if (!pin_directory(ancestor, ancestor != absolute)) return fail(Status::integrity_failure, directory_problem);
    for (const auto& part : absolute.relative_path()) {
        ancestor /= part;
        if (at_step && ancestor == absolute) at_step(context, Step::folders_seen);
        if (!pin_directory(ancestor, ancestor != absolute)) return fail(Status::integrity_failure, directory_problem);
    }
    std::wstring final_path(32768, L'\0');
    const auto package_handle = impl_->pinned_directories.back();
    const auto length = GetFinalPathNameByHandleW(package_handle, final_path.data(),
                                                 static_cast<DWORD>(final_path.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!length || length >= final_path.size()) return fail(Status::integrity_failure, "shader final directory unavailable");
    final_path.resize(length);
    // Use the final DOS spelling accepted by the Windows DLL loader. The
    // directory chain stays locked through load; loaded file IDs are checked
    // against the already-verified handles before accepting module ownership.
    const std::filesystem::path root{final_path};
    // The system's own answer to where an opened folder or file lies. A link above it, or a move, gives another one.
    const auto lies_at = [](const HANDLE handle, const std::wstring& expected) {
        std::wstring now(32768, L'\0');
        const auto size = GetFinalPathNameByHandleW(handle, now.data(), static_cast<DWORD>(now.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (!size || size >= now.size()) return false;
        now.resize(size);
        return CompareStringOrdinal(now.c_str(), static_cast<int>(now.size()), expected.c_str(), static_cast<int>(expected.size()), TRUE) == CSTR_EQUAL;
    };
    const std::string moved = "the game cannot tell whether a folder above it is a link (junction/symlink)" + std::string(elsewhere);
    bool has_vkd3d{}, has_cross{};
    for (const auto& item : identity) {
        const std::filesystem::path relative{item.path};
        if (relative.is_absolute() || item.path.find(':') != std::string_view::npos || item.path.find('\\') != std::string_view::npos
            || std::any_of(relative.begin(), relative.end(), [](const auto& part) { return part == ".." || part == "."; }))
            return fail(Status::integrity_failure, "invalid shader package path");
        auto parent = root;
        for (const auto& part : relative.parent_path()) {
            parent /= part;
            if (!pin_directory(parent)) return fail(Status::integrity_failure, directory_problem);
        }
        auto path = root / relative;
        // Logical identities keep '/'. Extended Win32 paths require native
        // separators, including the separators inside a multi-part member.
        path.make_preferred();
        // Deny replacement/deletion through the hash-to-load interval.
        // LoadLibrary can still read the file. No CWD/PATH DLL lookup.
        const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            const auto windows_error = GetLastError();
            return fail(Status::integrity_failure, "shader package file missing or busy: " +
                std::string(item.path) + " (Windows error " + std::to_string(windows_error) + ")" + std::string(cloud));
        }
        impl_->pinned_files.push_back(file);
        BY_HANDLE_FILE_INFORMATION info{};
        const bool known = GetFileInformationByHandle(file, &info) != FALSE;
        // Whoever looks after a marked file may give other content, or fetch it first. It is refused before anything is read.
        if (known && (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            return fail(Status::integrity_failure, "shader package file is a link or belongs to a cloud folder: " + std::string(item.path) + std::string(cloud));
        if (!known || (marked && !lies_at(file, path.wstring()))
            || item.size > 64ULL * 1024ULL * 1024ULL
            || ((static_cast<std::uint64_t>(info.nFileSizeHigh) << 32U) | info.nFileSizeLow) != item.size)
            return fail(Status::integrity_failure, "shader package file type or size mismatch");
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(item.size));
        DWORD count{};
        if (!ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr)) {
            const auto windows_error = GetLastError();
            return fail(Status::integrity_failure, "shader package file cannot be read: " + std::string(item.path) +
                " (Windows error " + std::to_string(windows_error) + ")" + std::string(cloud));
        }
        if (count != bytes.size() || core::sha256_hex(bytes) != item.sha256)
            return fail(Status::integrity_failure, "shader package hash mismatch");
        has_vkd3d |= item.path == "libvkd3d-shader-1.dll";
        has_cross |= item.path == "libspirv-cross-c-shared.dll";
    }
    if (!has_vkd3d || !has_cross) return fail(Status::integrity_failure, "shader package compiler identity missing");
    if (at_step) at_step(context, Step::files_open);
    // The open files keep the folders above them in place, so this second look holds until the libraries are loaded. The final path
    // belongs to the folder that is open, whatever stands at its name by now.
    for (const auto& path : unpinned) if (look_at(path) == Look::link) return fail(Status::integrity_failure, moved);
    if ((marked || !unpinned.empty()) && !lies_at(package_handle, L"\\\\?\\" + system_spelling(absolute).wstring())) return fail(Status::integrity_failure, moved);
    const auto release_guards = [&] {
        for (const auto file : impl_->pinned_files) CloseHandle(file);
        impl_->pinned_files.clear();
        for (auto it = impl_->pinned_directories.rbegin(); it != impl_->pinned_directories.rend(); ++it) CloseHandle(*it);
        impl_->pinned_directories.clear();
    };
    const auto finish = [&](const Status result) {
        impl_->status = result;
        impl_->pinned_identity = identity.size() == pinned::files.size() && std::equal(identity.begin(), identity.end(),
            pinned::files.begin(), [](const RuntimeFile& a, const RuntimeFile& b) {
                return a.path == b.path && a.sha256 == b.sha256 && a.size == b.size;
            });
        return result;
    };
    if (at_step) at_step(context, Step::checked);
    if (!load) {
        release_guards();
        return finish(Status::verified);
    }
    // Dependencies precede compilers in the reviewed identity list. Search only
    // the verified package and Windows system directory, never PATH or CWD.
    for (std::size_t file_index = 0; file_index < identity.size(); ++file_index) {
        const auto& item = identity[file_index];
        if (!item.path.ends_with(".dll")) continue;
        auto path = root / std::filesystem::path{item.path};
        path.make_preferred();
        if (const auto existing = GetModuleHandleW(std::filesystem::path{item.path}.c_str())) {
            // Path equality alone cannot identify an already mapped image if
            // its old filename was renamed/replaced. Reuse only images this
            // loader previously verified, with the very same artifact hash.
            bool trusted{};
            {
                auto& trust = module_trust();
                const std::lock_guard guard(trust.mutex);
                const auto found = trust.modules.find(existing);
                trusted = found != trust.modules.end() && found->second.first == item.sha256;
            }
            if (!trusted) return fail(Status::abi_mismatch, "shader DLL already loaded outside verified package ownership");
            std::wstring loaded(32768, L'\0');
            const auto count = GetModuleFileNameW(existing, loaded.data(), static_cast<DWORD>(loaded.size()));
            if (!count || count >= loaded.size()) return fail(Status::abi_mismatch, "shader DLL module identity unavailable");
            loaded.resize(count);
            if (!std::filesystem::equivalent(path, loaded, error) || error)
                return fail(Status::abi_mismatch, "different shader DLL with same name already loaded");
        }
        const auto module = LoadLibraryExW(path.c_str(), nullptr,
                                           LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) {
            const auto windows_error = GetLastError();
            return fail(Status::load_failure, "shader package DLL could not load (Windows error " +
                         std::to_string(windows_error) + ")");
        }
        struct PendingModule {
            HMODULE handle;
            ~PendingModule() { if (handle) FreeLibrary(handle); }
        } pending{module};
        std::wstring loaded(32768, L'\0');
        const auto loaded_length = GetModuleFileNameW(module, loaded.data(), static_cast<DWORD>(loaded.size()));
        if (!loaded_length || loaded_length >= loaded.size())
            return fail(Status::integrity_failure, "loaded shader DLL file identity unavailable");
        loaded.resize(loaded_length);
        const auto loaded_file = CreateFileW(loaded.c_str(), FILE_READ_ATTRIBUTES,
                                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (loaded_file == INVALID_HANDLE_VALUE)
            return fail(Status::integrity_failure, "loaded shader DLL file could not be identified");
        BY_HANDLE_FILE_INFORMATION expected{}, observed{};
        const bool matching_file = GetFileInformationByHandle(impl_->pinned_files[file_index], &expected)
            && GetFileInformationByHandle(loaded_file, &observed)
            && !(observed.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            && expected.dwVolumeSerialNumber == observed.dwVolumeSerialNumber
            && expected.nFileIndexHigh == observed.nFileIndexHigh
            && expected.nFileIndexLow == observed.nFileIndexLow;
        CloseHandle(loaded_file);
        if (!matching_file) return fail(Status::integrity_failure, "loaded shader DLL differs from the verified file");
        {
            auto& trust = module_trust();
            const std::lock_guard guard(trust.mutex);
            const auto [entry, inserted] = trust.modules.try_emplace(module, std::string(item.sha256), std::size_t{0});
            try { impl_->libraries.push_back(module); }
            catch (...) { if (inserted) trust.modules.erase(entry); throw; }
            ++entry->second.second;
        }
        pending.handle = nullptr;
        if (item.path == "libvkd3d-shader-1.dll") impl_->vkd3d = module;
        if (item.path == "libspirv-cross-c-shared.dll") impl_->cross = module;
    }
    // Image sections now hold the verified DLL objects. Release our pathname
    // guards immediately: keeping install ancestors locked during play would
    // unnecessarily block folder management by the player and other software.
    release_guards();
    // The function that reads an effect's source is named in shader_stage/source.cpp only: finish_kit.py looks for its name to
    // show that no program of a kit holds that path (SAC-22).
    constexpr const char* vkd3d_exports[]{"vkd3d_shader_get_version", "vkd3d_shader_compile", "vkd3d_shader_free_shader_code",
                                         "vkd3d_shader_free_messages"};
    constexpr const char* cross_exports[]{"spvc_get_version", "spvc_context_create", "spvc_context_destroy",
        "spvc_context_release_allocations", "spvc_context_get_last_error_string", "spvc_context_parse_spirv",
        "spvc_context_create_compiler", "spvc_compiler_create_compiler_options", "spvc_compiler_options_set_uint",
        "spvc_compiler_install_compiler_options", "spvc_compiler_compile", "spvc_compiler_create_shader_resources",
        "spvc_resources_get_resource_list_for_type"};
    for (const auto* name : vkd3d_exports)
        if (!public_export(Backend::vkd3d, name)) return fail(Status::missing_export, "vkd3d public C export missing");
    for (const auto* name : cross_exports)
        if (!public_export(Backend::spirv_cross, name)) return fail(Status::missing_export, "SPIRV-Cross public C export missing");
    using Vkd3dVersion = const char* (*)(unsigned int*, unsigned int*);
    using CrossVersion = void (*)(unsigned int*, unsigned int*, unsigned int*);
    unsigned int major{}, minor{}, patch{};
    const auto version = std::bit_cast<Vkd3dVersion>(public_export(Backend::vkd3d, "vkd3d_shader_get_version"));
    if (!version(&major, &minor) || major != 2 || minor != 1) return fail(Status::abi_mismatch, "vkd3d version mismatch");
    std::bit_cast<CrossVersion>(public_export(Backend::spirv_cross, "spvc_get_version"))(&major, &minor, &patch);
    if (major != 0 || minor != 61 || patch != 0) return fail(Status::abi_mismatch, "SPIRV-Cross C ABI mismatch");
    return finish(Status::ready);
#else
    static_cast<void>(identity);
    static_cast<void>(at_step);
    static_cast<void>(context);
    static_cast<void>(load);
    return fail(Status::unsupported_platform, "shader package platform not qualified");
#endif
}
} // namespace eawr::presentation::shader_runtime
