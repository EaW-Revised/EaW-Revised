#include "eawr/script/authoritative/tray_api.hpp"

namespace eawr::script::authoritative {

Binding tray_noop_binding(const std::string_view name) {
    return [message = std::string(name) + " does nothing here: only a galactic story script reaches the build tray",
               notes = std::make_shared<TrayNotes>()](BindingContext& context, const ValueList&) {
        notes->say(context, message);
        return core::Result<ValueList>::success({});
    };
}

} // namespace eawr::script::authoritative
