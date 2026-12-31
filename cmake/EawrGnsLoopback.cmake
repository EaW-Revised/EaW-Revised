include_guard(GLOBAL)

# Carried patch for the pinned GameNetworkingSockets low-level sockets (#14094).
#
# The native ICE client opens one UDP socket on every network address of the machine. On Windows a packet from another
# machine to such a socket raises the firewall prompt, once per executable path, so every lab run from a new folder left a
# prompt on the test host's desktop. With EAWR_NET_LOOPBACK=1 (src/net/platform_socket.hpp loopback_only()) the machine's
# only address is 127.0.0.1, and it counts as a LAN address, so processes on one machine still find each other. Without
# the variable nothing changes. A relay on another machine cannot be reached from 127.0.0.1: relay-only runs need a relay
# on this one.
#
# It has its own file, marker and id, so it applies to a warm tree that already holds the other patches. The anchors
# must match exactly once: a changed pin fails the configure.
set(EAWR_GNS_LOOPBACK_PATCH_ID "lo1")

include("${CMAKE_CURRENT_LIST_DIR}/EawrGnsTurnPermissionRefresh.cmake") # _eawr_gns_replace_anchor

function(eawr_gns_patch_loopback source_dir)
    set(_cpp_path "${source_dir}/src/steamnetworkingsockets/clientlib/steamnetworkingsockets_socketthread.cpp")
    if(NOT EXISTS "${_cpp_path}")
        message(FATAL_ERROR "GNS loopback patch: ${_cpp_path} is missing from the pinned GameNetworkingSockets")
    endif()
    file(READ "${_cpp_path}" _cpp)
    set(_marker "EAWR-PATCH loopback")
    string(FIND "${_cpp}" "${_marker}" _marked)
    if(NOT _marked EQUAL -1)
        return()
    endif()

    # Single-line anchors only: a fetched source with CRLF line endings must match them too.
    string(CONCAT _switch
        "// ${_marker}: read once; the process environment is set before the game starts.\n"
        "static bool EawrLoopbackOnly()\n"
        "{\n"
        "\tstatic const bool s_bLoopbackOnly = []() {\n"
        "\t\tconst char *pszValue = getenv( \"EAWR_NET_LOOPBACK\" );\n"
        "\t\treturn pszValue && pszValue[0] == '1' && pszValue[1] == '\\0';\n"
        "\t}();\n"
        "\treturn s_bLoopbackOnly;\n"
        "}\n\n"
        "int ClassifyIP( const CIPAddress &ip )")
    _eawr_gns_replace_anchor(_cpp "socketthread.cpp" "int ClassifyIP( const CIPAddress &ip )" "${_switch}" 1)

    string(CONCAT _classify
        "return k_nIPClassify_IPv4 | ( EawrLoopbackOnly() ? k_nIPClassify_LAN : k_nIPClassify_Localhost ); // ${_marker}")
    _eawr_gns_replace_anchor(_cpp "socketthread.cpp"
        "return k_nIPClassify_IPv4 | k_nIPClassify_Localhost;" "${_classify}" 1)

    string(CONCAT _addresses
        "static bool EawrGetMachineAddresses( CUtlVector<LocalAddress_t> *pAddrs );\n"
        "bool GetLocalAddresses( CUtlVector<LocalAddress_t> *pAddrs )\n"
        "{\n"
        "\tif ( EawrLoopbackOnly() ) // ${_marker}\n"
        "\t{\n"
        "\t\tif ( pAddrs == nullptr )\n"
        "\t\t\treturn false;\n"
        "\t\tLocalAddress_t &entry = *pAddrs->AddToTailGetPtr();\n"
        "\t\tentry.m_addr.SetIPv4( 0x7f000001, 0 );\n"
        "\t\tentry.m_nPrefixLen = 8;\n"
        "\t\treturn true;\n"
        "\t}\n"
        "\treturn EawrGetMachineAddresses( pAddrs );\n"
        "}\n\n"
        "static bool EawrGetMachineAddresses( CUtlVector<LocalAddress_t> *pAddrs )")
    _eawr_gns_replace_anchor(_cpp "socketthread.cpp"
        "bool GetLocalAddresses( CUtlVector<LocalAddress_t> *pAddrs )" "${_addresses}" 1)

    file(WRITE "${_cpp_path}" "${_cpp}")
    message(STATUS "GameNetworkingSockets: carried loopback patch (${EAWR_GNS_LOOPBACK_PATCH_ID}) applied")
endfunction()
