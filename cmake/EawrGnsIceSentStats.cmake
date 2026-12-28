include_guard(GLOBAL)

# Carried patch for the pinned GameNetworkingSockets native ICE transport (#7474).
#
# The plain UDP and the WebRTC ICE transports count every packet they send in the connection's end-to-end statistics.
# The native ICE transport, which carries every online match, counts only what it receives, so
# m_flOutPacketsPerSec/m_flOutBytesPerSec stay 0 there and the "gns-stats" line showed out_pps=0 beside a healthy
# inbound rate. The patch counts each packet the ICE session accepted for sending, as the WebRTC transport does.
#
# It has its own file, marker and id, so it applies to a warm tree that already holds the TURN patches. The anchors
# must match exactly once: a changed pin fails the configure. Drop this file when a pin bump counts them upstream.
set(EAWR_GNS_ICE_SENT_STATS_PATCH_ID "iss1")

include("${CMAKE_CURRENT_LIST_DIR}/EawrGnsTurnPermissionRefresh.cmake") # _eawr_gns_replace_anchor

function(eawr_gns_patch_ice_sent_stats source_dir)
    set(_cpp_path "${source_dir}/src/steamnetworkingsockets/clientlib/steamnetworkingsockets_ice_client.cpp")
    if(NOT EXISTS "${_cpp_path}")
        message(FATAL_ERROR "GNS ICE sent-stats patch: ${_cpp_path} is missing from the pinned GameNetworkingSockets")
    endif()
    file(READ "${_cpp_path}" _cpp)
    set(_marker "EAWR-PATCH ice-sent-stats")
    string(FIND "${_cpp}" "${_marker}" _marked)
    if(NOT _marked EQUAL -1)
        return()
    endif()

    # Single-line anchors only: a fetched source with CRLF line endings must match them too.
    string(CONCAT _single
        "// ${_marker}: count what was sent, as the UDP and WebRTC transports do.\n"
        "\tif ( !m_pICESession->SendPacketGather( 1, &temp, cbPkt ) )\n"
        "\t\treturn false;\n"
        "\tm_connection.m_statsEndToEnd.TrackSentPacket( cbPkt );\n"
        "\treturn true;")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "return m_pICESession->SendPacketGather( 1, &temp, cbPkt );" "${_single}" 1)
    string(CONCAT _gather
        "// ${_marker}\n"
        "\tif ( !m_pICESession->SendPacketGather( nChunks, pChunks, cbSendTotal ) )\n"
        "\t\treturn false;\n"
        "\tm_connection.m_statsEndToEnd.TrackSentPacket( cbSendTotal );\n"
        "\treturn true;")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "return m_pICESession->SendPacketGather( nChunks,pChunks, cbSendTotal );" "${_gather}" 1)

    file(WRITE "${_cpp_path}" "${_cpp}")
    message(STATUS "GameNetworkingSockets: carried ICE sent-packet statistics patch (${EAWR_GNS_ICE_SENT_STATS_PATCH_ID}) applied")
endfunction()
