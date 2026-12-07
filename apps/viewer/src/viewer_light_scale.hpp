#pragma once

#include "eawr/presentation/lighting/lighting.hpp"
#include <cstdio>

namespace eawr::presentation::godot_backend {
inline lighting::LightScale viewer_light_scale(const vfs::Vfs& files) {
    auto loaded = lighting::load_light_scale(files);
    if (!loaded.error.empty()) std::fprintf(stderr, "EAWR-LIGHT-0101: %s\n", loaded.error.c_str());
    return loaded.value;
}
}
