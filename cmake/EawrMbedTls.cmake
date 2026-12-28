include_guard(GLOBAL)
# Mbed TLS, fetched and built static: the relay TLS on Windows and macOS, and GameNetworkingSockets' crypto on macOS.
# Official complete release; the published checksum matches this pin. Static libraries inherit the caller's CRT choice
# and architecture. No OpenSSL install or Mbed TLS shared library is needed on a build host or a player's machine.
enable_language(C)
include(FetchContent)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(GEN_FILES OFF CACHE BOOL "" FORCE)
set(DISABLE_PACKAGE_CONFIG_AND_INSTALL ON CACHE BOOL "" FORCE)
FetchContent_Declare(eawr_mbedtls
    URL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.7/mbedtls-3.6.7.tar.bz2
    URL_HASH SHA256=a7e8bcbec0e6f761b4af24f25677626b35f762f68eef79c08677a363212d11f6
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(eawr_mbedtls)
set(EAWR_MBEDTLS_INCLUDE_DIR "${eawr_mbedtls_SOURCE_DIR}/include" CACHE INTERNAL "Mbed TLS public headers")
