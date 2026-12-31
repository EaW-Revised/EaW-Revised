# GameNetworkingSockets integration

ADR-022 option A was accepted by the owner on 2026-10-13. The project runs
the introduction and relay service ([net-relay-server.md](net-relay-server.md)); peers use the BSD-3-Clause standalone
[GameNetworkingSockets](https://github.com/ValveSoftware/GameNetworkingSockets)
library, without a Steam account or SDK. Service deployment and the viewer join
code flow belong to slice 2. Slice 1 supplies the optional two-peer adapter and
introduction interface; it does not promise relay connectivity.

## Build

`EAWR_ENABLE_GNS` defaults to **OFF** in both the engine and separately configured
viewer. Disabled builds perform no package discovery, download, or C language
enablement, and publish `EAWR_HAS_GNS=0`. The default stays OFF until all our
presets have enabled coverage. Build-system changes require full CI before merge.

The explicit **FETCH** provider uses FetchContent to obtain GNS v1.6.1 at
`d534c19aa760df3fb75fd20db13ba1932b8a5463`, with archive SHA-256
`099d4b0ff1837f0f27c83d4ce05869ec1d32136866f69a3336cc137e951189ab`, and protobuf 3.21.12 at
`f502b8e9c831bda0bea57d9cbeefca3eb76e4254` (protobuf tag `v21.12`, C++ version
3.21.12). Isolated CMake external projects
build static libraries and a matching `protoc`, with two compiler jobs each.
Build/install directories include both source revisions, so changing a pin in a
reused build tree cannot retain an older installed library. The GNS build step
also runs its incremental native build each time, honoring source-cache edits.
Third-party warning flags and output paths do not enter EAWR targets. Protobuf
3.21 avoids an additional Abseil dependency. Unused protobuf zlib support is
disabled, so the static runtime cannot acquire an optional gzip link dependency.
The GNS native ICE implementation
is enabled; WebRTC and its submodules, examples, tests and certificate tools are
excluded. The standalone dependency smoke harness is a cheap enabled CI path:

```sh
cmake -S tests/net/gns_dependency -B out/gns-smoke -G Ninja -DEAWR_ENABLE_GNS=ON
cmake --build out/gns-smoke --parallel 2
ctest --test-dir out/gns-smoke --output-on-failure
```

Run it in an MSVC or clang-cl developer environment on Windows, or select
`CMAKE_CXX_COMPILER` and `CMAKE_C_COMPILER` for GCC/Clang on Linux x64. The full
root/viewer configure accepts the same enable/provider options. Linux requires
OpenSSL development headers/libraries (`libssl-dev` on Debian/Ubuntu). FETCH needs Git and network access at
configure; FetchContent source overrides support an existing source cache.
The pinned GNS listen API requires a nonzero port. The smoke harness probes an
ephemeral OS UDP port, releases the probe and retries GNS bind at most eight
times if another process wins the port. No fixed testing port is reserved.
This path is intended for native builds: cross-compiled `protoc` is not supported.
macOS arm64 builds and passes the GNS tests (Apple clang and Homebrew LLVM); other
ARM64 systems are a future qualification target, with no enabled-build claim here.

On Windows FETCH selects **BCrypt** for AES/SHA and GNS's bundled reference
curve/signature implementation, avoiding a separate OpenSSL installation. It
matches the parent's static/dynamic CRT choice, including the viewer's static
CRT. On Linux it selects **OpenSSL 1.1.1 or later**, including curve operations.
On macOS it selects **Mbed TLS**, the static Mbed TLS 3.6.7 the relay TLS also uses
(`cmake/EawrMbedTls.cmake`), through a carried backend (below).
**libsodium** is an upstream alternative, but its AES hardware restrictions make
it unsuitable as the default portable backend.

### Crypto backends

Upstream GNS offers OpenSSL, libsodium and BCrypt. None ships in the Mac app:
BCrypt is Windows-only, macOS has no OpenSSL headers and the Mac packager allows
only libraries under `/usr/lib` and `/System/Library`, and upstream refuses
libsodium's AES-GCM on anything but x86. `cmake/EawrGnsMbedTlsCrypto.cmake`
therefore adds a fourth backend, `USE_CRYPTO=MbedTLS`, to the fetched source
(selected on macOS only): `cmake/gns/crypto_mbedtls.cpp` implements AES-GCM,
SHA-256, MD5, HMAC-SHA256 and HMAC-SHA1 with Mbed TLS's legacy primitives and
takes random bytes from `arc4random_buf`; Curve25519 and Ed25519 stay on the
bundled donna code, as with BCrypt, with Ed25519's SHA-512 from Mbed TLS
(`cmake/gns/ed25519-hash-mbedtls.h`). The wire format is the same on every
backend, so a Mac peer talks to Windows (BCrypt) and Linux (OpenSSL) peers.
Like the TURN patch, its anchors must match once, so a pin bump that changes
them fails the configure; drop it when upstream ships a backend usable on macOS. These choices follow the pinned
[build source](https://github.com/ValveSoftware/GameNetworkingSockets/tree/v1.6.1)
and [upstream build guide](https://github.com/ValveSoftware/GameNetworkingSockets/blob/v1.6.1/BUILDING.md).

The initial v1.4.1 pin passed direct-IP tests but its native ICE address
enumeration was Windows-only, preventing introduced connections on Linux.
Version 1.6.1 provides POSIX `getifaddrs` enumeration and a revised native ICE
client. The public custom-signalling API used here remains compatible; the
adapter requires no application wire changes. GNS 1.6 uses CMake's
`CMAKE_MSVC_RUNTIME_LIBRARY` in place of `MSVC_CRT_STATIC`; the external build
explicitly receives the parent's dynamic/static runtime selection. The existing protobuf 3.21.12
bootstrap remains isolated and supplies matching runtime and compiler versions.

The **SYSTEM** provider accepts `find_package(GameNetworkingSockets CONFIG)` and
links `GameNetworkingSockets::static`. This supports vcpkg or a separately built
installation through `CMAKE_TOOLCHAIN_FILE`/`CMAKE_PREFIX_PATH`. The package
must provide compatible crypto, protobuf runtime and `protoc`; the upstream
vcpkg default disables P2P, so it needs an ICE-enabled overlay for the later
custom-signalling adapter. Package versions and CRT selection are the package
manager's responsibility. It never silently falls back to another provider.

## Transport and introduction shape

### Dependency licences

The fetched source and any enabled binary distribution must retain upstream
copyright/licence notices. The pinned tree contains these components:

| Component | Licence / notice source | Selected build use |
| --- | --- | --- |
| GNS, including Valve modifications to bundled wrappers | BSD-3-Clause; GNS `LICENSE` and individual file headers | All enabled builds |
| Protobuf 3.21.12 | BSD-3-Clause; protobuf `LICENSE` at tag `v21.12` | Static runtime and matching protoc |
| curve25519-donna | Public domain or MIT for original code; `src/external/curve25519-donna/README.md` and file headers; Valve-modified files retain separate notices | Windows BCrypt and macOS Mbed TLS curve backend |
| ed25519-donna original code | Public domain by Andrew M.; `src/external/ed25519-donna/ed25519.c` and `ed25519-donna.h` headers | Windows BCrypt and macOS Mbed TLS signature backend |
| ed25519 Valve wrappers | Valve copyright in `ed25519_VALVE.c` and `ed25519_VALVE_sse2.c`; distributed under GNS BSD-3-Clause `LICENSE` | Windows BCrypt and macOS Mbed TLS signature backend |
| sha1-wpa | BSD-3-Clause; `src/external/sha1-wpa/README` and source headers | Fetched source; compiled only with the alternative libsodium backend |
| OpenSSL | Installed version's licence: 3.x Apache-2.0, 1.1.1 OpenSSL/SSLeay notices | Linux package dependency |
| Mbed TLS 3.6.7 | Apache-2.0 (dual Apache-2.0 OR GPL-2.0-or-later; EAWR uses it under Apache-2.0); Mbed TLS `LICENSE` | macOS crypto backend, linked statically; also the relay TLS on Windows and macOS |

Both `src/external/curve25519-donna/readme_VALVE.txt` and
`src/external/ed25519-donna/readme_VALVE.txt` distinguish Valve-modified files
from the original public-domain code; individual file headers retain their
notices. The entire fetched tree is not described as public domain.
The WebRTC, Abseil and vjson gitlink submodules are neither fetched nor built by this
provider. SYSTEM packages retain their package manager's dependency notices.


`GnsTransport` implements the same two-peer contract as `TcpTransport`, with
host peer 0 and client peer 1. `host`/`connect` accept numeric IPv4/IPv6 addresses
and a port; host port 0 probes an OS UDP ephemeral port, then retries a raced
GNS bind at most eight times. GNS owns UDP retransmission
and encryption. All adapters in a process share one standalone GNS runtime and
one I/O owner thread. Destroy transports before process/static teardown. The
runtime lasts until process exit; closed adapters
release their own connection/listener handles after their drain.

The adapter uses existing transport control kinds (`TcpMessage` hello, accept,
keepalive, close and data), without adding application kinds. Both sides check
protocol version, exact caller-supplied build identity, frame limit and role
before opening the stream. GNS has its own hello revision, `gns_protocol_version` (4, the
LAN/TCP protocol stays 1). Revision 2 added roster fields, 3 bound mesh signalling
to its grant secret, and 4 adds delivery ordinals below the envelope codec. Builds
using the current delivery wrapper still report 1502 for a differing hello version
and 1503 for a different build. An unwrapped hello from the previous patch is
recognized only as the first reliable message and passed to that same decoder,
so the patched endpoint reports the typed mismatch; the old endpoint's error
cannot be changed. Older delivery formats do not carry application traffic.
The existing `SetupSession` still compares content,
setup and tick-zero state. A GNS data message contains little-endian u32 total
frame bytes and u32 fragment offset, followed by up to 64 KiB of application
data. Fragments stay contiguous in the restored stream; the receiver validates
size/offset and emits only a complete frame. This preserves empty frames,
arbitrary first bytes and the default 1 MiB application limit despite GNS's
512 KiB send-message limit. The configurable maximum remains 16 MiB.

`poll` services callbacks, signalling and at most 64 data send/receive calls,
plus at most 32 signalling receives. The adapter's frame/byte quotas and GNS's
separate send-buffer quota bound each queue. Send backpressure is retryable;
receive overflow closes with a typed reason. Application keepalive/timeout
requires both peers to pump even though GNS maintains UDP in background threads.
`close` queues an ordered close after accepted messages, exchanges close
acknowledgements and drains reliable GNS sends; pump both sides until `closed`.
Before native teardown, a one-byte, out-of-band keepalive packet flushes GNS's
receiver ACKs, and its pending unreliable bytes must drain too. This prevents
the final reliable close from waiting on a receiver ACK after its ICE route is
destroyed when P2P's native close signalling is unavailable. The probe uses an
existing kind, carries no game frame and cannot alter fragment assembly; only
this exact one-byte control bypasses the delivery ordinal after admission. Game
frames and other control envelopes retain reliable originals, with the small-frame
redundancy described below.
Loss of the final best-effort probe can still produce a bounded close timeout
on a lossy route.
The close timeout bounds a stalled drain: accepting queued fragments or a new
low-water mark in pending reliable bytes extends it. Retransmit fluctuations
or unrelated keepalives do not extend it. This lets a large ordered tail finish
under GNS's bandwidth cap without granting an unresponsive peer unlimited time.
Destruction/cancel abort immediately. A failed pre-open host attempt leaves
the listener available for a valid retry. The direct and paired factories accept only `peers == 2`;
other counts return `EAWR-NET-1501` rather than silently creating a two-peer link. A roster of
2..`max_match_seats` peers is created only through the room factories ([N-peer room mesh](#n-peer-room-mesh-slice-n2)).

`poll` samples the connected remote peer's native ping estimate at a one-second
monotonic-clock cadence. `link_stats` and `connection_rtt` only return cached
observations; reading them cannot sample or send application ping/pong traffic.
Stats remain unknown until the first valid nonnegative estimate, and are absent
for self, invalid or closed peers. Stop, retry and close clear the observations.
The SDK estimate is quantized to integer milliseconds, converted to microseconds
for the common `LinkStats` interface. Every valid cadence observation counts,
including repeated values and zero; `sample_count` counts local observations of
the SDK estimate, not native probes. A polling gap yields one new observation,
without inventing samples for the missed intervals. The first sample initializes
smoothed RTT; subsequent samples use the common 1/8 RTT and 1/4 absolute consecutive
RTT-delta jitter updates. GNS's packet-jitter high-water field is not this jitter.
Lockstep admission and desync state remain in their existing modules.

### WAN delivery and quality observations

The UDP payload limit is 1200 bytes, leaving room for IPv6 and TURN channel
headers within a 1280-byte path. Application frames are fragmented by GNS,
rather than relying on IP fragmentation. Reliable sends disable Nagle. The
provider's pacing floor is 64 KiB/s; the ceiling remains 64 MiB/s for fast
checkpoint transfers on low-latency paths. This pinned provider initializes
its rate estimate from RTT, then clamps it between the floor and ceiling;
it does not implement adaptive congestion control afterward. Its previous
256 KiB/s default floor could exceed a slow uplink during bulk transfers.
Neither the ceiling nor the adapter's 64 native-send-call budget is a count
of datagrams sent immediately: GNS token-paces and fragments those messages.

Each reliable transport envelope is prefixed with a little-endian u64 ordinal,
starting at zero on each connection. A second, higher-priority native lane sends
unreliable, no-Nagle copies of recent small envelopes. One copy datagram contains
at most 1000 bytes and 24 records (`u16 record size`, then the ordinal-prefixed
envelope). History is limited by both those bounds and 750 ms of age, and repeats
at most once per 100 ms, including while no new input is sealed. The maximum
duplicate payload rate is 10,000 bytes/s per edge; reliable originals retain
bandwidth even at the pacing floor. Large fragments use reliable delivery only.

The receiver merges both paths before decoding any frame or control. It emits
only the next ordinal, buffers bounded future copies, and discards late originals
and duplicate copies. At copy capacity it discards optional lookahead and relies
on the reliable originals; it never skips an ordinal. Conflicting buffered copies
or a gap on the native reliable lane fail closed. This preserves exact input and
control ordering, fragment assembly, checkpoint barriers, close tails and replay
bytes. A lost tick can arrive through a later history datagram without waiting
for the native reliable retransmit. A missing large fragment still gates later
envelopes, as the ordered application contract requires.

The historical `loss_pct` observation is **quality degradation**, not a pure wire
loss measurement. In the pinned upstream source, `APIGetConnectionRealTimeStatus`
subtracts dropped and weird-sequence fractions from one. `LinkStatsTrackerBase`
divides each count by received plus missing packets; weird sequences include
uncorrected reordering, duplicate packets and sequence lurches, while corrected
reordering is counted separately. A clean voice call cannot distinguish these
causes in this stream. The `gns-stats` diagnostic reports native bytes/packets per
second, send-rate estimate and pending/unacknowledged reliable bytes. The pinned
native ICE transport counts only received packets, so the outbound rates read 0 in
every online match (legacy EAWR-7474); the carried patch `cmake/EawrGnsIceSentStats.cmake`
counts each packet it hands to the socket. The rate covers payloads, without the TURN
header a relayed packet adds, and `net_gns_turn_permission` requires it to be above 0. The
address-free `gns-quality` lines retain upstream's separate dropped, reordered,
corrected, duplicate and lurch counters. The public SDK does not expose a direct
retransmit counter in its real-time status; unacknowledged/pending bytes alone
must not be described as one.

`net_gns_wan_zero_loss` and `net_gns_wan_lockstep` run two native GNS processes
through a userspace UDP shaper, with real encrypted data, ACKs and retransmits.
The profile is 200 ms RTT, a 1280-byte IPv4 path MTU, a 1 Mbit/s byte-paced link
and a four-packet tail-drop queue per direction, first with zero random loss,
then with seeded 20% random loss. Both processes run the real `LockstepSession`
over a small deterministic mode and report wait time, stall count, longest wait,
quality and a canonical-input state hash. The shaper records actual UDP payload
sizes and separate random, MTU and queue drops. It changes no player or host
network configuration and requires no elevated rights.

The introduction interface maps an expiring join code to a rendezvous containing
two opaque peer identities and a session identity. It forwards bounded
opaque GNS signalling blobs between those identities. GNS owns candidate
encoding and ICE negotiation; the service must not reinterpret candidates as
new game message kinds. A thread-safe in-process implementation qualifies
this boundary without deploying a service. Outbound signalling callbacks may
run on GNS threads, so queues must own their payloads and must not hold locks
while entering GNS. The receiving game thread drains signals into
`ReceivedP2PCustomSignal`; initiation uses `ConnectP2PCustomSignaling`.

`host_introduced`/`connect_introduced` require a paired endpoint and use generic
GNS identities (at most 31 bytes, matching the pinned API's 32-byte capacity
including its terminator). Changing the process identity with another active adapter is
rejected because GNS would close its connections. Signal objects retain their
endpoint until GNS releases them, without retaining or calling a dead adapter.
The in-process service uses predictable test codes, an injected monotonic clock,
64 session slots and explicit signal byte/count budgets. Publish/join serialize
their session map and code counter; endpoint operations separately serialize
their queues. Join-code expiry gates admission only: a paired endpoint remains
usable after that deadline. Once the application handshake is accepted,
signalling-service failure cannot abort a healthy data path or its ordered close;
GNS can still time out if the underlying data route fails. Failure before
acceptance remains fatal. A pre-ACK departure resets admission on the retained
host listener; a later attempt must supply its own verified hello. Polling
resumes after retry so a retained signalling outage fails closed before that
new admission. Retained atomic signalling state handles outbound
callbacks without accessing a destroyed adapter. Additional IP joiners receive
GNS native close reason 1508 because they have no established adapter data path.
On an established native route, a host-side pre-admission failure instead sends
one reliable, non-Nagle `TcpMessage::refuse` envelope before teardown. A pending
native connection may finish readiness during that same linger; it is never
admitted. The envelope reuses TCP's
length-prefixed diagnostic code (13 bytes) and message (at most 1024 bytes),
restricted to EAWR-NET-1500..1529. It replaces queued acceptance, ignores later
application messages and closes after a fixed 250 ms linger driven by polling;
neither send retries nor ACK progress extends that bound. Incoming signalling
continues during the refusal drain so a pending route can receive its remaining
negotiation. Further endpoint failures keep the original diagnostic and deadline.
The native deadline close also preserves the original typed refusal reason.
Owners keep polling through the linger; explicit cancellation tears it down immediately.
Delivery is best effort if the ICE route itself
fails or the joiner is not pumping. Before a native route exists, only the native
close reason is available. A joiner accepts a reliable host refusal before its
admission (including before hello), surfaces that diagnostic and closes terminally; a malformed,
unreliable, post-admission or client-originated refusal fails with 1518.

The fixture is not an authenticated service. A two-process test exercises real
GNS custom signalling and native ICE, carrying only opaque signals through a
loopback test broker whose service is `InProcessGnsIntroduction`. It injects
service failure after acceptance, checks whole messages and drains an ordered
1 MiB tail. A second run uses a native SDK client to withhold its application
ACK until the host endpoint has returned an injected expiry failure after the
host queued acceptance. A third run disconnects before ACK, reconnects the same
identity without sending its new hello, injects endpoint failure and verifies
the host closes locally with 1517 without admitting or delivering game frames.
The raw peer requires the second native route, the injected expiry observation,
the in-band host diagnostic 1517 with its message, and broker telemetry published
only after those host assertions, then closes its SDK; this retry leg runs ten
times. IPC sockets use exclusive bindings; the broker verifies duplicate binding
is rejected and every endpoint has a distinct port. LAN discovery retains its
port-sharing behavior. The failed signalling route cannot promise the native reason to the joiner;
the established ICE route carries the structured refusal (legacy EAWR-3388).
An additional healthy-signalling refusal leg verifies input is still consumed
within the linger and the native close carries 1517 alongside the in-band reason.
This deterministically tests the admission boundaries;
the fake service's admission-only deadline is not claimed as a paired-endpoint
outage. Public NAT/relay qualification
remains server-slice work.

## Diagnostics and tests

EAWR-NET-1500..1529 are the two-peer adapter's (the room mesh adds 1766..1771, listed with it below): 1500 disabled, 1501 invalid options/address,
1502 protocol mismatch, 1503 build mismatch, 1504 frame limit, 1505 queue full,
1506 backend/disconnect, 1507 application/handshake/close timeout, 1508 occupied
peer slot, 1509 missing/invalid/conflicting rendezvous identity, 1510 expiry,
1511 unpaired introduction, 1512 signal size, 1513 service capacity, 1514 service
options/identity, 1515 unknown code, 1516 occupied code/duplicate identity,
1517 failed/unauthorized signalling and 1518 malformed transport envelope.
GNS's native application close-reason range carries the same 1500-series code;
its raw address-bearing backend debug text is not shown as a player diagnostic.

`net_gns_transport_contracts` covers framing, mismatch/retry, capacity, timeout,
RTT and ordered close. `net_gns_signalling_contracts` covers rendezvous,
identity/admission expiry, copied signals, bounded queues, concurrent admission
and concurrent GNS-thread sends. The GNS-independent frame decoder is always
compiled and `net_gns_frame_codec_contracts` covers hostile receive envelopes
in default builds: malformed/duplicate handshake, unknown or unreliable
envelopes, early/late data, oversize frames, bad fragments, quota overflow and
invalid controls. `net_gns_introduced_paths` exercises the two-process path.
The existing setup, scripted lockstep/departure and injected-desync integration
fixtures are also compiled against GNS. The setup/battle compares final state
hashes on 1/2/4/8 workers. Dependency/adapter integration tests return CTest skip
code 77 when GNS is disabled; the service protocol contracts run in both modes.

The open-source library does not grant access to Valve's Steam Datagram Relay.
The optional [project introduction server](net-relay-server.md) uses verified TLS,
runtime publisher-only access tokens, random single-use join codes and bounded forwarding.
`NetworkGnsIntroduction` implements the existing introduction interface over
the native socket layer. Introduced endpoints expose short-lived coturn REST
credentials; the adapter applies the TURN server/user/password lists when
creating native ICE sockets. `GnsOptions::turn_only` requires a relay candidate
for qualification and rejects endpoints without credentials. See the
[deployment guide](deploy/relay-server.md) for the standalone Windows/Linux
server, certificate pinning and coturn configuration. No service address or
credential is embedded in the build. Public internet and symmetric-NAT relay
qualification remain unverified; introduction alone is not that evidence.

## Long sessions (ticket E)

Paired peers keep their TLS connection to the introduction service open and renew its
lease automatically ([protocol](net-relay-server.md)). `GnsSignallingEndpoint::lease()`
reports the current end and the hard maximum; `take_refreshed_turn_credentials()` hands
over the credentials of the latest renewal once.

**Live-connection assumption.** This adapter assumes the GNS SDK cannot replace TURN
credentials for an existing ICE connection. The SDK is supplied externally and is not
version-pinned here; this is an adapter constraint to recheck against the chosen SDK,
not a verified claim covering every GNS version. The adapter configures TURN server,
user and password lists when creating ICE sockets. Refreshed credentials are delivered
to the application for new connections and are **not** applied to the live connection.

- At pairing, both providers issue credentials for `max_session_lifetime_ms` plus a
  60 s margin (24 h 1 min by default), clamped to **48 h**. Renewals keep the original
  pairing credentials alive and extend the service lease, without extending the live
  allocation's credential boundary. A maximum above 48 h can outlast relayed play.
- The view warns for matches holding relay credentials at 15 minutes and escalates
  at 2 minutes before pairing plus the advertised credential lifetime (EAWR-NET-1736),
  independently of successful service renewals. It keeps an expired-credential notice
  after that boundary. Direct connections can continue.
- At that boundary, this build assumes a relayed path can no longer refresh its TURN
  allocation. Packet loss then follows GNS's normal timeout/peer-left handling; the
  online view labels a peer loss after the credential boundary EAWR-NET-1737.
  This time-based classification does not prove which ICE path was active or which
  cause ended it. Public coturn/Cloudflare allocation-expiry behaviour remains unverified.
- To cover a longer relayed match, the operator raises `max_session_lifetime_ms`
  before pairing (within the 48 h credential clamp), accepting longer-lived credentials.
  Applying new credentials to a live allocation remains a follow-up SDK capability check.

Setting up a new connection (for example after an ICE restart or a future reconnect)
should read the refreshed credentials; nothing in this build restarts ICE by itself.

## TURN permission refresh (legacy EAWR-3912)

**Symptom.** Every relayed two-peer battle on the real route stopped about 298 s after the pair attached
(three runs on 2026-10-16: 04:19:24Z to 04:24:21Z, 04:35:40Z to 04:40:38Z, 13:17:10Z to 13:22:08Z), at ticks
4366, 4470 and 6330, so the cause is elapsed time and not game state. Both peers then failed 30 s later with
EAWR-NET-0106 while GNS still reported Connected with a 31 ms ping, the application queues empty, and
`unacked_reliable` (bytes in flight, `m_cbSentUnackedReliable`, not a message count) growing on both sides. LAN and
direct routes pass because they have no TURN permission to lose.

**Cause.** The pinned native ICE client (`steamnetworkingsockets_ice_client.cpp`, `Think_TURNMaintenance`) refreshes
the allocation at half its lifetime but sends CreatePermission only when the set of permitted peer addresses changes
(`m_nTURNPermissionRevision`, bumped in `AddPeerCandidate` for a new public or LAN address). RFC 5766, section 8,
gives a permission a fixed five minutes, so about 300 s after the first remote candidate the TURN server (Cloudflare
Realtime TURN on the public server, coturn in a private one) stops forwarding in both directions. GNS's own connection timeout (`TimeoutConnected`, 180 s in the viewer) is longer than the 30 s
lockstep wait, so the match ends as NET-0106 and not as a link loss. Upstream master (`d534c19a`, the pin) has no fix.

**Carried patch.** `cmake/EawrGnsTurnPermissionRefresh.cmake` is applied right after the FetchContent populate and
repeats CreatePermission for each permitted IP independently every `min(120 s, allocation lifetime / 2)`. Each anchor must match
exactly the expected number of times, so a changed pin fails the configure instead of silently running unpatched; the
patch id is part of the build prefix. Drop the file when a pin bump contains an upstream fix. The SYSTEM provider cannot
be patched and warns at configure time. `net_gns_turn_permission` (tests/net/gns_turn_processes.py) runs two real GNS
processes through a small TURN server whose permissions and allocations expire after 6 s, for 20 s, and requires the
frames to keep flowing; it failed on the unpatched pin. The patch also repeats a Refresh or CreatePermission that
is answered with an error reply carrying a fresh nonce (438 Stale Nonce, or 401): the pinned client counted any reply
with a header as success, so one stale nonce ended the refresh chain and the allocation lapsed after its lifetime
(600 s on coturn). The new nonce (and a changed realm, with its long-term key) is adopted and the request is re-sent at
once, at most five times in a row; any other error reply on a Refresh re-arms it after 30 s. `net_gns_turn_nonce`
rotates the server nonce every 2 s so every request is answered with 438 first, and requires the frames to keep flowing.

**Per-address permissions.** Some TURN servers reject an entire CreatePermission request if any peer address is denied.
The pinned classifier treats CGNAT and some reserved ranges as public; LAN TURN configurations also permit private
candidates. Sending up to ten addresses in one request let one 403 stop refreshes for the selected public peer too.
Each allocation now sends exactly one peer IP per request, with an independent refresh/retry deadline. A refusal
retries that IP after 30 s, a timeout after 2 s, and neither advances another IP's success state; nonce challenges
retry immediately. A timeout has already spent the whole STUN retransmit chain (about 5.3 s), and the ICE checks that
need a first permission do not outlast another 30 s: `net_gns_turn_timeout` answers no CreatePermission for 6.5 s and
requires the pair to open and exchange frames. The IP that has waited longest is asked first, so one that keeps timing
out cannot hold the interface's single request slot.

**Checks repeated after a late permission (legacy EAWR-12881).** The TURN server drops every ICE check that needs a missing
permission. The pinned client sends a check five times in about 5.3 s, then marks the candidate pair failed and never
checks it again, so the permission that the 2 s retry obtained later had no user: a relay-only pair whose server answered
no CreatePermission for about 3.5 s or longer stayed dead until its deadline (EAWR-NET-1762 in a room). `eawr_gns_patch_turn_permission_recheck`
(patch id `tpr8`) repeats the checks when a permission is granted while no pair is selected: failed relayed pairs to that IP wait for
a check again, and a check in flight restarts its send schedule. `net_gns_turn_timeout` covers it. An Allocate that no
listed server answers is a different case and still leaves that interface without a relay for the whole ICE session.

The former ten-address sweep limit no longer omits later candidates. A warning names any failure, marks a failure for
the selected local relay as `ACTIVE RELAY`, and retains the error-code reply diagnostic. LAN relay support remains.
`net_gns_turn_denied` adds a CGNAT candidate to the real GNS ICE exchange, rejects any request containing it atomically
with 403, and requires both processes to keep exchanging ordered frames for 40 s across six-second permission expiries,
including repeated 403 retries and successful refreshes for the allowed IP. This client uses Send Indication rather
than ChannelBind, so there is no separate channel lifetime to maintain.

For a manual live proof, the same fixture accepts `live-turn-host <service> <port> <seconds>` and
`live-turn-join <service> <port> <seconds> <invitation>`, with 720–3600 seconds. Run the processes on different hosts.
They use system TLS trust and force the own TURN provider. The host uses relay-only ICE and the guest advertises
host/reflexive candidates: a server that denies its own IP cannot connect two relay-only allocations on itself.
Both processes require the pair to stay relayed and identify it as `relay(own)` by the end, print redacted TURN diagnostics and periodic
route/last-receive counters, and reject an active-relay permission failure. The local-relay host requires repeated
successful permission refreshes; the guest uses the remote relay socket without needing a local permission. Its provider
may initially be unknown until its own unused allocation first refreshes successfully. The host prints a
single-use invitation for the joiner; never publish that invitation or service credentials in a receipt.

**Loud failure.** `GnsOptions::ack_silence_timeout` (15 s): a Connected link with reliable bytes in flight and neither
validated reliable inbound messages nor send-window progress for that long stops with EAWR-NET-1507,
"GNS link silent N s while Connected (relay)", sampled every 250 ms. This measures link liveness, not individual ACKs:
ongoing sends can replace acknowledged bytes between samples, leaving a steady or growing window on a healthy link.
The send window includes both pending and sent-unacknowledged reliable bytes, because retransmit scheduling moves
bytes between them without an ACK. Validated reliable messages (including transport keepalives and fragments) restart
the silence clock; native UDP traffic and out-of-band unreliable keepalives do not. GNS acknowledges on its own thread,
so loading peers can also demonstrate progress by draining the send window. The stop log retains receive age and both
native reliable counters before teardown.
This names the link instead of the lockstep wait, well before the 30 s completeness timeout. `net_gns_turn_silent` covers it with a
server that stops forwarding for good.

**Diagnostics in the log (legacy EAWR-4021).** The first silence of a relayed pair used to be unexplained, because GNS spew never reached godot.log. `GnsTransport::set_log_sink` (the viewer sets it with the LAN diagnostic logger) receives, as `EAWR net event=gns utc=HH:MM:SS.mmm seat=N [peer=M] ...` lines: every GNS warning or worse; the ICE/TURN messages, which the second carried patch (`eawr_gns_patch_turn_diagnostics`, one line per Refresh or CreatePermission reply, accepted or with its error code, and one for a CreatePermission that times out; plus the existing nonce repeat and refresh-timeout lines); and the reason every link stops, 1507 included, with this seat and the peer. A TURN line has the seat but no peer (the ICE session does not know the pair). Addresses become `<addr>` and control characters `?`; an identical GNS warning (one per failed send during an outage) passes once per ten seconds with the count held back. Every line has a `utc=` stamp. The sink belongs to the match that installed it and is cleared when that match is cancelled or destroyed. Healthy matches log a few lines per TURN refresh and nothing per packet; at most 256 lines wait for the next poll. Lines are queued from any thread and delivered by `poll` on the I/O owner, so the sink needs no locking. `net_gns_turn_permission`, `_nonce` and `_silent` assert it.

**Relay allocation lines (EAWR-NET-1762, 2026-11-17).** A relay-only link that ended in 1762 could not say whether its
TURN allocation failed, because upstream logs the Allocate outcome only at verbose level. The pinned client allocates once
per local interface on the first listed TURN server. It moves to the next server only when one does not answer (five sends
over about 5.3 s). An error reply ends relay discovery on that interface. A third, log-only carried patch
(`eawr_gns_patch_turn_allocate_diagnostics`, since patch id `tpr7`) adds one line per outcome:
`ICE: TURN server <addr> (n of m) allocated a relay`, `... refused the allocation (error N); no relay on this interface`, and
`... did not answer the allocation`. The position `n of m` matches the `EAWR net event=turn-list` line. Every online
link logs that line when it starts: a two-peer link, and each room pair link with its `peer=`, with the list that link's
ICE session takes (a renewal or a repair may have replaced the room's). Example:
`TURN servers at link start: 1=cloudflare, 2=cloudflare, 3=own (relay only)` (providers only, never an address or a
credential). Neither line changes behaviour.

**Not covered.** A 438 on the first Allocate is not retried (the nonce was issued a moment earlier). A relayed match
longer than the allocation lifetime (600 s on coturn) is still the next thing to soak on the real route.

## Long simulation steps (legacy EAWR-10791)

A lockstep peer services its transport between simulation steps, on the thread that steps. A step longer than the 30 s
input wait therefore used to end the match with EAWR-NET-0106 on every other peer, although the slow peer was alive: the
owner saw one 41 s step on the host right after the start of an online campaign. The cause of that step's length is not
known; the next log names it (`event=slow-step` below).

While `LockstepSession::pump` is inside the step it uses no transport, so a helper thread does: every second it sends each
open peer a nine-byte busy notice (kind 18: the tick being stepped) and pumps the link, which also keeps a LAN link's
keepalives going past its 10 s idle limit. `MessageTransport::send_busy` is that entry. The handoff ends before `pump`
touches the transport again (the notifier sends with its mutex held, and ending a span takes it). A step under one second
sends nothing.

The receiver counts its wait for that peer (input batch, hash, timing vote, departure agreement) from the latest notice,
so a busy peer is waited for and a silent or dead one still times out 30 s after it was last heard from. One wait never
lasts longer than 300 s (`SessionOptions::busy_wait_cap_ms`). A notice carries no input and no state: simulation hashes and
replays are unchanged. There is no version handling to do, because both transports refuse a peer of another build identity
at the handshake, so no older build ever receives kind 18.

A galactic peer whose step holds the session for a second or longer also writes
`EAWR net event=slow-step ... ms=N cpu=S phases=name:ms,...`: the wall time, the share of it the stepping thread spent on a
CPU (near 1: it computed; near 0: it waited, for memory, disk or another process), and the longest simulation phases.

## N-peer room mesh (slice N2)

Design: [online play for up to nine peers](net-online-npeer.md). `GnsTransport::host_room` and `join_room` take a
`GnsRoomEndpoint` (`gns_room.hpp`: the introduction service's room, or `InProcessGnsRoom` in tests) and the agreed roster
size in `GnsOptions::peers`. The endpoint's slot is the transport's `PeerIndex` (the host is slot 0), `peer_count()` is
the roster size, and `link(p)` reports each pair. The match semantics are the LAN TCP mesh's: one reliable ordered stream
per pair, no forwarding, cross-pair arrival order never defines command order. The service only introduces: every
pair has its own GNS connection and its own ICE session, and `GnsRoomEndpoint::send` carries the bytes of one GNS signal
to one slot.

**Pair links.** A pair link is the two-peer connection machinery (hello, accept, fragments, ordered close, refusal drain)
bound to a roster position at each end. The adapter keeps up to 8 of them behind one listener and one GNS identity (the
roster identity of the local slot; one identity per process, as before). A connection is accepted only from a slot whose
roster identity equals the GNS identity in the connect request and whose room signal arrived from that same slot, and (for
a pair that does not include the host) only once the host has issued the pair's grant. The newcomer dials; a member never
dials a seat that dials it. Per `poll`, work is bounded in total, not per edge: at most 64 receive calls, 64 send calls
and 32 room signals, shared by all pair links and rotated by a moving start, so a busy edge cannot starve another.

**Wire changes to the pair handshake** (EAWR-NET-1766 on mismatch, before any application frame): `hello` is
`magic, protocol, build identity, frame limit, sender slot (u32), roster size (u32), role`; the receiver checks magic,
protocol (1502) and build (1503) first, then the layout and role (1518), the frame limit (1504), the
sender slot against the slot it expects at the other end and the roster size against its own (1766). `accept` carries the
dialer's slot instead of the two-peer constant 1 (the same value in both directions); the two-peer adapter uses slot 0
for the listener and 1 for the dialer. A listener may report 1766..1771 in the pre-admission `refuse` envelope.

**Pair secret.** For a pair that does not include the host, both ends hold a 16-byte secret the host generated for exactly
that pair. After `accept`, the dialer sends `mesh_pair` (`TcpMessage` 12: secret, own slot, remote slot) and the listener
answers with its own; the pair opens (`link(p)` becomes `open`, application frames are allowed) when both have matched.
Application data before that, or a wrong secret or seat, ends the pair with 1767. The host pair has no secret: the room's
roster identity and the checked hello bind it. A connection accepted before its grant has arrived is parked (at most
`gns_pending_pair_limit` = 8): the listener neither sends its hello nor reads until the grant arrives or the pair deadline
passes (1771).

**Host-stream controls** (`TcpMessage` 15..18, decoded by `GnsFrameDecoder` with fixed sizes, directions and seat ranges;
the TCP transport refuses them as unknown kinds). Each rides one reliable pair stream between the host and a member:

| Kind | Direction | Body | Meaning |
| --- | --- | --- | --- |
| 15 `mesh_grant` | host to member | remote slot, remote occupancy epoch, dial (u8), secret | introduce this pair: dial or accept, with this secret. A grant for a pair that already has a link replaces it (the regrant) |
| 16 `mesh_vacated` | host to member | slot, epoch, reason (0 left, 1 could not connect to `other`, 2 removed), other, code (u32), relay offered (u8) | close the pair to this slot. Naming the receiver itself ends its join (reason 1 carries the unreachable seat, the failing pair's own reason code and whether a relay was offered; both are zero for the other reasons). One older than the receiver's grant for that slot (epoch) is ignored, so a quick refill is not undone |
| 17 `mesh_report` | member to host | remote slot, status (0 open, 1 failed, 2 lost), relay offered (u8), code | a pair failed or was lost (the code must be 1500..1529, 1762 or 1766..1771, else the control is malformed); the host feeds it to `MeshFormation` (N1) and keeps the code for a refusal |
| 18 `mesh_ready_mask` | member to host | bit mask of its open pairs | what the member holds open; the host counts a pair open when both ends claim it |

**Formation at the host.** The host runs N1's `MeshFormation`: a newly attached roster slot is admitted at the roster
revision it attached at; when its host pair opens, the host introduces it to every seat whose host pair is open (the later
admission dials; the grant also tells the other end to accept). A failed or lost report from an end counts as relay
evidence for that end (`MeshRelayFailure`), because a closed GNS link has already tried every candidate it was offered;
when one end reports and the other stays silent for 5 s (or half the pair deadline if shorter), the silent end is counted
too. That rule is the policy's (`mesh_report_grace`, `mesh_silent_end_failed`, covered by `net_mesh_policy_contracts`);
the adapter only supplies the wait. Both ends failing refuses the later admission and releases its slot (`GnsRoomEndpoint::release`, no ban); the refusal
carries the failing pair's reason as reported (the newcomer's report, else the other end's; 1762 when neither reported)
and its relay flag; a pair
between two admitted seats gets one regrant first. A newcomer that never reaches the host, or whose host pair ends before
Start, has its slot released the same way. `mesh_complete()` is the formation's completeness (every slot of the roster
present and every pair claimed by both ends); `lock_room()` refuses Start with `EAWR-NET-1764` while it is false and
otherwise locks the room. After Lock the formation is not consulted again: pair loss in battle is the session's (N4)
and repair is N5. Before Lock, losing the host pair ends a member's join (EAWR-NET-1760 or the pair code).

**Observation.** `take_event()` yields `GnsMeshEvent`s (bounded to 64): `pair_open`, `pair_failed`, `pair_lost`,
`seat_refused` (host: newcomer and the seat it could not reach), `seat_vacated`, `left_room` (this transport can no longer
take part, with the code; for a refused newcomer the failing pair's reason (1762 when the pair never connected) and the
unreachable seat, or the host-pair code such as 1503). `seat_refused` and `left_room` carry the reported relay flag.
`pair(p)` is the pair's phase and cause (`signalling`, `handshaking`, `open`, `failed`, `lost`) with whether a relay
candidate was offered and, while open, that pair's own route (`GnsRoute`), never an address. `signal_counts(p)` accumulates over every
link the slot's current occupant has had, so a regrant adds to the totals; a different occupant of the slot starts again.
One pair whose control queue overflows ends alone (1770, the normal pair-failure path); the room goes on. `connected_seats()` and `mesh_complete()` summarise it.

**Without TURN.** `GnsPairDiagnostic::relay_failed` is true for a failed or lost pair whether or not a relay was offered:
with none offered the direct failure is the only evidence and is reported at once, so N4 can set
`MeshLinkReport::relay_failed` from it and an asymmetric loss does not wait for a relay that does not exist (the follow-up
"relay evidence without TURN" (legacy EAWR-3697)). The adapter emits codes and the relay flag only; N4 chooses the player-facing
wording from `relay_offered` (`mesh_newcomer_refusal_text`, N1). The incident ID, the shared incident time base and the flapping-pair policy of that follow-up (legacy EAWR-3697) belong
to the session (N4). The adapter never redials a closed pair link by itself, so a pair that dropped stays failed or lost
until a new grant, which is the sticky loss the review asked for.

**Diagnostics.** EAWR-NET-1766 hello/accept roster size or seat mismatch; 1767 pair secret or identity mismatch, data before
the pair identity, or a connect request that does not match its roster identity; 1768 connected natively but the pair
handshake did not finish in time; 1769 an open pair closed or timed out; 1770 malformed, unexpected or over-quota mesh
control; 1771 no grant before the pair deadline. 1760..1765 are the room and policy IDs of N1 (1762 is "pair unreachable
directly and by relay", 1764 "mesh incomplete at Start", 1765 "room size or seat differs from the agreed roster").

**Buffers.** `SendBufferSize` is `min(queue_bytes, 2 MiB)` per pair connection (the two-peer adapter keeps `queue_bytes`),
16 MiB for 8 pairs. `queue_bytes` and `queue_frames` still bound each pair's inbound and outbound queue, so a nine-peer
receiver holds at most 8 x `queue_bytes` of inbound data (64 MiB at the defaults) and, with every pair's outbound queue
full, another 8 x `queue_bytes`; together with the 16 MiB of GNS send buffers that is 144 MiB worst case at the defaults.

**Pair deadline.** `GnsOptions::pair_timeout` (20 s) bounds one pair from its first signal (or its grant, for the
listening end) to a verified pair, ICE and any TURN allocation included. It replaces `handshake_timeout` for pair links, and
the clock is not restarted by the hello: it started when the link was created (the first signal or the grant). A pair that
never connected natively ends with 1762 whichever of GNS's own initial timeout and the adapter's check fires first; one
that connected but did not finish the pair handshake ends with 1768.

**STUN (source-read, not measured).** The pinned GNS (v1.6.1, `d534c19`) reads only the relayed address from a TURN allocation, so without a
`P2P_STUN_ServerList` it makes no server-reflexive candidate: two peers behind ordinary NATs reach each other only through
the relay, or after a peer-reflexive address is learned from checks that crossed it. `GnsOptions::stun_servers` (numeric
`stun:host:port` URIs) sets that list. When the caller sets none and the connection has relay credentials, the adapter derives
it (`stun_list.hpp`): Cloudflare's public STUN (`162.159.207.0:3478`) first, then every `turn:<numeric host>:3478` entry of the
TURN list (coturn answers STUN on its TURN port; a Cloudflare TURN address ignores unauthenticated binding and GNS moves on
after the timeout). GNS asks the next STUN server only when one does not answer. Relay-only play (`turn_only`) gets no STUN.
This is what lets two players behind ordinary NATs (endpoint-independent mapping) hole-punch a direct pair; before it, every
online game was relayed. **Privacy:** a direct pair shows each player's public IP address to the other (lockstep is a mesh, so to
every player). The setting `network.online_relay_only` (Options > online, "Hide my IP: always use a relay") forces the relay
for every pair that player is in, also when the other player allows direct links (next paragraph). Direct when possible stays
the default.

**One-sided relay-only (legacy EAWR-7532).** One player who hides their IP is enough: the pair is relayed (owner decision
2026-12-24). The pinned client did not do this. Its relay-only candidate mask limits which candidates a peer gathers and
advertises, but `Think_TestPeerConnectivity` still paired the local host socket with every address the other peer advertised.
The peer learned the sender's address from that check, and the pair then connected directly, whichever of the two hosted.
`cmake/EawrGnsRelayOnly.cmake` carries the fix: a session that may only use relay candidates checks from its relay candidate
alone, and neither answers nor pairs a check that reaches its own socket. Its patch id is part of the build prefix, and the
SYSTEM provider cannot carry it and warns. `net_gns_turn_relay_only_host` and `_guest` run both arrangements with real
processes: both sides must report a relayed route, the TURN server must have carried the frames, and a witness socket that the
other peer advertises must see packets from the TURN server only. Both failed on the unpatched client. The second gate (a check
that arrives at the hidden socket) has no test, because a peer never learns that address. Cost: such a pair has the relay's
latency, and it cannot connect while the relay is unreachable. The relay operator still sees the address. Not measured: two
machines behind separate NATs.

**Lab runs on one machine.** With `EAWR_NET_LOOPBACK=1` in the environment, `cmake/EawrGnsLoopback.cmake` gives the native ICE
client 127.0.0.1 as the machine's only address, so a run opens no socket another machine can reach and Windows raises no
firewall prompt. The rig launchers set it; players never have it. A relay on another machine cannot be reached that way.
`net_gns_introduced_loopback` runs a real pair in this mode. The SYSTEM provider cannot carry the patch.

**TURN allocations (source-read, not measured).** Every connection has its own ICE session. When the
`Relay` candidate type is enabled and TURN servers are configured, the session sends a TURN Allocate on **every local
interface it binds** (non-loopback addresses; `Think_DiscoverRelayCandidate` skips only interfaces already done), whether
or not a direct pair would have worked, and refreshes it at half the lifetime. A member with `I` usable interfaces
therefore holds `8 x I` allocations in a nine-peer room and the room `72 x I` even when every pair ends up direct; a home
machine with one wired and one wireless address counts twice. The deployment guide's `user-quota`, `total-quota` and relay
port range must be sized with `I`, not 1 (slice N3 owns the guide). Counting the allocations a real host makes needs a
coturn instance and a capture; the loopback tests cannot, because they configure no TURN server.

### Tests

**Committed room handoff.** The host queues service Lock before publishing the validated lobby commitment on GNS.
These are independent streams: a guest can receive commitment before its TLS owner receives the pushed Lock roster.
The battle owner calls `commit_room()` after taking the validated lobby result and before advancing the first tick.
This latches the native mesh into battle mode, so an older open roster cannot reopen formation or defer repair arming.
This operation applies the already agreed commitment locally; the host still locks the service room. Reattachment
waits asynchronously for a live TLS owner's Lock roster; an outage may leave that cache stale, so reattachment then
lets the service check room state, identity and seat capability. `net_gns_transport_contracts` holds the guest endpoint's roster open across commitment
and verifies repair can arm and later open rosters cannot clear the lock. The nine-seat viewer contract checks native
Lock at the first battle tick and interrupts the final directory guest's host pair at tick three.

`net_gns_frame_codec_contracts` (always built): the new hello and accept layouts and mismatches, the hello revision in both
directions (an old-layout hello and a new-layout hello read as an older revision give 1502, never 1518, at the N2
decoder; a different build gives 1503), the extended refusal range, and every mesh control's size, direction, seat, phase and reason-code checks. `net_gns_transport_contracts`: the room factories'
contracts against an in-process room (roster size, seat, options, incomplete Start, closed room). `net_gns_mesh_paths`
(skips with 77 without GNS): each case starts a broker process that owns an `InProcessGnsRoom` and relays only the room's
opaque signals over loopback UDP, and one process per member with its own GNS identity and a real ICE data path.

| Case | Checks |
| --- | --- |
| 3 and 4 members | incremental formation, complete mesh and Lock, every pair open, whole ordered frames both ways on every pair, a 1 MiB ordered frame around the ring, the host leaves after Lock and the survivors' pairs keep delivering |
| newcomer cannot reach one member | the broker drops that pair's signals: the newcomer is refused with 1762 naming the unreachable seat, the host sees `seat_refused`, the others `seat_vacated`, the slot is released, a second newcomer fills it and the room completes |
| newcomer with another build | the host pair refuses with 1503, the slot is released and refilled, the room completes |
| nine members (`net_gns_mesh_nine`, once per slice at its final head) | the same checks at the roster size of the release gate, 36 pairs |

A mismatching build is always found on the host pair, which comes first, so through the adapter a mismatch on a pair that
does not include the host is unreachable; the pair hello still compares the build identity on every pair, and
`net_gns_frame_codec_contracts` tests it with a decoder bound to a non-host pair (a deviation from the design row's
"build mismatch on a non-host pair" process case, which cannot be staged without breaking the host-pair check). The
in-battle rows of the design (a seam that closes one pair, repair, the agreed departure) need the session and repair
slices (N4, N5) and are not covered here.

The private implementation is split by concern under `src/net/`: `gns_transport.cpp` holds the public adapter and factories, `gns_transport_impl.cpp` the pair connection and process runtime, `gns_transport_mesh.cpp` the room link lifecycle and repair, `gns_transport_formation.cpp` the formation grants and room signalling, `gns_transport_handover.cpp` the seat handover, and `gns_transport_signalling.cpp` the shared signalling, validation and logging helpers. The private headers follow those consumers: `gns_transport_signalling.hpp` holds shared helper and signalling declarations, `gns_transport_impl.hpp` pair state, and `gns_transport_mesh.hpp` mesh state; `gns_room_signal.hpp` remains the room signal codec.

## Seat handover (hot join C1)

A new person can take a seat of a started (locked) room. This is the transport's part only. The match drives it
([a new person on a free seat](galactic-mp-recovery.md#a-new-person-on-a-free-seat)); the relay and the screens do not yet, so no
game started today can reach it.

| Call | Who | What it does |
| --- | --- | --- |
| `enter_room` | newcomer | joins a room that is already locked and dials the host once |
| `hand_over_seat` | host and every other player | the seat belongs to a new identity, with a new key and epoch for that one pair |
| `enter_match` | newcomer | arms the keys it got over the host link and connects to the players the host names |

**Who may move a seat.** Only the host's message, passed on by the match through `hand_over_seat`. A relay roster that shows
another identity on a seat moves nothing: that seat is *set aside*. It is not dialled, its signals are dropped and every other
pair goes on. It keeps reading as held (`seat_kept`) for `repair_grace` (30 s), then as unknown. It never turns into
`seat_released` by itself, because the match removes a released seat. The host's message may come before or after the relay's
roster, also after those 30 s: a player who was away gets it on his return.

A seat without a player follows the same rule: somebody the relay shows there is not dialled, and the seat goes on reading as
empty. The newcomer takes nobody's place from the relay either. `enter_match` carries the host's list of who plays (one identity
per seat; empty for an empty seat, an AI or a player who left for good), and the newcomer dials only a seat where the relay shows
that same identity. Before that call it knows only the host. Who joins after it comes through `hand_over_seat`.
So does somebody who was on the way in before it: the host's list leaves that seat empty, and the handover that follows may carry the
newcomer's own epoch, once, because no pair of that seat has used it.

**Keys and epochs.** Each pair proof uses the newer of the match's epoch and the pair's own handover epoch. A handover replaces
one key, so nobody else's proof changes and a player who is offline at that moment is not locked out. The host's handover
numbers rise over the whole match. The key row a caller arms later must hold the new key. A seat that was empty at Start needs a
random filler key in that row, as `valid_reconnect_tokens` asks for one key per seat.

**First link.** A newcomer has no key yet, so its first link to the host opens without a pair proof, as every host link in the
lobby does: the relay's identity and the build check bind it. The host takes it only from the identity it named in
`hand_over_seat`, once, and within `repair_grace` of that call. The attempt is spent when it starts, also when it fails: the host
then hands the seat over again with a higher epoch. Any later link of that pair, and every other pair from its first dial, needs
the key. A second attempt without a key ends with 1792 and never opens.

**Limits.** Each new pair has `repair_grace` of its own, counted from the moment both ends are attached; the newcomer's wait for
the host counts from `enter_room`, also when the relay loses the host in between. When it runs out the pair ends with
`pair_failed` 1793. It is separate from the shared repair stretch, so a newcomer cannot use up another pair's repair.

**On the wire.** No new message, field or version. The dial, hello and pair proof (`EAWR-GNS-rejoin-v1`) keep their layout; the
only difference is that the epoch in a proof can differ from pair to pair. A build without this feature that sees another
identity on a locked seat still ends its own match with EAWR-NET-1790. All players of a match run the same build (the setup offer
names it), so a host that can hand a seat over has only players who can; the new person's build is compared before the handover.

`net_gns_mesh_handover` and its sets `_faults`, `_refused`, `_empty`, `_early` and `_host_gone` run these cases with separate
processes and real GNS connections.
