// eawr_bink_helper.exe: the film player's own process in a source tree and on the graphics hosts. An installed game uses EAWR.exe for it
// (docs/behaviour/shader-helper.md, SHP-15).
#include "serve.hpp"

int wmain(int argc, wchar_t** argv) {
    return argc == 5 ? eawr::bink_helper::serve(argv[1], argv[2], argv[3], argv[4]) : 2;
}
