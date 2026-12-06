enable_language(C)
add_library(eawr_save_zlib STATIC
    adler32.c compress.c crc32.c deflate.c inffast.c inflate.c inftrees.c trees.c uncompr.c zutil.c)
target_compile_definitions(eawr_save_zlib PRIVATE Z_PREFIX)
set_target_properties(eawr_save_zlib PROPERTIES POSITION_INDEPENDENT_CODE ON)
