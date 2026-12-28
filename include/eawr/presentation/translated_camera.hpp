#pragma once

#include "eawr/presentation/shader_evaluation.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace eawr::presentation::shader_material {
// Two source-basis matrices, followed by eye position and direction to the sun.
// Four separate columns preserve the projection (including its last row) on
// both backends. Only these inputs agree between the world and its background.
inline constexpr std::array camera_columns{
    "eawr_shared_view_0", "eawr_shared_view_1", "eawr_shared_view_2", "eawr_shared_view_3",
    "eawr_shared_projection_0", "eawr_shared_projection_1", "eawr_shared_projection_2", "eawr_shared_projection_3",
    "eawr_shared_eye", "eawr_shared_sun"};
inline constexpr std::size_t view_column = 0, projection_column = 4, eye_column = 8, sun_column = 9;

// RenderingServer globals cover the process. One translated renderer can use them
// at a time. A concurrent viewport keeps the private material path until teardown,
// including when the original viewport goes away. Main thread only.
class CameraColumns final {
public:
    CameraColumns() = default;
    CameraColumns(const CameraColumns&) = delete;
    CameraColumns& operator=(const CameraColumns&) = delete;
    ~CameraColumns() { if (owner_ == this) owner_ = nullptr; }
    [[nodiscard]] bool shared() {
        if (!decided_) {
            if (!owner_) owner_ = this;
            decided_ = true;
        }
        return owner_ == this;
    }
    // World and backdrop have independent revisions, but only one set of globals.
    // After changing scenes compare against the columns last sent to the device,
    // even if the returning scene's own camera did not move. Returns how many columns it sent.
    template<class Send>
    std::size_t publish(bool background, std::uint64_t revision,
        std::span<const shader_evaluation::EngineInput> inputs, const Send& send) {
        if (owner_ != this || (published_ == revision && background_ == background)) return 0U;
        using Engine = shader_bindings::EngineInput;
        std::size_t sent{};
        for (const auto& item : inputs) {
            switch (item.input) {
            case Engine::view: sent += update(view_column, item.value.words, send); break;
            case Engine::projection: sent += update(projection_column, item.value.words, send); break;
            case Engine::eye_position: sent += update(eye_column, item.value.words, send); break;
            case Engine::sun_direction: sent += update(sun_column, item.value.words, send); break;
            default: break;
            }
        }
        published_ = revision;
        background_ = background;
        return sent;
    }
private:
    template<class Send>
    std::size_t update(std::size_t first, std::span<const std::uint32_t> words, const Send& send) {
        if (owner_ != this || first >= written_.size() || words.size() % 4U != 0U
            || words.size() / 4U > written_.size() - first) return 0U;
        std::size_t sent{};
        for (std::size_t i = 0; i < words.size(); i += 4U) {
            const auto index = first + i / 4U;
            auto& previous = written_[index];
            if (previous && std::equal(previous->begin(), previous->end(), words.data() + i)) continue;
            auto& column = previous.emplace();
            std::copy_n(words.data() + i, 4U, column.begin());
            send(camera_columns[index], column);
            ++sent;
        }
        return sent;
    }
    inline static CameraColumns* owner_{};
    std::optional<std::uint64_t> published_{};
    bool background_{};
    bool decided_{};
    std::array<std::optional<std::array<std::uint32_t, 4U>>, camera_columns.size()> written_{};
};
} // namespace eawr::presentation::shader_material
