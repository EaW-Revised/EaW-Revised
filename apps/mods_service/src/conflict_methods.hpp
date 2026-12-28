#pragma once
// The load order view, copy contents and "Edit as patch" (docs/mods-service-protocol.md, 1.18).
#include "methods.hpp"

namespace eawr::mods_service {

Reply method_conflicts_overview(Service&, const mods::steam::JsonValue&);
Reply method_conflicts_page(Service&, const mods::steam::JsonValue&);
Reply method_copy_list(Service&, const mods::steam::JsonValue&);
Reply method_copy_read(Service&, const mods::steam::JsonValue&);
Reply method_copy_strings(Service&, const mods::steam::JsonValue&);
Reply method_patch_copy(Service&, const mods::steam::JsonValue&);
Reply method_patches_save(Service&, const mods::steam::JsonValue&); // docs/submod-patches.md, 1.20

} // namespace eawr::mods_service
