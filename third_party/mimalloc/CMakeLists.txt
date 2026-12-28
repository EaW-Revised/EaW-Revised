# mimalloc as one static library. src/static.c includes every other source file. Upstream builds it as C++ with MSVC and
# clang-cl; the public functions keep C linkage.
add_library(eawr_mimalloc STATIC src/static.c)
set_source_files_properties(src/static.c PROPERTIES LANGUAGE CXX)
target_compile_features(eawr_mimalloc PRIVATE cxx_std_20)
target_include_directories(eawr_mimalloc PRIVATE include src)
target_include_directories(eawr_mimalloc SYSTEM INTERFACE include)
target_compile_definitions(eawr_mimalloc PRIVATE MI_STATIC_LIB MI_BUILD_RELEASE)
if(MSVC)
    target_compile_options(eawr_mimalloc PRIVATE /Zc:__cplusplus)
endif()
set_target_properties(eawr_mimalloc PROPERTIES POSITION_INDEPENDENT_CODE ON)
