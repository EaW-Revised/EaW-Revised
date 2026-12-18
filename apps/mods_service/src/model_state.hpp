#pragma once
#include "eawr/mods/conflicts.hpp"
#include "eawr/mods/content_digest.hpp"
#include "eawr/mods/discovery.hpp"
#include <memory>
#include <map>
#include <array>
#include <future>
#include <utility>
#include <vector>
#include <string>
namespace eawr::mods_service {
struct Page {
    std::string method;
    std::array<std::uint8_t, 32> digest{};
    std::size_t offset{};
};
struct ModelState {
    mods::steam::fs::path user_data;
    mods::steam::fs::path game_root;
    mods::steam::fs::path base_root;    // a split install's base game; empty: in the game root
    mods::steam::fs::path steam_root;   // the Steam installation whose patch a profile may use; empty: none known
    mods::steam::fs::path player_dir;
    mods::DiscoveryInput discovery;
    mods::Catalog catalog;
    bool discovered = false;
    // The main request thread owns catalog; the worker builds an independent replacement.
    std::future<mods::Catalog> startup_refresh;
    mods::steam::fs::path startup_test_gate; // set only by the explicit contract-test option
    std::string startup_cache_key;
    bool startup_update_ready = false;
    bool startup_catalog_active = false;
    bool startup_paging = false;
    // A persisted snapshot may be displayed but must never authorize a launch or a ready digest.
    bool startup_needs_fresh = false;
    std::map<std::string, Page> pages;
    // The last decoded .dat of copy.strings, so its pages do not decode it again.
    std::string conflict_question; // conflicts.page: the question conflict_items answers
    std::vector<mods::ConflictItem> conflict_items;
    std::string strings_id;
    std::vector<std::pair<std::string, std::string>> strings;
    std::size_t sequence = 0;
    // Content digests (protocol 1.14): created on first use under <user data>/mods/cache/content.
    std::shared_ptr<mods::ContentDigests> digests;
    ModelState();
};
// What the helper process needs to find this profile's game files: a split install's base game, and the Steam game
// when the profile plays with Steam's patch.
[[nodiscard]] std::vector<mods::steam::fs::path> game_file_arguments(const ModelState& model, const mods::Profile& profile);
}
