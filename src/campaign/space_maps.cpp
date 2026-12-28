#include "eawr/campaign/space_maps.hpp"

#include "eawr/campaign/preparation_ahead.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <optional>
#include <set>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

namespace eawr::campaign {
namespace {
core::Result<MapPlacedTypes> placed_types(const vfs::Vfs& filesystem, const std::string& path, const assets::ObjectTypeCatalog& types) {
    core::gc_load::Scope decode("prep.space_entry.map_decode");
    const auto map = assets::load_map(filesystem, path, types);
    if (!map) return core::Result<MapPlacedTypes>::failure(map.error());
    MapPlacedTypes out;
    out.kind = map.value().kind;
    std::set<std::string_view> seen;
    for (const auto& placement : map.value().placements) {
        if (placement.type_resolution != assets::TypeResolution::unique || placement.type_candidates.size() != 1) continue;
        const auto& name = placement.type_candidates.front().logical_name;
        if (seen.insert(name).second) out.names.push_back(name);
    }
    return core::Result<MapPlacedTypes>::success(std::move(out));
}
} // namespace

std::vector<core::Result<MapPlacedTypes>> map_placed_types(const vfs::Vfs& filesystem, const std::span<const std::string> paths,
    const assets::ObjectTypeCatalog& types, const std::size_t threads, const PreparationAhead* const ahead) {
    struct Slot { std::optional<core::Result<MapPlacedTypes>> result; std::exception_ptr error; };
    std::vector<Slot> slots(paths.size());
    std::atomic<std::size_t> next{0};
    const auto work = [&] {
        for (auto at = next.fetch_add(1); at < paths.size(); at = next.fetch_add(1)) {
            auto& slot = slots[at];
            try {
                if (ahead && ahead->stopped()) {
                    core::Diagnostic diagnostic;
                    diagnostic.message = "map decode cancelled";
                    slot.result = core::Result<MapPlacedTypes>::failure(std::move(diagnostic));
                } else {
                    slot.result = placed_types(filesystem, paths[at], types);
                }
            } catch (...) {
                slot.error = std::current_exception();
            }
        }
    };
    {
        struct Helpers final {
            std::vector<std::thread> threads;
            ~Helpers() { for (auto& thread : threads) thread.join(); }
        } helpers;
        const auto wanted = std::min(threads, paths.size());
        helpers.threads.reserve(wanted);
        try {
            for (std::size_t i = 1; i < wanted; ++i) helpers.threads.emplace_back(work);
        } catch (const std::system_error&) {
            // No more threads: the ones that run take the rest.
        }
        work();
    }
    std::vector<core::Result<MapPlacedTypes>> out;
    out.reserve(slots.size());
    for (auto& slot : slots) {
        if (slot.error) std::rethrow_exception(slot.error);
        out.push_back(std::move(*slot.result));
    }
    return out;
}

} // namespace eawr::campaign
