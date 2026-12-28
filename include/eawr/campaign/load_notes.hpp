#pragma once
#include "eawr/core/load_note.hpp"
#include "eawr/data/xml.hpp"

namespace eawr::campaign {
// Setup callbacks execute in plan order on the load owner. Partitioned producers
// must use separate buffers and merge them only after joining their phase.
inline void campaign_load_note(core::LoadNoteBuffer* notes, std::string_view code,
    const data::XmlNode* node, std::string_view object, std::string_view tag,
    std::string effective, std::string retail = "unknown",
    core::LoadCategory category = core::LoadCategory::unknown_degrade,
    core::LoadAction action = core::LoadAction::default_used) {
    if (!notes) return;
    core::LoadNote note;
    note.code = code; note.classification = category; note.object = object; note.tag = tag;
    note.action = action; note.effective_value = std::move(effective); note.retail = std::move(retail);
    if (node) {
        note.layer.mod_id = node->source.layer_id;
        note.file = node->source.logical_path; note.line = node->source.line;
        note.authored_value = node->raw_text;
    }
    notes->append(std::move(note));
}
// Typed readers retain diagnostic provenance after parsing the XML value.
template<class Source>
void campaign_type_note(core::LoadNoteBuffer* notes, std::string_view code,
    const Source& source, std::string_view tag, std::string authored, std::string effective,
    std::string retail = "unknown", core::LoadCategory category = core::LoadCategory::unknown_degrade,
    core::LoadAction action = core::LoadAction::clamped) {
    if (!notes) return;
    core::LoadNote note;
    note.code = code; note.classification = category; note.object = source.name;
    note.file = source.file;
    if constexpr (requires { source.line; }) { if (source.line) note.line = source.line; }
    note.tag = tag; note.authored_value = std::move(authored); note.action = action;
    note.effective_value = std::move(effective); note.retail = std::move(retail);
    notes->append(std::move(note));
}
// EAWR-LOAD-1240 (#8161): a type authored for a build tab that production never offers. The note belongs to the type's own
// effective definition, also when the tab tag is inherited: layer, file and line name the definition, not the tag's author (#8687).
template<class Source>
void campaign_unoffered_type_note(core::LoadNoteBuffer* notes, const data::Catalog& catalog,
    const Source& source, const data::XmlNode& tab, std::string_view reason,
    const core::LoadCategory category = core::LoadCategory::retail_accepts) {
    if (!notes) return;
    core::LoadNote note;
    note.code = "EAWR-LOAD-1240"; note.classification = category;
    note.object = source.name; note.tag = tab.name; note.authored_value = tab.raw_text;
    note.action = core::LoadAction::skipped_object; note.effective_value = "not offered";
    note.retail = "authored for a build tab but never offered: " + std::string(reason);
    note.file = source.file; if (source.line) note.line = source.line;
    if (const auto* definition = catalog.find(source.name, data::Category::game_object)) {
        const auto& defined = definition->root.source;
        note.layer.mod_id = defined.layer_id; note.file = defined.logical_path; note.line = defined.line;
    }
    notes->append(std::move(note));
}
} // namespace eawr::campaign
