include_guard(GLOBAL)

# Carried patch for the pinned GameNetworkingSockets native ICE client (#3912).
#
# Upstream's TURN maintenance (steamnetworkingsockets_ice_client.cpp, Think_TURNMaintenance) refreshes the allocation
# at half its lifetime but sends CreatePermission only when the set of permitted peer addresses changes. RFC 5766 gives
# a permission a fixed five-minute lifetime, so about 300 s after the first remote candidate a relayed connection stops
# forwarding in BOTH directions while GNS still reports Connected (the connection timeout is minutes). The patch re-sends
# CreatePermission for each permitted IP independently every min(120 s, allocation lifetime / 2), so a denied candidate
# cannot poison another IP's refresh. A short server lifetime exercises it. It also repeats a Refresh or CreatePermission
# that the server answers with an error
# carrying a fresh nonce (438 Stale Nonce, 401): upstream treats any reply with a header as success, so one stale nonce
# ended the refresh chain and the allocation lapsed after its lifetime. Upstream master (d534c19a, 2026-10-02) has no
# fix; drop this file when a pin bump contains one (docs/gns-transport.md, "TURN permission refresh").
#
# Applied after FetchContent_Populate. Every anchor must match exactly the expected number of times, so a changed pin
# fails the configure loudly instead of silently running unpatched.
set(EAWR_GNS_TURN_PERMISSION_PATCH_ID "tpr8")

function(_eawr_gns_count_occurrences text needle out_var)
    string(LENGTH "${needle}" _needle_length)
    set(_rest "${text}")
    set(_count 0)
    while(TRUE)
        string(FIND "${_rest}" "${needle}" _position)
        if(_position EQUAL -1)
            break()
        endif()
        math(EXPR _count "${_count} + 1")
        math(EXPR _next "${_position} + ${_needle_length}")
        string(SUBSTRING "${_rest}" ${_next} -1 _rest)
    endwhile()
    set(${out_var} ${_count} PARENT_SCOPE)
endfunction()

# A server may reject any one candidate (CGNAT, a reserved range, or its own IP). A bundled request fails in its
# entirety, so keep each address's successful refresh and retry deadline independent. Apply after diagnostics so
# this upgrades warm tpr3 sources as well as pristine ones, without changing the upstream candidate/LAN policy.
function(eawr_gns_patch_turn_permission_isolation source_dir)
    set(_directory "${source_dir}/src/steamnetworkingsockets/clientlib")
    set(_cpp_path "${_directory}/steamnetworkingsockets_ice_client.cpp")
    set(_hdr_path "${_directory}/steamnetworkingsockets_ice_client.h")
    file(READ "${_cpp_path}" _cpp)
    file(READ "${_hdr_path}" _hdr)
    string(REPLACE "\r\n" "\n" _cpp "${_cpp}")
    string(REPLACE "\r\n" "\n" _hdr "${_hdr}")
    set(_marker "EAWR-PATCH turn-permission-isolation")
    string(FIND "${_cpp}" "${_marker}" _cpp_marked)
    string(FIND "${_hdr}" "${_marker}" _hdr_marked)
    if(NOT _cpp_marked EQUAL -1 AND NOT _hdr_marked EQUAL -1)
        # As for the refresh patch below: EawrGns.cmake has already discarded a fetched source of an older revision.
        string(FIND "${_cpp}" "usecEawrPermissionRetry" _has_timeout_retry)
        if(_has_timeout_retry EQUAL -1)
            message(FATAL_ERROR "GNS TURN permission isolation patch: ${source_dir} was patched by an older revision of "
                "cmake/EawrGnsTurnPermissionRefresh.cmake; use a pristine GameNetworkingSockets source directory")
        endif()
        return()
    endif()
    if(NOT _cpp_marked EQUAL -1 OR NOT _hdr_marked EQUAL -1)
        message(FATAL_ERROR "GNS TURN permission isolation patch: partly patched source; use pristine sources")
    endif()

    # The refresh patch's single deadline and upstream's list revisions are replaced by the per-IP deadlines: drop them.
    set(_deadline "SteamNetworkingMicroseconds m_usecPermissionRefreshAfter = 0;\n        ")
    _eawr_gns_replace_anchor(_hdr "ice_client.h" "${_deadline}" "" 1)
    set(_revision [=[        // Revision of the session's permitted-IP list that we last sent CreatePermission for.
        // When less than the session's m_nTURNPermissionRevision[v4/v6] for our family, a
        // new CreatePermission sweep is needed.
        int m_nTURNPermissionRevision = 0;
]=])
    _eawr_gns_replace_anchor(_hdr "ice_client.h" "${_revision}" "" 1)
    set(_fields [=[SteamNetworkingMicroseconds m_usecPermissionRefreshEvery = 120000000;
        // EAWR-PATCH turn-permission-isolation: append-only session IP list, independent per-allocation deadlines.
        std_vector<SteamNetworkingMicroseconds> m_vecEawrPermissionAfter;]=])
    _eawr_gns_replace_anchor(_hdr "ice_client.h"
        "SteamNetworkingMicroseconds m_usecPermissionRefreshEvery = 120000000;" "${_fields}" 1)
    set(_request_field [=[// EAWR-PATCH turn-permission-isolation: the permitted IP a CreatePermission request is for.
        int m_nEawrPermissionIndex = -1;]=])
    set(_request_revision [=[// For TURN CreatePermission requests, the revision number of our permissions list in this request.
        // Not used for other request types
        int m_nTURNPermissionRevision;]=])
    _eawr_gns_replace_anchor(_hdr "ice_client.h" "${_request_revision}" "${_request_field}" 1)

    # Replace only the old permission scheduling gate; allocation maintenance retains priority.
    set(_old_gate [=[        int nSessionRevision = bIsIPv4 ? m_nTURNPermissionRevisionIPv4 : m_nTURNPermissionRevisionIPv6;

        // EAWR-PATCH turn-permission-refresh: a due refresh makes the whole permitted list stale again.
        if ( pIntf->m_usecPermissionRefreshAfter != 0 && usecNow >= pIntf->m_usecPermissionRefreshAfter )
        {
            pIntf->m_usecPermissionRefreshAfter = 0;
            pIntf->m_nTURNPermissionRevision = 0;
        }
        if ( pIntf->m_nTURNPermissionRevision >= nSessionRevision || vecPermitted.empty() )
            continue;]=])
    set(_new_gate [=[        // EAWR-PATCH turn-permission-isolation: a denied IP must never poison another IP's permission.
        pIntf->m_vecEawrPermissionAfter.resize( vecPermitted.size(), 0 );
        // Take the longest-waiting IP, so one that keeps timing out cannot hold the only request slot.
        int nPeerIndex = 0;
        for ( int i = 1; i < len( vecPermitted ); ++i )
            if ( pIntf->m_vecEawrPermissionAfter[i] < pIntf->m_vecEawrPermissionAfter[nPeerIndex] )
                nPeerIndex = i;
        if ( vecPermitted.empty() || pIntf->m_vecEawrPermissionAfter[nPeerIndex] > usecNow )
            continue;]=])
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp" "${_old_gate}" "${_new_gate}" 1)
    set(_old_loop [=[        for ( const CIPAddress &addr : vecPermitted )
        {
            if ( nPeerAttrs >= k_nMaxPeers )
                break;]=])
    set(_new_loop [=[        {
            const CIPAddress &addr = vecPermitted[nPeerIndex];]=])
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp" "${_old_loop}" "${_new_loop}" 1)
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp" "const int k_nMaxPeers = 10;" "const int k_nMaxPeers = 1;" 1)
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp" "const int k_nMaxAuthAttrs = 13; // k_nMaxPeers + 3"
        "const int k_nMaxAuthAttrs = 4; // one peer + 3 auth attributes" 1)
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "// k_nMaxPeers is 10, and we have 10 slots; bump is safe because we stop at k_nMaxPeers earlier."
        "// Each request carries exactly one peer IP, followed by three auth attributes." 1)
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "pRequest->m_nTURNPermissionRevision = nSessionRevision;"
        "pRequest->m_nEawrPermissionIndex = nPeerIndex;" 1)
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "pIntf->m_nTURNPermissionRevision = 0;\n    // Leave m_bRelayFailed"
        "pIntf->m_vecEawrPermissionAfter.clear();\n    // Leave m_bRelayFailed" 1)

    # The old callback falsely advanced its success state for a non-auth error such as 403. Replace it as a unit:
    # each reply belongs to one IP, auth challenges retry immediately, a refusal retries after 30 s and a timeout after 2 s.
    # A timeout has already used the whole retransmit chain (about 5.3 s) and says nothing about the address, so waiting
    # 30 s more outlasted the ICE checks that need the permission when the loss fell on the first request.
    set(_callback_start "void CSteamNetworkingICESession::STUNRequestCallback_CreatePermission( const RecvSTUNPktInfo_t &info )")
    set(_callback_end "void CSteamNetworkingICESession::STUNRequestCallback_ServerReflexiveCandidate(")
    _eawr_gns_count_occurrences("${_cpp}" "${_callback_start}" _starts)
    _eawr_gns_count_occurrences("${_cpp}" "${_callback_end}" _ends)
    if(NOT _starts EQUAL 1 OR NOT _ends EQUAL 1)
        message(FATAL_ERROR "GNS TURN permission isolation patch: callback boundaries changed")
    endif()
    string(FIND "${_cpp}" "${_callback_start}" _start)
    string(FIND "${_cpp}" "${_callback_end}" _end)
    math(EXPR _length "${_end} - ${_start}")
    string(SUBSTRING "${_cpp}" ${_start} ${_length} _old_callback)
    set(_callback [=[void CSteamNetworkingICESession::STUNRequestCallback_CreatePermission( const RecvSTUNPktInfo_t &info )
{
    ICESessionInterface * const pIntf = info.m_pRequest->m_pInterface;
    pIntf->m_pPendingSTUNRequest = nullptr;
    const int nPeerIndex = info.m_pRequest->m_nEawrPermissionIndex;
    Assert( nPeerIndex >= 0 && nPeerIndex < len( pIntf->m_vecEawrPermissionAfter ) );
    const int nReply = info.m_pHeader != nullptr ? EawrTURNErrorReply( pIntf, info ) : 2;
    const bool bTimeout = info.m_pHeader == nullptr;
    const SteamNetworkingMicroseconds usecEawrPermissionRetry = bTimeout ? 2000000 : 30000000;
    pIntf->m_vecEawrPermissionAfter[nPeerIndex] = info.m_usecNow
        + ( nReply == 0 ? pIntf->m_usecPermissionRefreshEvery : nReply == 1 ? 0 : usecEawrPermissionRetry );
    if ( nReply == 2 )
    {
        const bool bActiveRelay = m_pSelectedCandidatePair != nullptr
            && m_pSelectedCandidatePair->m_localCandidate.IsRelay()
            && m_pSelectedCandidatePair->m_localCandidate.m_pInterface == pIntf
            && static_cast<const CIPAddress &>( m_pSelectedCandidatePair->m_remoteCandidate.m_addr )
                == ( pIntf->m_boundAddr.GetType() == k_EIPTypeV4 ? m_vecTURNPermittedIPv4 : m_vecTURNPermittedIPv6 )[nPeerIndex];
        SpewWarning( "ICE: TURN CreatePermission failed%s for peer IP %d (%s); retry in %d s, other permissions continue\n",
            bActiveRelay ? " for ACTIVE RELAY" : "", nPeerIndex,
            bTimeout ? "timeout" : "server refusal", (int)( usecEawrPermissionRetry / 1000000 ) );
    }
}

]=])
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp" "${_old_callback}" "${_callback}" 1)
    file(WRITE "${_cpp_path}" "${_cpp}")
    file(WRITE "${_hdr_path}" "${_hdr}")
    message(STATUS "GameNetworkingSockets: carried per-IP TURN permission isolation patch applied")
endfunction()

function(_eawr_gns_replace_anchor text_var file_label anchor replacement expected_count)
    set(_text "${${text_var}}")
    _eawr_gns_count_occurrences("${_text}" "${anchor}" _found)
    if(NOT _found EQUAL ${expected_count})
        message(FATAL_ERROR "GNS TURN permission patch: anchor in ${file_label} matched ${_found} time(s), expected "
            "${expected_count}: ${anchor}\nThe pinned GameNetworkingSockets changed; re-check the upstream TURN "
            "permission refresh and update or drop cmake/EawrGnsTurnPermissionRefresh.cmake.")
    endif()
    string(REPLACE "${anchor}" "${replacement}" _text "${_text}")
    set(${text_var} "${_text}" PARENT_SCOPE)
endfunction()

# A warm build tree keeps the fetched source (and the FetchContent stamps that say it was extracted) across configures,
# and the patch below marks its work with a marker that is the same in every revision. A source patched by an older
# revision (tpr1 had no TURN error helper) would otherwise stay on the old behaviour while the build prefix names the new
# id, or, once that is detected, fail every configure until someone cleans the tree. Called before the source is
# populated: when the source holds a complete patch of an older revision, remove it and the extract stamps, so the
# populate step extracts the cached archive again and the patches apply to a pristine tree. Anything else (a pristine
# source, the current revision, a partial patch) is left alone; the patch function still fails loudly on a partial one.
function(eawr_gns_discard_outdated_patched_source source_dir stamp_dir)
    set(_cpp_path "${source_dir}/src/steamnetworkingsockets/clientlib/steamnetworkingsockets_ice_client.cpp")
    set(_hdr_path "${source_dir}/src/steamnetworkingsockets/clientlib/steamnetworkingsockets_ice_client.h")
    if(NOT EXISTS "${_cpp_path}" OR NOT EXISTS "${_hdr_path}")
        return()
    endif()
    file(READ "${_cpp_path}" _cpp)
    file(READ "${_hdr_path}" _hdr)
    set(_marker "EAWR-PATCH turn-permission-refresh")
    string(FIND "${_cpp}" "${_marker}" _cpp_marked)
    string(FIND "${_hdr}" "${_marker}" _hdr_marked)
    string(FIND "${_cpp}" "EawrTURNErrorReply" _has_error_helper)
    # tpr4 isolated the permissions but gave a timeout the refusal's 30 s retry. A source without isolation (tpr3) is
    # upgraded in place.
    string(FIND "${_cpp}" "EAWR-PATCH turn-permission-isolation" _isolated)
    string(FIND "${_cpp}" "usecEawrPermissionRetry" _has_timeout_retry)
    set(_current TRUE)
    if(_has_error_helper EQUAL -1 OR (NOT _isolated EQUAL -1 AND _has_timeout_retry EQUAL -1))
        set(_current FALSE)
    endif()
    if(_cpp_marked EQUAL -1 OR _hdr_marked EQUAL -1 OR _current)
        return()
    endif()
    message(STATUS "GameNetworkingSockets: ${source_dir} was patched by an older revision of the TURN permission "
        "patch; extracting a pristine source again")
    file(REMOVE_RECURSE "${source_dir}" "${stamp_dir}")
endfunction()

function(eawr_gns_patch_turn_permission_refresh source_dir)
    set(_directory "${source_dir}/src/steamnetworkingsockets/clientlib")
    set(_cpp_path "${_directory}/steamnetworkingsockets_ice_client.cpp")
    set(_hdr_path "${_directory}/steamnetworkingsockets_ice_client.h")
    foreach(_path "${_cpp_path}" "${_hdr_path}")
        if(NOT EXISTS "${_path}")
            message(FATAL_ERROR "GNS TURN permission patch: ${_path} is missing from the pinned GameNetworkingSockets")
        endif()
    endforeach()
    file(READ "${_cpp_path}" _cpp)
    file(READ "${_hdr_path}" _hdr)
    set(_marker "EAWR-PATCH turn-permission-refresh")
    string(FIND "${_cpp}" "${_marker}" _cpp_marked)
    string(FIND "${_hdr}" "${_marker}" _hdr_marked)
    if(NOT _cpp_marked EQUAL -1 AND NOT _hdr_marked EQUAL -1)
        # The marker is the same in every revision of this patch: a source patched by an older one (tpr1 had no error
        # helper) would silently stay on the old behaviour while the build prefix names the new id.
        # EawrGns.cmake discards such a source before it is populated, so seeing one here means the source directory
        # was supplied from outside (FETCHCONTENT_SOURCE_DIR_EAWR_GNS_SOURCE) and cannot be replaced by us.
        string(FIND "${_cpp}" "EawrTURNErrorReply" _has_error_helper)
        if(_has_error_helper EQUAL -1)
            message(FATAL_ERROR "GNS TURN permission patch: ${source_dir} was patched by an older revision of "
                "cmake/EawrGnsTurnPermissionRefresh.cmake; use a pristine GameNetworkingSockets source directory")
        endif()
        return()
    endif()
    if(NOT _cpp_marked EQUAL -1 OR NOT _hdr_marked EQUAL -1)
        message(FATAL_ERROR "GNS TURN permission patch: ${source_dir} is only partly patched; delete the fetched "
            "GameNetworkingSockets source directory and configure again")
    endif()

    # The replacement texts are built with explicit \n escapes: a CRLF checkout of this file must not put CR into the
    # LF-only GNS sources.
    string(CONCAT _hdr_fields
        "int m_nTURNPermissionRevision = 0;\n"
        "\n"
        "        // ${_marker}: CreatePermission is repeated while the connection lives, because the server drops\n"
        "        // a permission 300 s after it was last created or refreshed (RFC 5766, section 8).\n"
        "        SteamNetworkingMicroseconds m_usecPermissionRefreshAfter = 0;\n"
        "        SteamNetworkingMicroseconds m_usecPermissionRefreshEvery = 120000000;\n"
        "        // ${_marker}: consecutive error replies answered by adopting the nonce they carried.\n"
        "        int m_nEawrTURNAuthRetries = 0;")
    _eawr_gns_replace_anchor(_hdr "ice_client.h" "int m_nTURNPermissionRevision = 0;" "${_hdr_fields}" 1)

    string(CONCAT _declaration
        "void STUNRequestCallback_CreatePermission( const RecvSTUNPktInfo_t &info );\n"
        "        // ${_marker}: 0 = success reply, 1 = error reply with a new nonce adopted (send again), 2 = other error.\n"
        "        int EawrTURNErrorReply( ICESessionInterface *pIntf, const RecvSTUNPktInfo_t &info );")
    _eawr_gns_replace_anchor(_hdr "ice_client.h"
        "void STUNRequestCallback_CreatePermission( const RecvSTUNPktInfo_t &info );" "${_declaration}" 1)

    # Both the Allocate and the Refresh response carry the allocation lifetime; derive the permission cadence from it.
    string(CONCAT _cadence
        "pIntf->m_usecRefreshAfter = info.m_usecNow + usecLifetime / 2;\n"
        "        {\n"
        "            // ${_marker}\n"
        "            SteamNetworkingMicroseconds usecEvery = usecLifetime / 2;\n"
        "            if ( usecEvery > 120000000 ) usecEvery = 120000000;\n"
        "            if ( usecEvery < 1000000 ) usecEvery = 1000000;\n"
        "            pIntf->m_usecPermissionRefreshEvery = usecEvery;\n"
        "        }")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "pIntf->m_usecRefreshAfter = info.m_usecNow + usecLifetime / 2;" "${_cadence}" 2)

    string(CONCAT _due
        "// ${_marker}: a due refresh makes the whole permitted list stale again.\n"
        "        if ( pIntf->m_usecPermissionRefreshAfter != 0 && usecNow >= pIntf->m_usecPermissionRefreshAfter )\n"
        "        {\n"
        "            pIntf->m_usecPermissionRefreshAfter = 0;\n"
        "            pIntf->m_nTURNPermissionRevision = 0;\n"
        "        }\n"
        "        if ( pIntf->m_nTURNPermissionRevision >= nSessionRevision || vecPermitted.empty() )")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "if ( pIntf->m_nTURNPermissionRevision >= nSessionRevision || vecPermitted.empty() )" "${_due}" 1)

    string(CONCAT _installed
        "pIntf->m_nTURNPermissionRevision = info.m_pRequest->m_nTURNPermissionRevision;\n"
        "    pIntf->m_usecPermissionRefreshAfter = info.m_usecNow + pIntf->m_usecPermissionRefreshEvery; // ${_marker}")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "pIntf->m_nTURNPermissionRevision = info.m_pRequest->m_nTURNPermissionRevision;" "${_installed}" 1)

    # A TURN server that rotates its nonce answers the next Refresh or CreatePermission with 438 Stale Nonce plus the new
    # one. Upstream's callbacks only look for a response header, so that error counted as a refreshed allocation and the
    # Refresh was never re-armed. The helper adopts the nonce (and a changed realm with its long-term key); the callbacks
    # then send the same request again at the next Think, at most five times in a row.
    string(CONCAT _helper
        "// ${_marker}: classify a TURN reply that has a header. 0 = success, 1 = 401/438 with a new nonce adopted, 2 = other error.\n"
        "int CSteamNetworkingICESession::EawrTURNErrorReply( ICESessionInterface *pIntf, const RecvSTUNPktInfo_t &info )\n"
        "{\n"
        "    const STUNAttribute *pErrorAttr = FindAttributeOfType( info.m_pAttributes, info.m_nAttributes, k_nSTUN_Attr_ErrorCode );\n"
        "    if ( pErrorAttr == nullptr || pErrorAttr->m_nLength < 4 )\n"
        "    {\n"
        "        pIntf->m_nEawrTURNAuthRetries = 0;\n"
        "        return 0;\n"
        "    }\n"
        "    const uint8 *pErrBytes = reinterpret_cast<const uint8*>( pErrorAttr->m_pData );\n"
        "    const int nErrorCode = pErrBytes[2] * 100 + pErrBytes[3];\n"
        "    const STUNAttribute *pRealmAttr = FindAttributeOfType( info.m_pAttributes, info.m_nAttributes, k_nSTUN_Attr_Realm );\n"
        "    const STUNAttribute *pNonceAttr = FindAttributeOfType( info.m_pAttributes, info.m_nAttributes, k_nSTUN_Attr_Nonce );\n"
        "    const int nSrvIdx = index_of( m_vecTURNServers, pIntf->m_addrTURNServer );\n"
        "    if ( ( nErrorCode == 438 || nErrorCode == 401 ) && pNonceAttr != nullptr && nSrvIdx >= 0 && !pIntf->m_strTURNRealm.empty()\n"
        "        && pIntf->m_nEawrTURNAuthRetries < 5 )\n"
        "    {\n"
        "        ++pIntf->m_nEawrTURNAuthRetries;\n"
        "        pIntf->m_strTURNNonce.assign( reinterpret_cast<const char*>( pNonceAttr->m_pData ), pNonceAttr->m_nLength );\n"
        "        if ( pRealmAttr != nullptr && pRealmAttr->m_nLength > 0\n"
        "            && pIntf->m_strTURNRealm != std::string( reinterpret_cast<const char*>( pRealmAttr->m_pData ), pRealmAttr->m_nLength ) )\n"
        "        {\n"
        "            const TURNCredentials &cred = m_vecTURNCredentials[ nSrvIdx ];\n"
        "            pIntf->m_strTURNRealm.assign( reinterpret_cast<const char*>( pRealmAttr->m_pData ), pRealmAttr->m_nLength );\n"
        "            std::string strKeyInput = cred.m_strUsername + \":\" + pIntf->m_strTURNRealm + \":\" + cred.m_strPassword;\n"
        "            CCrypto::GenerateMD5Digest( strKeyInput.c_str(), strKeyInput.size(), &pIntf->m_arrTURNKey );\n"
        "        }\n"
        "        SpewMsg( \"ICE: TURN server %s answered %d, repeating the request with its new nonce\\n\",\n"
        "            CUtlNetAdrRender( pIntf->m_addrTURNServer ).String(), nErrorCode );\n"
        "        return 1;\n"
        "    }\n"
        "    return 2;\n"
        "}\n"
        "\n"
        "void CSteamNetworkingICESession::STUNRequestCallback_RefreshAllocation( const RecvSTUNPktInfo_t &info )")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "void CSteamNetworkingICESession::STUNRequestCallback_RefreshAllocation( const RecvSTUNPktInfo_t &info )" "${_helper}" 1)

    string(CONCAT _refresh_error
        "// ${_marker}: an error reply is not a refreshed allocation. A fresh nonce means send the Refresh again at once;\n"
        "        // any other error tries again in 30 s instead of ending the refresh chain.\n"
        "        const int nEawrReply = EawrTURNErrorReply( pIntf, info );\n"
        "        if ( nEawrReply != 0 )\n"
        "        {\n"
        "            pIntf->m_usecRefreshAfter = info.m_usecNow + ( nEawrReply == 1 ? 0 : 30000000 );\n"
        "            return;\n"
        "        }\n"
        "        // Refresh succeeded -- parse the returned LIFETIME and schedule the next one.")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "// Refresh succeeded -- parse the returned LIFETIME and schedule the next one." "${_refresh_error}" 1)

    string(CONCAT _permission_error
        "// ${_marker}: a stale nonce leaves the revision behind, so the next Think sends CreatePermission again.\n"
        "    if ( EawrTURNErrorReply( pIntf, info ) == 1 )\n"
        "        return;\n"
        "\n"
        "    // Advance to the revision that was current when we sent this request.")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "// Advance to the revision that was current when we sent this request." "${_permission_error}" 1)

    file(WRITE "${_cpp_path}" "${_cpp}")
    file(WRITE "${_hdr_path}" "${_hdr}")
    message(STATUS "GameNetworkingSockets: carried TURN permission refresh patch (${EAWR_GNS_TURN_PERMISSION_PATCH_ID}) applied")
endfunction()

# #4021: the patch above is silent about a TURN reply that is not a stale nonce, so the first silence of a relayed pair
# was unexplained. This second, separate patch adds one SpewMsg per Refresh or CreatePermission reply (success or error
# code) in the helper both callbacks already call, and one for a CreatePermission that times out. It applies on top of tpr2 whether the fetched
# source was patched by an earlier configure or not, and has its own marker so a reused build tree picks it up.
function(eawr_gns_patch_turn_diagnostics source_dir)
    set(_cpp_path "${source_dir}/src/steamnetworkingsockets/clientlib/steamnetworkingsockets_ice_client.cpp")
    if(NOT EXISTS "${_cpp_path}")
        message(FATAL_ERROR "GNS TURN diagnostics patch: ${_cpp_path} is missing from the pinned GameNetworkingSockets")
    endif()
    file(READ "${_cpp_path}" _cpp)
    set(_marker "EAWR-PATCH turn-diagnostics")
    string(FIND "${_cpp}" "${_marker}" _marked)
    if(NOT _marked EQUAL -1)
        return()
    endif()

    # Single-line anchors only: a fetched source with CRLF line endings must match them too.
    string(CONCAT _success
        "pIntf->m_nEawrTURNAuthRetries = 0;\n"
        "        // ${_marker}: one line per reply (0x0104 Refresh, 0x0108 CreatePermission success).\n"
        "        SpewMsg( \"ICE: TURN server %s accepted a request (message 0x%x)\\n\", CUtlNetAdrRender( pIntf->m_addrTURNServer ).String(),\n"
        "            info.m_pHeader != nullptr ? (unsigned)info.m_pHeader->m_nMessageType : 0u );")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp" "pIntf->m_nEawrTURNAuthRetries = 0;" "${_success}" 1)

    string(CONCAT _error
        "const int nErrorCode = pErrBytes[2] * 100 + pErrBytes[3];\n"
        "    // ${_marker}: every error reply (stale nonces are then repeated by the lines below).\n"
        "    SpewMsg( \"ICE: TURN server %s answered error %d (message 0x%x)\\n\",\n"
        "        CUtlNetAdrRender( pIntf->m_addrTURNServer ).String(), nErrorCode, (unsigned)info.m_pHeader->m_nMessageType );")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp" "const int nErrorCode = pErrBytes[2] * 100 + pErrBytes[3];" "${_error}" 1)

    # Upstream logs a Refresh that times out ("TURN Refresh timed out"), but a CreatePermission that times out returns
    # without a word (its STUN-level line is verbose and off by default).
    string(CONCAT _timeout
        "SpewMsg( \"ICE: TURN server %s did not answer CreatePermission\\n\", CUtlNetAdrRender( pIntf->m_addrTURNServer ).String() ); // ${_marker}\n"
        "        // Timed out.  m_nTURNPermissionRevision is still stale, so Think_TURNMaintenance")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "// Timed out.  m_nTURNPermissionRevision is still stale, so Think_TURNMaintenance" "${_timeout}" 1)

    file(WRITE "${_cpp_path}" "${_cpp}")
    message(STATUS "GameNetworkingSockets: carried TURN diagnostics patch applied")
endfunction()

# 2026-11-17 (EAWR-NET-1762 on net-3): a relay allocation that fails is silent upstream (its lines are verbose and off by
# default), so a relay-only link that ends in 1762 cannot say whether the first TURN server refused the Allocate, never
# answered it, or the allocation worked and the failure was later. This third, log-only patch adds one SpewMsg per Allocate
# outcome: a relay allocated, an error reply (with its code; GNS then has no relay on that interface), or no answer (GNS then
# tries the next listed server). The position "n of m" is the order of the TURN list the link started with (the "turn-list"
# line). No behaviour change. Own marker, so a warm tree that holds tpr4 sources picks it up.
function(eawr_gns_patch_turn_allocate_diagnostics source_dir)
    set(_cpp_path "${source_dir}/src/steamnetworkingsockets/clientlib/steamnetworkingsockets_ice_client.cpp")
    if(NOT EXISTS "${_cpp_path}")
        message(FATAL_ERROR "GNS TURN allocate diagnostics patch: ${_cpp_path} is missing from the pinned GameNetworkingSockets")
    endif()
    file(READ "${_cpp_path}" _cpp)
    set(_marker "EAWR-PATCH turn-allocate-diagnostics")
    string(FIND "${_cpp}" "${_marker}" _marked)
    if(NOT _marked EQUAL -1)
        return()
    endif()

    # Single-line anchors only: a fetched source with CRLF line endings must match them too.
    string(CONCAT _allocated
        "// ${_marker}: the relay this interface will use.\n"
        "                SpewMsg( \"ICE: TURN server %s (%d of %d) allocated a relay\\n\", CUtlNetAdrRender( info.m_pRequest->m_remoteAddr ).String(),\n"
        "                    index_of( m_vecTURNServers, info.m_pRequest->m_remoteAddr ) + 1, (int)len( m_vecTURNServers ) );\n"
        "                pIntf->NotifyLocalCandidateDiscovered( ICECandidateKind::Relayed, addrRelayed );")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "pIntf->NotifyLocalCandidateDiscovered( ICECandidateKind::Relayed, addrRelayed );" "${_allocated}" 1)

    string(CONCAT _refused
        "// Response received but no usable relay address -- error response.\n"
        "        // ${_marker}: an error reply ends relay discovery on this interface (no next server).\n"
        "        SpewMsg( \"ICE: TURN server %s (%d of %d) refused the allocation (error %d); no relay on this interface\\n\",\n"
        "            CUtlNetAdrRender( info.m_pRequest->m_remoteAddr ).String(), index_of( m_vecTURNServers, info.m_pRequest->m_remoteAddr ) + 1,\n"
        "            (int)len( m_vecTURNServers ), ( pErrorAttr != nullptr && pErrorAttr->m_nLength >= 4 )\n"
        "                ? reinterpret_cast<const uint8*>( pErrorAttr->m_pData )[2] * 100 + reinterpret_cast<const uint8*>( pErrorAttr->m_pData )[3] : 0 );")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "// Response received but no usable relay address -- error response." "${_refused}" 1)

    string(CONCAT _silent
        "// Timed out -- try the next TURN server if available.\n"
        "    // ${_marker}: no answer after the retry schedule (about 5 s); the next listed server follows if there is one.\n"
        "    SpewMsg( \"ICE: TURN server %s (%d of %d) did not answer the allocation\\n\", CUtlNetAdrRender( info.m_pRequest->m_remoteAddr ).String(),\n"
        "        index_of( m_vecTURNServers, info.m_pRequest->m_remoteAddr ) + 1, (int)len( m_vecTURNServers ) );")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "// Timed out -- try the next TURN server if available." "${_silent}" 1)

    file(WRITE "${_cpp_path}" "${_cpp}")
    message(STATUS "GameNetworkingSockets: carried TURN allocate diagnostics patch applied")
endfunction()

# #12881: a relay that answers no CreatePermission for a few seconds left a relay-only pair dead for good. The server drops
# every connectivity check while the permission is missing; upstream sends a check five times in about 5.3 s, marks the
# candidate pair Failed and never checks it again. The permission that the retry above obtains later then had no user, and
# the link ended at its deadline. While no pair is selected, a granted permission now repeats the checks that needed it:
# a failed relayed pair to that IP waits for a check again, and a check still in flight starts its send schedule anew (its
# last sends may all have been dropped). One round per grant, so the refresh interval bounds the traffic. Own marker, so a
# warm tree that holds tpr7 sources picks it up. Apply after the permission isolation patch.
function(eawr_gns_patch_turn_permission_recheck source_dir)
    set(_cpp_path "${source_dir}/src/steamnetworkingsockets/clientlib/steamnetworkingsockets_ice_client.cpp")
    if(NOT EXISTS "${_cpp_path}")
        message(FATAL_ERROR "GNS TURN permission recheck patch: ${_cpp_path} is missing from the pinned GameNetworkingSockets")
    endif()
    file(READ "${_cpp_path}" _cpp)
    set(_marker "EAWR-PATCH turn-permission-recheck")
    string(FIND "${_cpp}" "${_marker}" _marked)
    if(NOT _marked EQUAL -1)
        return()
    endif()

    string(CONCAT _recheck
        "const bool bTimeout = info.m_pHeader == nullptr;\n"
        "    // ${_marker}: checks sent before this permission existed were dropped by the server.\n"
        "    if ( nReply == 0 && m_pSelectedCandidatePair == nullptr )\n"
        "    {\n"
        "        const CIPAddress &addrPermitted =\n"
        "            ( pIntf->m_boundAddr.GetType() == k_EIPTypeV4 ? m_vecTURNPermittedIPv4 : m_vecTURNPermittedIPv6 )[nPeerIndex];\n"
        "        for ( ICECandidatePair *pPair : m_vecCandidatePairs )\n"
        "        {\n"
        "            if ( !pPair->m_localCandidate.IsRelay() || pPair->m_localCandidate.m_pInterface != pIntf\n"
        "                || !( pPair->m_localCandidate.m_addrTURNServer == pIntf->m_addrTURNServer )\n"
        "                || !( static_cast<const CIPAddress &>( pPair->m_remoteCandidate.m_addr ) == addrPermitted ) )\n"
        "                continue;\n"
        "            if ( pPair->m_pPeerRequest != nullptr )\n"
        "                pPair->m_pPeerRequest->RetriggerNow();\n"
        "            else if ( pPair->m_nState == kICECandidatePairState_Failed )\n"
        "                pPair->m_nState = kICECandidatePairState_Waiting;\n"
        "        }\n"
        "    }")
    _eawr_gns_replace_anchor(_cpp "ice_client.cpp"
        "const bool bTimeout = info.m_pHeader == nullptr;" "${_recheck}" 1)

    file(WRITE "${_cpp_path}" "${_cpp}")
    message(STATUS "GameNetworkingSockets: carried TURN permission recheck patch applied")
endfunction()
