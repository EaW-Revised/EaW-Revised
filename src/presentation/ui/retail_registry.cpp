// #9031 KM-I1: the retail game's own settings, read from the player's registry hive. Read access only, DWORD values
// only; this file has no way to write. Elsewhere there is no registry and the source says it is unsupported (KM-I8).

#include "eawr/presentation/ui/retail_import.hpp"

#include <memory>
#include <string>
#include <string_view>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace eawr::presentation::ui {
namespace {

#ifdef _WIN32

// The registry names are plain ASCII.
std::wstring wide(const std::string_view text) { return std::wstring(text.begin(), text.end()); }

class RegistryRetailSource final : public RetailSource {
public:
    explicit RegistryRetailSource(const std::string_view root) : root_(wide(root)) {}

    bool supported() const noexcept override { return true; }

    RetailRead dword(const std::string_view key, const std::string_view name, std::uint32_t& value) const override {
        const std::wstring path = root_ + L"\\" + wide(key);
        DWORD data = 0;
        DWORD size = sizeof(data);
        const LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, path.c_str(), wide(name).c_str(), RRF_RT_REG_DWORD, nullptr,
                                            &data, &size);
        if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return RetailRead::absent;
        if (status != ERROR_SUCCESS) return RetailRead::failed;
        value = data;
        return RetailRead::ok;
    }

    std::uint32_t scan_code(const std::uint32_t virtual_key) const override {
        return MapVirtualKeyExW(virtual_key, MAPVK_VK_TO_VSC, GetKeyboardLayout(0));
    }

private:
    std::wstring root_;
};

#else

class NoRetailSource final : public RetailSource {
public:
    bool supported() const noexcept override { return false; }
    RetailRead dword(std::string_view, std::string_view, std::uint32_t&) const override { return RetailRead::absent; }
    std::uint32_t scan_code(std::uint32_t) const override { return 0; }
};

#endif

} // namespace

std::shared_ptr<const RetailSource> platform_retail_source([[maybe_unused]] const std::string_view root) {
#ifdef _WIN32
    return std::make_shared<const RegistryRetailSource>(root);
#else
    return std::make_shared<const NoRetailSource>();
#endif
}

} // namespace eawr::presentation::ui
