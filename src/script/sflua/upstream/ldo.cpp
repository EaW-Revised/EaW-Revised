// Upstream Lua 5.0.2 src/ldo.c, unmodified, compiled for the authoritative profile.
// luaD_throw is renamed here so that the sandbox notes where an error was
// raised while the failing frames still stand, for the host's logs
// (sflua_sandbox.cpp). Scripts see no difference.
#include "sflua_upstream.hpp"

#define luaD_throw luaD_throw_upstream
EAWR_SFLUA_BEGIN
#include "ldo.c"
EAWR_SFLUA_END
#undef luaD_throw

EAWR_SFLUA_BEGIN
void sandbox_before_throw(lua_State* L, int errcode);

void luaD_throw(lua_State* L, int errcode) {
    sandbox_before_throw(L, errcode);
    luaD_throw_upstream(L, errcode);
}
EAWR_SFLUA_END
