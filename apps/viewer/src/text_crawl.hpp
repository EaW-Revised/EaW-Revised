#pragma once

#include "eawr/data/ui/text_crawl.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/classes/texture2d.hpp>

#include <cstdint>
#include <memory>
#include <string>

namespace godot { class Control; }

namespace eawr::data::ui { struct MovieDefinition; class TextLookup; }

namespace eawr::presentation::godot_backend {

class FontProvider;

// What a movie's text crawl is written with.
struct MovieTexts final {
    FontProvider* fonts{};
    std::string language{"english"};
    data::ui::TextLookup* lookup{}; // none: a text shows its key
};

// The 3D text crawl of a full-screen movie (docs/behaviour/text-crawl.md, TCR-01 to TCR-08): the crawl's model with the
// texts on it, drawn over the movie's picture in a viewport of its own that exists as long as this object.
class TextCrawl final {
public:
    // Draws over `picture`, a rectangle that shows the movie. Never null; a crawl that cannot be drawn says why in problem().
    TextCrawl(godot::Control& picture, const vfs::Vfs& filesystem, const data::ui::MovieDefinition& movie, const MovieTexts& texts);
    ~TextCrawl();
    TextCrawl(const TextCrawl&) = delete;
    TextCrawl& operator=(const TextCrawl&) = delete;
    // Empty when the crawl can be drawn.
    [[nodiscard]] const std::string& problem() const;
    // The host's tree is gone, and with it every node of this crawl.
    void tree_gone();
    // The movie shows its picture number `number` (from 1), held by `texture`.
    void show(std::uint32_t number, const godot::Ref<godot::Texture2D>& texture);
private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace eawr::presentation::godot_backend
