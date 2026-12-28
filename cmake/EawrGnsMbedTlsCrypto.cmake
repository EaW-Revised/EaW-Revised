include_guard(GLOBAL)

# Carried patch for the pinned GameNetworkingSockets: a crypto backend on Mbed TLS (USE_CRYPTO=MbedTLS).
#
# Upstream offers OpenSSL, libsodium and BCrypt. BCrypt is Windows-only, macOS ships no OpenSSL headers and the Mac app
# may link only system libraries, and upstream refuses libsodium's AES-GCM on anything but x86. The Mbed TLS the relay
# TLS already fetches (cmake/EawrMbedTls.cmake) provides AES-GCM, SHA-256, MD5, SHA-1 and the HMACs; Curve25519 and
# Ed25519 stay on GNS's bundled donna code, as with BCrypt. The backend's code lives in cmake/gns/. Drop this file when
# upstream gains a backend that ships on macOS (docs/gns-transport.md, "Crypto backends").
#
# Applied after FetchContent_Populate, only where EawrGns.cmake selects MbedTLS. Every anchor must match exactly once,
# so a changed pin fails the configure loudly instead of silently building without the backend.
set(EAWR_GNS_MBEDTLS_CRYPTO_PATCH_ID "mbc1")

function(_eawr_gns_mbedtls_replace text_var file_label anchor replacement)
    set(_text "${${text_var}}")
    string(FIND "${_text}" "${anchor}" _first)
    string(FIND "${_text}" "${anchor}" _last REVERSE)
    if(_first EQUAL -1 OR NOT _first EQUAL _last)
        message(FATAL_ERROR "GNS Mbed TLS crypto patch: anchor in ${file_label} must match exactly once: ${anchor}\n"
            "The pinned GameNetworkingSockets changed; update or drop cmake/EawrGnsMbedTlsCrypto.cmake.")
    endif()
    string(REPLACE "${anchor}" "${replacement}" _text "${_text}")
    set(${text_var} "${_text}" PARENT_SCOPE)
endfunction()

function(eawr_gns_patch_mbedtls_crypto source_dir)
    set(_marker "EAWR-PATCH mbedtls-crypto")
    set(_root_path "${source_dir}/CMakeLists.txt")
    set(_src_path "${source_dir}/src/CMakeLists.txt")
    set(_hash_path "${source_dir}/src/external/ed25519-donna/ed25519-hash.h")
    foreach(_path "${_root_path}" "${_src_path}" "${_hash_path}")
        if(NOT EXISTS "${_path}")
            message(FATAL_ERROR "GNS Mbed TLS crypto patch: ${_path} is missing from the pinned GameNetworkingSockets")
        endif()
    endforeach()
    # The carried files are copied every configure, so an edit to them reaches a reused build tree.
    file(COPY_FILE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/gns/crypto_mbedtls.cpp" "${source_dir}/src/common/crypto_mbedtls.cpp"
        ONLY_IF_DIFFERENT)
    file(COPY_FILE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/gns/ed25519-hash-mbedtls.h"
        "${source_dir}/src/external/ed25519-donna/ed25519-hash-mbedtls.h" ONLY_IF_DIFFERENT)
    file(READ "${_root_path}" _root)
    file(READ "${_src_path}" _src)
    file(READ "${_hash_path}" _hash)
    string(FIND "${_root}" "${_marker}" _root_marked)
    string(FIND "${_src}" "${_marker}" _src_marked)
    string(FIND "${_hash}" "${_marker}" _hash_marked)
    if(NOT _root_marked EQUAL -1 AND NOT _src_marked EQUAL -1 AND NOT _hash_marked EQUAL -1)
        return()
    endif()
    if(NOT _root_marked EQUAL -1 OR NOT _src_marked EQUAL -1 OR NOT _hash_marked EQUAL -1)
        message(FATAL_ERROR "GNS Mbed TLS crypto patch: partly patched source; use pristine sources")
    endif()
    string(REPLACE "\r\n" "\n" _root "${_root}")
    string(REPLACE "\r\n" "\n" _src "${_src}")
    string(REPLACE "\r\n" "\n" _hash "${_hash}")

    _eawr_gns_mbedtls_replace(_root "CMakeLists.txt" "set(useCryptoOptions OpenSSL libsodium BCrypt)"
        "set(useCryptoOptions OpenSSL libsodium BCrypt MbedTLS) # ${_marker}")

    set(_backend [=[
# @MARKER@: AES/SHA/MD5/HMAC from Mbed TLS (EAWR_MBEDTLS_INCLUDE_DIR), curves and signatures from the bundled donna code.
if(USE_CRYPTO STREQUAL "MbedTLS")
	if(NOT EAWR_MBEDTLS_INCLUDE_DIR)
		message(FATAL_ERROR "USE_CRYPTO=MbedTLS needs EAWR_MBEDTLS_INCLUDE_DIR")
	endif()
	set(GNS_CRYPTO_DEFINES ${GNS_CRYPTO_DEFINES} VALVE_CRYPTO_MBEDTLS VALVE_CRYPTO_25519_DONNA ED25519_HASH_MBEDTLS)
	set(GNS_CRYPTO_SRCS ${GNS_CRYPTO_SRCS}
		"common/crypto_mbedtls.cpp"
		"common/crypto_25519_donna.cpp"
		"external/curve25519-donna/curve25519.c"
		"external/curve25519-donna/curve25519_VALVE_sse2.c"
		"external/ed25519-donna/ed25519_VALVE.c"
		"external/ed25519-donna/ed25519_VALVE_sse2.c"
		)
endif()

macro(check_submodule SUBMODULE_PATH TESTFILE)]=])
    string(REPLACE "@MARKER@" "${_marker}" _backend "${_backend}")
    _eawr_gns_mbedtls_replace(_src "src/CMakeLists.txt" "macro(check_submodule SUBMODULE_PATH TESTFILE)" "${_backend}")
    _eawr_gns_mbedtls_replace(_src "src/CMakeLists.txt" "function(gns_set_target_crypto_properties TGT)\n"
        "function(gns_set_target_crypto_properties TGT)\n\tif(USE_CRYPTO STREQUAL \"MbedTLS\")\n\t\ttarget_include_directories(\${TGT} SYSTEM PRIVATE \"\${EAWR_MBEDTLS_INCLUDE_DIR}\")\n\tendif()\n")

    _eawr_gns_mbedtls_replace(_hash "ed25519-hash.h" "#elif defined(ED25519_HASH_BCRYPT)"
        "#elif defined(ED25519_HASH_MBEDTLS) /* ${_marker} */\n#include \"ed25519-hash-mbedtls.h\"\n#elif defined(ED25519_HASH_BCRYPT)")

    file(WRITE "${_root_path}" "${_root}")
    file(WRITE "${_src_path}" "${_src}")
    file(WRITE "${_hash_path}" "${_hash}")
    message(STATUS "GameNetworkingSockets: carried Mbed TLS crypto backend patch (${EAWR_GNS_MBEDTLS_CRYPTO_PATCH_ID}) applied")
endfunction()
