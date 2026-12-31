#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/core/text.hpp"
#include "eawr/presentation/terrain/terrain.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// The texture files behind a land map's ground layers, each picture once however many layers use it (#12877). What a layer does
// with its picture (size, rotation, tint) stays with the layer. Plain data work, no engine.
namespace eawr::presentation::godot_backend::land_look {

// The files behind `names`, each read once, up to `threads` at a time. Nothing for an empty name or a file that is not there.
// `lookup` takes a name and returns an optional texture; it is called from that many threads.
template <class Lookup> [[nodiscard]] std::vector<std::optional<assets::Texture>> read_textures(const std::vector<std::string>& names,
    const Lookup& lookup, const unsigned threads) {
    std::vector<std::optional<assets::Texture>> result(names.size());
    std::vector<std::exception_ptr> failures(names.size());
    std::atomic<std::size_t> next{0};
    const auto work = [&]() noexcept {
        for (std::size_t index = next.fetch_add(1); index < names.size(); index = next.fetch_add(1)) {
            try {
                if (!names[index].empty()) result[index] = lookup(names[index]);
            } catch (...) {
                failures[index] = std::current_exception();
            }
        }
    };
    std::vector<std::thread> helpers;
    for (std::size_t index = 1; index < std::min<std::size_t>(std::max(1U, threads), names.size()); ++index) {
        try {
            helpers.emplace_back(work);
        } catch (const std::exception&) {
            break; // no thread, or no memory for one: the caller and the helpers that run read the rest
        }
    }
    work();
    for (std::thread& helper : helpers) helper.join();
    for (const std::exception_ptr& failure : failures)
        if (failure) std::rethrow_exception(failure);
    return result;
}

[[nodiscard]] inline bool same_picture(const assets::Texture& left, const assets::Texture& right) {
    return left.width == right.width && left.height == right.height && left.format == right.format
        && left.source_origin == right.source_origin && std::equal(left.mips.begin(), left.mips.end(), right.mips.begin(), right.mips.end(),
            [](const assets::MipLevel& a, const assets::MipLevel& b) {
                return a.width == b.width && a.height == b.height && a.row_pitch == b.row_pitch && a.bytes == b.bytes;
            });
}

struct LayerFiles final {
    std::vector<assets::Texture> textures; // in the order of the first layer that uses each
    std::vector<std::uint8_t> index_of;    // the texture of each layer
    std::size_t missing{};                 // layers that name no file, or one that is not there: they share the stand-in
};

// `file`: which of a material's textures. `stand_in` is asked once, and only when a layer needs it. There are never more textures
// than layers, so an index fits its byte. `sharing`: with `pictures`, two names that lead to the same picture (with and without the
// ending, say) share it too. The reliefs share by name only: whether they are compressed depends on how many there are of each
// kind (blocks_pay), and a compressed relief does not look the same to the last bit.
enum class Sharing : std::uint8_t { names, pictures };
template <class Lookup, class StandIn> [[nodiscard]] LayerFiles layer_files(const std::vector<terrain::BlendLayer>& layers,
    const std::vector<assets::TerrainMaterial>& materials, std::optional<std::string> assets::TerrainMaterial::* const file,
    const Lookup& lookup, const unsigned threads, const StandIn& stand_in, const Sharing sharing) {
    std::vector<std::string> names; // as the first layer spells it
    std::vector<std::optional<std::size_t>> name_of;
    for (const terrain::BlendLayer& layer : layers) {
        if (layer.slot >= materials.size() || !terrain::declared(materials[layer.slot].*file)) {
            name_of.emplace_back();
            continue;
        }
        const std::string& name = *(materials[layer.slot].*file);
        const auto found = std::find_if(names.begin(), names.end(), [&](const std::string& known) { return core::iequals(known, name); });
        name_of.emplace_back(static_cast<std::size_t>(found - names.begin()));
        if (found == names.end()) names.push_back(name);
    }
    LayerFiles result;
    std::vector<std::optional<std::size_t>> texture_of(names.size());
    auto files = read_textures(names, lookup, threads);
    for (std::size_t index = 0; index < files.size(); ++index) {
        if (!files[index]) continue;
        const auto same = sharing == Sharing::names ? result.textures.end() : std::find_if(result.textures.begin(), result.textures.end(),
            [&](const assets::Texture& known) { return same_picture(known, *files[index]); });
        texture_of[index] = static_cast<std::size_t>(same - result.textures.begin());
        if (same == result.textures.end()) result.textures.push_back(std::move(*files[index]));
        files[index].reset();
    }
    std::optional<std::size_t> standing_in;
    for (const std::optional<std::size_t>& name : name_of) {
        std::optional<std::size_t> texture = name ? texture_of[*name] : std::nullopt;
        if (!texture) {
            ++result.missing;
            if (!standing_in) {
                standing_in = result.textures.size();
                result.textures.push_back(stand_in());
            }
            texture = standing_in;
        }
        result.index_of.push_back(static_cast<std::uint8_t>(*texture));
    }
    return result;
}

} // namespace eawr::presentation::godot_backend::land_look
