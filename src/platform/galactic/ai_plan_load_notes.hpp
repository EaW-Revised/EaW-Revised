#pragma once

#include "eawr/core/load_note.hpp"

namespace eawr::platform {
inline std::vector<core::LoadNote> ai_plan_load_notes(std::size_t loaded, std::span<const std::string> skipped) {
    std::vector<core::LoadNote> notes;
    // The count is information, not a degradation: a clean catalog must leave the degradation ledger empty.
    core::LoadNote summary; summary.code = "EAWR-GC-AI-PLANS"; summary.classification = core::LoadCategory::retail_accepts;
    summary.message = "Galactic AI plans: loaded " + std::to_string(loaded) + ", skipped " + std::to_string(skipped.size());
    notes.push_back(std::move(summary));
    for (const auto& reason : skipped) {
        core::LoadNote note; note.code = "EAWR-GC-AI-PLAN-SKIPPED";
        note.action = core::LoadAction::skipped_object; note.message = reason;
        notes.push_back(std::move(note));
    }
    return notes;
}
}
