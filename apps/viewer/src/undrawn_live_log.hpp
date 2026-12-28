#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

// #8799: a live unit the simulation holds but the viewer cannot draw (no placement, no slot, a rejected upload) was
// only listed in the evidence report, so a player's godot.log said nothing about it. This is the engine-free
// bookkeeping behind the godot.log lines: it decides which occurrence is worth a line, so a unit that is missing
// every frame costs one line plus a count now and then, never one line per frame.
namespace eawr::presentation::godot_backend {

// Why a live unit has no drawn placement. The names are the log's vocabulary.
enum class UndrawnRow : std::uint8_t {
    not_in_catalog,      // the unit's type has no catalog definition
    no_drawable_model,   // no model file, no transform, a blocking scene issue or no supported surface
    role_not_drawn,      // the placement classified as environment, marker or not drawable
    no_slot,             // a launched or bought unit found no model slot and none could be grown
    slot_growth_failed,  // growing a model slot for the type failed (no drawable model or the compose failed)
    upload_rejected,     // the renderer refused a surface upload (texture, shader or mesh)
};

[[nodiscard]] constexpr std::string_view undrawn_row_name(const UndrawnRow row) noexcept {
    switch (row) {
    case UndrawnRow::not_in_catalog: return "not_in_catalog";
    case UndrawnRow::no_drawable_model: return "no_drawable_model";
    case UndrawnRow::role_not_drawn: return "role_not_drawn";
    case UndrawnRow::no_slot: return "no_slot";
    case UndrawnRow::slot_growth_failed: return "slot_growth_failed";
    case UndrawnRow::upload_rejected: return "upload_rejected";
    }
    return "unknown";
}

class UndrawnLiveLog final {
public:
    // Seconds between two count lines of one (kind, row, type).
    static constexpr double summary_interval_seconds = 30.0;
    // Upload rejection lines before the rest are only counted.
    static constexpr std::size_t upload_line_limit = 32;
    // Unknown shader lines (one per shader and model) before the rest are left out.
    static constexpr std::size_t shader_line_limit = 32;

    // One live unit without a drawn placement. `kind` names what the slot holds ("unit", "launch slot",
    // "projectile slot"). Returns the line to print, if any: the first time this entity is seen for the (kind, row,
    // type), the first line of that group at all, and then at most one count line per interval when the count grew.
    [[nodiscard]] std::optional<std::string> note(const std::string_view kind, const UndrawnRow row,
                                                  const std::string_view type, const std::uint64_t entity,
                                                  const std::string_view detail, const double now_seconds) {
        Group& group = groups_[std::tuple<std::string, UndrawnRow, std::string>(std::string(kind), row, std::string(type))];
        const bool added = group.entities.insert(entity).second;
        const std::string head = "EAWR undrawn live " + std::string(kind) + ": row=" + std::string(undrawn_row_name(row))
            + " type=" + std::string(type);
        if (!group.announced) {
            group.announced = true;
            group.printed_count = group.entities.size();
            group.printed_at = now_seconds;
            return head + " entity=" + std::to_string(entity) + " count=" + std::to_string(group.entities.size())
                + (detail.empty() ? std::string() : " detail=" + std::string(detail));
        }
        if (!added || group.entities.size() == group.printed_count) return std::nullopt;
        if (now_seconds - group.printed_at < summary_interval_seconds) return std::nullopt;
        group.printed_count = group.entities.size();
        group.printed_at = now_seconds;
        return head + " count=" + std::to_string(group.entities.size());
    }

    // A refused surface upload, named by the asset the caller identifies. The first upload_line_limit are lines;
    // the next one says the rest are counted only.
    [[nodiscard]] std::optional<std::string> note_upload_rejection(const std::string_view detail) {
        ++uploads_;
        if (uploads_ <= upload_line_limit) return "EAWR upload rejected: " + std::string(detail);
        if (uploads_ == upload_line_limit + 1)
            return "EAWR upload rejected: further rejections are counted, not listed (see the report)";
        return std::nullopt;
    }

    // Parts of a drawn model that are left out because nothing draws their shader (legacy #11430: a mod's ships showed only
    // their lights). `surfaces` is how many parts of the model name it. One line per (shader, model), so a fleet of one
    // type costs one line; past shader_line_limit one notice.
    [[nodiscard]] std::optional<std::string> note_unknown_shader(const std::string_view shader, const std::string_view type,
                                                                 const std::string_view model, const std::size_t surfaces) {
        std::string key(shader);
        for (char& letter : key) if (letter >= 'A' && letter <= 'Z') letter = static_cast<char>(letter - 'A' + 'a');
        if (shader_models_.size() > shader_line_limit
            || !shader_models_.emplace(std::move(key), std::string(model)).second) return std::nullopt;
        if (shader_models_.size() > shader_line_limit)
            return "EAWR undrawn surfaces: further models with an unknown shader are not listed";
        return "EAWR undrawn surfaces: shader=" + std::string(shader) + " surfaces=" + std::to_string(surfaces)
            + " type=" + std::string(type) + " model=" + std::string(model)
            + " (no adapter for this shader; these parts are not drawn)";
    }

    [[nodiscard]] std::size_t count(const std::string_view kind, const UndrawnRow row, const std::string_view type) const {
        const auto found = groups_.find(std::tuple<std::string, UndrawnRow, std::string>(std::string(kind), row, std::string(type)));
        return found == groups_.end() ? 0 : found->second.entities.size();
    }
    [[nodiscard]] std::size_t upload_rejections() const noexcept { return uploads_; }

private:
    struct Group {
        std::set<std::uint64_t> entities;
        bool announced{};
        std::size_t printed_count{};
        double printed_at{};
    };
    std::map<std::tuple<std::string, UndrawnRow, std::string>, Group> groups_;
    std::set<std::pair<std::string, std::string>> shader_models_; // folded shader, model
    std::size_t uploads_{};
};

} // namespace eawr::presentation::godot_backend
