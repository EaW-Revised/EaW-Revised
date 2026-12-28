// OPC-14 / R-FOG-03 script distance fog switch (apps/viewer/src/script_fog.hpp): engine-free contracts.
#include "script_fog.hpp"

#include <iostream>

int main() {
    int failures = 0;
    const auto check = [&](const eawr::platform::LivePresentationCall& call, const std::optional<bool> expected, const char* what) {
        if (eawr::viewer::script_fog_flag(call) == expected) return;
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    };
    check({1, "Enable_Fog", {"1"}}, true, "on");
    check({1, "Enable_Fog", {"0"}}, false, "off");
    check({1, "Enable_Fog", {}}, std::nullopt, "no word");
    check({1, "Enable_Fog", {"yes"}}, std::nullopt, "an unknown word");
    check({1, "Enable_Fog", {"0", "1"}}, std::nullopt, "too many words");
    check({1, "Weather_Audio_Pause", {"0"}}, std::nullopt, "another call");
    return failures == 0 ? 0 : 1;
}
