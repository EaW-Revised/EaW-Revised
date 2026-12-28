include_guard(GLOBAL)

# Carried patch for the pinned GameNetworkingSockets native ICE client (#7532).
#
# k_nSteamNetworkingConfig_P2P_Transport_ICE_Enable_Relay limits which candidates a peer gathers and advertises, but
# upstream still pairs the local host socket with every address the other peer advertises, and answers a check that
# reaches that socket. The other peer reads the sender's own address from such a packet, and the pair even connects
# directly, although this player asked for relay-only ("Hide my IP"). With the patch a session that may only use relay
# candidates sends connectivity checks from its relay candidate alone and ignores a check that did not come through its
# relay, so no packet travels from its own address to the peer.
#
# It has its own file, marker and id, so it applies to a warm tree that already holds the TURN patches. The anchors
# must match exactly once: a changed pin fails the configure. Drop this file when a pin bump honours the mask upstream.
set(EAWR_GNS_RELAY_ONLY_PATCH_ID "ro1")

include("${CMAKE_CURRENT_LIST_DIR}/EawrGnsTurnPermissionRefresh.cmake") # _eawr_gns_replace_anchor

function(eawr_gns_patch_relay_only source_dir)
    set(_cpp_path "${source_dir}/src/steamnetworkingsockets/clientlib/steamnetworkingsockets_ice_client.cpp")
    if(NOT EXISTS "${_cpp_path}")
        message(FATAL_ERROR "GNS relay-only patch: ${_cpp_path} is missing from the pinned GameNetworkingSockets")
    endif()
    file(READ "${_cpp_path}" _cpp)
    set(_marker "EAWR-PATCH relay-only")
    string(FIND "${_cpp}" "${_marker}" _marked)
    if(NOT _marked EQUAL -1)
        return()
    endif()

    # Single-line anchors only: a fetched source with CRLF line endings must match them too.
    string(CONCAT _pairs
        "// ${_marker}: a host pair would show our own address to the peer.\n"
        "            if ( m_nPermittedCandidateTypes & ~k_EICECandidate_Any_Relay )\n"
        "                localCandidates[nLocalCandidates++] = { pIntf.get(), {} };")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "localCandidates[nLocalCandidates++] = { pIntf.get(), {} };" "${_pairs}" 1)

    string(CONCAT _incoming
        "// ${_marker}: neither answer nor pair a check that reached our own address instead of our relay.\n"
        "    if ( !pAddrRelay && !( m_nPermittedCandidateTypes & ~k_EICECandidate_Any_Relay ) )\n"
        "        return;\n"
        "\n"
        "    // Parse attributes and verify message integrity.")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "// Parse attributes and verify message integrity." "${_incoming}" 1)

    file(WRITE "${_cpp_path}" "${_cpp}")
    message(STATUS "GameNetworkingSockets: carried relay-only patch (${EAWR_GNS_RELAY_ONLY_PATCH_ID}) applied")
endfunction()
