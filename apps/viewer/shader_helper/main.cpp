// eawr_shader_helper.exe: the shader translator's own process in a source tree and on the graphics hosts. An installed game uses
// EAWR.exe for it (docs/behaviour/shader-helper.md, SHP-10).
#include "serve.hpp"
#if EAWR_CRASH_WRITER_DEFAULT_PROCESS
#include "../src/crash_writer.hpp"
#endif
#include <string_view>

int wmain(int argc, wchar_t** argv) {
#if EAWR_CRASH_WRITER_DEFAULT_PROCESS
    if (argc == 5 && std::wstring_view(argv[4]) == L"crash") return eawr::crash::serve(argv[1], argv[2], argv[3]);
#endif
    return argc == 5 ? eawr::shader_helper::serve(argv[1], argv[2], argv[3], argv[4]) : 2;
}
