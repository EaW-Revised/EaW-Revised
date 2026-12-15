#pragma once
#include "methods.hpp"
#include <initializer_list>
namespace eawr::mods_service {
// Blocks on the startup refresh (or retries a failed walk); fails closed if no complete walk is available.
std::optional<Reply> require_fresh_catalog(Service&);
// The built-in Revised layer's folder when the game would mount it (enabled and installed), else empty.
std::filesystem::path revised_layer_root(const ModelState&);
// Discovers again at once, after the service itself added a mod folder.
void rescan_catalog(Service&);
std::filesystem::path user_data_folder(const std::filesystem::path&, std::initializer_list<const char*>);
Reply method_settings_set_builtin_layer(Service&, const mods::steam::JsonValue&);
Reply method_game_find(Service&, const mods::steam::JsonValue&);
Reply method_mods_discover(Service&, const mods::steam::JsonValue&);
Reply method_mods_startup(Service&, const mods::steam::JsonValue&);
Reply method_mods_changes(Service&, const mods::steam::JsonValue&);
Reply method_chain_check(Service&, const mods::steam::JsonValue&);
Reply method_chain_resolve(Service&, const mods::steam::JsonValue&);
Reply method_profile_list(Service&, const mods::steam::JsonValue&);
Reply method_profile_load(Service&, const mods::steam::JsonValue&);
Reply method_profile_locks(Service&, const mods::steam::JsonValue&);
Reply method_profile_save(Service&, const mods::steam::JsonValue&);
Reply method_profile_delete(Service&, const mods::steam::JsonValue&);
}
