#include "eawr/battle/faction_names.hpp"

#include "eawr/data/xml.hpp"

namespace eawr::battle {

FactionNames faction_names(const std::span<const data::Definition> definitions) {
    FactionNames names;
    for (const auto& definition : definitions) {
        if (definition.category != data::Category::faction || !definition.namespace_winner || definition.id.empty()) continue;
        names.emplace(faction_id(definition.id), definition.id);
    }
    return names;
}

std::string faction_name(const FactionNames& names, const sim::tactical::FactionId id) {
    const auto found = names.find(id);
    return found == names.end() ? std::string{} : found->second;
}

} // namespace eawr::battle
