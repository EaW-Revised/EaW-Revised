#pragma once

#include "eawr/skirmish/setup.hpp"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eawr::presentation::godot_backend {

struct BattleContent;

// The land maps of the setup list, read ahead of the lobby on a worker of the existing early preparation
// (galactic/early_preparation.hpp): the chosen map first, then the preview pictures of the other pending entries, which cost
// little unless the disk is cold, then each entry as a selection would read it (into the same facts store). Every call is
// made from the main thread; nothing here touches an engine object.
class LandMapPreload final {
public:
    struct Entry final {
        skirmish::SetupMap map; // still pending when the entry only brings the picture
        std::optional<assets::Texture> picture;
    };
    LandMapPreload();
    ~LandMapPreload(); // waits for at most the map being read
    LandMapPreload(const LandMapPreload&) = delete;
    LandMapPreload& operator=(const LandMapPreload&) = delete;
    // Every frame of the menu and the lobby: reads `pending` (kept from the first call until cancel()).
    void offer(const std::shared_ptr<const BattleContent>& content,
        const std::shared_ptr<skirmish::SetupMapFactsStore>& facts, const std::vector<skirmish::SetupMap>& maps);
    // The map the player chose: its picture and its read come before the others.
    void want(const std::string& path);
    // Whether a chosen map will still come from the worker. False once it is done: a caller that waits reads the map itself.
    [[nodiscard]] bool reading() const;
    // The entries read since the last call.
    [[nodiscard]] std::vector<Entry> drain();
    // A battle or campaign load: the worker stops after the map it is reading; the next offer() takes up what is left.
    void cancel();

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace eawr::presentation::godot_backend
