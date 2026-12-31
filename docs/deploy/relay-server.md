# Self-hosting the introduction and relay service

The introduction binary is a small native TLS server. Coturn is an optional
companion for ICE relay traffic; the introduction service alone cannot make a
connection work through every NAT. These instructions provision nothing and
change no firewall or router settings automatically. The owner and third-party
operators follow the same steps with their own runtime configuration.

## Build

The standalone build reads no game data and has no GNS, simulation or Godot
dependency. Use CMake 3.25+, a C++20 compiler and Ninja or Visual Studio 2022.
On Debian/Ubuntu install `cmake ninja-build g++ libssl-dev`. Then:

```sh
cmake -S apps/relay_server -B out/relay -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build out/relay --parallel 2
```

On Windows use a Visual Studio 2022 developer shell:

```powershell
cmake -S apps/relay_server -B out/relay -G "Visual Studio 17 2022" -A x64
cmake --build out/relay --config Release --parallel 2
```

Windows fetches and statically builds **Mbed TLS 3.6.7**, from the official
complete release archive with SHA-256
`a7e8bcbec0e6f761b4af24f25677626b35f762f68eef79c08677a363212d11f6`.
No OpenSSL installation or Mbed TLS DLL is required on Windows. The standalone
Windows build selects the static C runtime. Enabled binary distributions must
retain the Mbed TLS Apache-2.0 licence and its bundled third-party notices
(the release contains `LICENSE` and per-file notices). Linux uses installed
OpenSSL 1.1.1+ (`libssl3` in the container); retain that package's licence notices.
The dependency source pin is not a promise of automatic security updates;
upgrade it after reviewing upstream security releases.

Root/game and independently configured viewer builds opt in with
`-DEAWR_ENABLE_RELAY=ON`; the default is OFF and performs no TLS discovery or
download. GNS remains a separate opt-in. The optional `linux-x64-gcc-relay`,
`linux-x64-clang-relay` and `windows-msvc-ninja-relay` presets enable both and build the relay and net tests.

## Owner's native Windows laptop

Build or copy the standalone executable onto the owner's Windows laptop. It
does not require game files, a Steam account, a public CA certificate or a
domain. Start with loopback so configuration can be checked before exposing it.

1. Copy `tools/relay/relay.example.conf` to `out/relay/relay.local.conf`, or
   a protected directory outside the repository. Secrets belong under ignored
   `out/` or outside the repository; `tools/relay/*.local.*` is additionally
   ignored as a safeguard for older local configurations. Restrict the directory
   to the operator account. The Windows generator creates the private key with
   a protected, owner-only ACL at file creation, without inheriting directory ACEs.
2. From `out/relay`, generate a self-signed certificate and a private access
   token with the executable (substitute its relative path if installed elsewhere):

   ```powershell
   ./Release/eawr_relay_server.exe --generate-certificate --certificate-file relay-cert.local.pem --key-file relay-key.local.pem
   ./Release/eawr_relay_server.exe --generate-token
   ```

   The certificate command prints its 64-digit lowercase SHA-256 fingerprint.
   It generates an EC P-256 key and a SHA-256 self-signed certificate, valid for
   one year, for localhost. It refuses to overwrite either file. A certificate
   for a public service name can instead come from the operator's CA.
3. Public guest access defaults to `require_access_token=0`. For a private service, set `require_access_token=1` and `access_token` to the generated token. Give authorized publishers the operator-controlled publisher token over
   a trusted channel. Joiners receive only the service's numeric address/port,
   trusted certificate fingerprint and a host's single-use join code; they need
   no access token and cannot publish new sessions.
   For remote use of the generated certificate select fingerprint verification;
   it authenticates the exact certificate regardless of its localhost name.
   Certificate validity dates still apply. Join codes are consumed by the first authorized join. No credential or address is embedded in a build.
4. Double-click `tools/relay/start.cmd` to run the native executable. It calls
   `start.ps1`, keeps the process in the foreground, and appends sanitized status
   and error messages to `out/relay/logs/relay.log`. Ctrl-C stops it. There is no
   scheduled logon task. A shortcut may target `start.cmd`; set its working
   directory to `tools/relay`.
5. Probe it using the same binary:

   ```powershell
   ./Release/eawr_relay_server.exe --health --address 127.0.0.1 --port 27020 --certificate-sha256 <fingerprint>
   ```

   For a publicly issued certificate (such as Let's Encrypt), use
   `eawr_relay_server --health --address <numeric endpoint> --port 27020 --certificate-name <service DNS name>`.
   Self-signed deployments use `--certificate-sha256` or `--ca-file`.
   No `--ca-file` or fingerprint is needed for a publicly issued certificate: the system CA store verifies the chain
   and the supplied name. An explicit `--certificate-name` on the command line prevents the local
   mounted-certificate health fallback from silently selecting a pin.

   The command returns 0 and `healthy` only after verified TLS and the protocol
   health exchange. It has no HTTP endpoint and does not test coturn.
6. When ready for external use, set `listen_address=0.0.0.0` (dual stack where
   supported), then the operator opens TCP 27020 inbound on Windows Firewall
   and forwards that TCP port on the router if the laptop is behind NAT. Use
   the actual configured port if changed. A healthy loopback probe does not
   prove the router mapping works.

The same private configuration supports Windows Docker Desktop via the Linux
container below. Native operation requires fewer moving parts for the laptop.

## Linux and container startup

Copy the example config to `out/relay/relay.local.conf` or a protected directory
outside the repository, then create the certificate/token with `out/relay/eawr_relay_server`,
and protect the files with `umask 077` and owner-only permissions. Run:

```sh
sh tools/relay/start.sh
```

The script accepts an optional config path and appends to
`out/relay/logs/relay.log`. Both scripts launch from the config
directory so relative certificate/key paths resolve beside that file. Override `EAWR_RELAY_BINARY` or `EAWR_RELAY_LOG_DIR` for
an installed executable or a different log directory. It runs in the foreground.
On Windows `start.ps1` accepts `-Config`, `-Binary` and `-LogDirectory`.

Build the container from the repository root:

```sh
docker build -f apps/relay_server/Dockerfile -t eawr-relay .
docker run --rm --name eawr-relay -p 27020:27020/tcp --ulimit nofile=4096:4096 --mount type=bind,source="$(pwd)/out/relay",target=/config,readonly eawr-relay --config /config/relay.local.conf --listen-address 0.0.0.0
```

Probe the container with `docker exec eawr-relay eawr_relay_server --health --config /config/relay.local.conf`;
exit 0 and `healthy` confirm the local verified-TLS exchange. The Docker
HEALTHCHECK runs that command every 30 seconds. If no explicit health CA or pin
is configured and no `--certificate-name` is supplied on the command line, the CLI derives the pin from the protected mounted certificate;
this never disables peer verification. A `certificate_name=` config key alone
does not suppress this fallback; supply the command-line flag to select system trust.

The container runs as UID/GID 10001; the operator must grant that user read
access to the mounted config, certificate and key without granting other users
access. It builds/copies only the engine-free relay sources. Logs go to stdout
and stderr (`docker logs eawr-relay`); no credentials, signals, join codes or
peer addresses are logged. See [Activity in the log](#activity-in-the-log) for what the lines mean. Restrict container network access and resource
limits as appropriate for the host. This task has not built or deployed an image.

## Coturn route and firewall

Use a separately maintained coturn installation or container. A minimal private
configuration uses these keys (fill the private secret and external address
locally):

```text
listening-port=3478
realm=private-relay
use-auth-secret
static-auth-secret=<operator-generated-secret>
fingerprint
min-port=49160
max-port=49360
user-quota=10
total-quota=144
max-bps=1048576
bps-capacity=16777216
no-multicast-peers
no-loopback-peers
no-tcp-relay
denied-peer-ip=0.0.0.0-0.255.255.255
denied-peer-ip=10.0.0.0-10.255.255.255
denied-peer-ip=100.64.0.0-100.127.255.255
denied-peer-ip=127.0.0.0-127.255.255.255
denied-peer-ip=169.254.0.0-169.254.255.255
denied-peer-ip=172.16.0.0-172.31.255.255
denied-peer-ip=192.168.0.0-192.168.255.255
denied-peer-ip=::1
denied-peer-ip=fc00::-fdff:ffff:ffff:ffff:ffff:ffff:ffff:ffff
denied-peer-ip=fe80::-febf:ffff:ffff:ffff:ffff:ffff:ffff:ffff
# Behind NAT: external-ip=<public-address>/<private-address>
```

Use a coturn secret separate from the introduction access token; generate it
with `--generate-token`. Set the introduction config's `turn_secret` to the
same private value and `turn_uri=turn:<numeric-address>:3478`. The native GNS
TURN backend takes numeric server addresses. The client resolves a hostname
before handing it to GNS, but a numeric address is simpler and avoids a lookup. Do not set `no-auth`. Keep coturn's admin CLI disabled or bound privately.
Add `denied-peer-ip` ranges for private, loopback, link-local and other internal
destinations so public allocations cannot reach the operator's internal network;
the operator must choose the appropriate IPv4/IPv6 ranges. Coturn's own quotas
and bandwidth caps enforce relay abuse bounds; the introduction limits do not
cover UDP game bytes.

Open/forward **UDP 3478** and **UDP 49160..49360** to coturn, in addition to the
introduction's TCP port. The native GNS relay route in this slice uses UDP TURN;
allowing TCP 3478 or TLS 5349 is not a claim of TCP/TLS TURN support in native
ICE. Configure the external/private address mapping when coturn is behind NAT.
If the host has CGNAT and cannot receive these ports, a reachable host under the
operator's control is needed; this work provisions none.

### Quotas for N-peer rooms

A nine-peer room is a full GNS mesh: eight pair connections per member, 36 per
room. GNS creates a TURN allocation per connection whenever TURN servers are
configured, so a full room holds 9 x 8 = **72 allocations even when every pair is
direct**. The earlier sample (`user-quota=2`, `total-quota=128`, 41 relay ports)
cannot serve one full room. Size coturn as follows:

| Setting | Value | Why |
| --- | --- | --- |
| `user-quota` | at least 10 | 8 pair connections per member plus 2 during a repair; each member uses one REST username |
| `total-quota` | at least 72 per concurrent full room (sample: 144, two rooms) | allocations, not bandwidth, are the binding limit |
| `min-port`..`max-port` | at least 72 UDP relay ports per concurrent full room (sample: 49160..49360 = 201) | one relay port per allocation |
| `max-bps`, `bps-capacity` | 1048576 per allocation, 16777216 total are ample | a relayed pair carries about 3.6 KB/s; about 60 fully relayed rooms by bandwidth |

Open the whole relay port range in the firewall. A relayed nine-peer match is about
0.93 GB of coturn egress per hour when every one of the 36 pairs is relayed (twice
that when both ends of every pair are); real rooms relay only the pairs that fail
direct ICE.

Paired clients receive distinct coturn REST credentials over verified TLS.
Their passwords are Base64 HMAC-SHA1 over the expiring username. The shared
secret stays on the introduction server and coturn. GNS applies the URI, username
and password when creating its introduced sockets and enables relay candidates.
`GnsOptions::turn_only` requires TURN candidates for later route qualification;
it fails if credentials are missing. This slice has not qualified live symmetric
NAT, public relay allocation, bandwidth or router reachability.

## Cloudflare Realtime TURN instead of coturn

The introduction service can ask **Cloudflare Realtime TURN** for relay credentials instead of
computing coturn REST credentials. This is the public server's choice (see
[public-server-setup.md](public-server-setup.md)); coturn stays fully supported and is the default.

```text
turn_provider=cloudflare
# from the environment or a protected config file. The server refuses them on the command line
# (EAWR-NET-1555), because arguments show up in process listings and shell history:
#   EAWR_RELAY_CLOUDFLARE_TURN_KEY_ID=<Turn Token ID>
#   EAWR_RELAY_CLOUDFLARE_TURN_API_TOKEN=<API Token>
```

- `turn_provider=coturn` (default) uses `turn_uri` and `turn_secret` exactly as before. `cloudflare`
  uses the two Cloudflare values and must not be combined with `turn_uri` or `turn_secret`. An unknown
  provider name, a missing or malformed Cloudflare value, or a mixed configuration fails startup with
  `EAWR-NET-1555`; no value is ever printed.
- When a guest joins, the server makes **one** HTTPS POST to
  `https://rtc.live.cloudflare.com/v1/turn/keys/<key id>/credentials/generate-ice-servers` with
  `Authorization: Bearer <API token>` and `{"ttl": N}`. `N` is `session_lifetime` (rounded up to
  whole seconds) plus 120 seconds. `session_lifetime` is capped at 24 hours, so `N` is at most 86,520;
  the server also clamps it to 172,800 (48 hours), which stays inside every limit we know of. A longer
  credential lifetime needs the refresh in ticket E. It takes the UDP `turn:` URLs from the answer (at most two,
  normally ports 3478 and 443; `turns:` and TCP entries are skipped) and sends them with the
  username and credential to **both** players in the usual Paired message. The two players share the
  one credential pair.
- The call runs on one bounded worker thread, never on the relay's I/O thread, with a request timeout
  (`cloudflare_turn_timeout_ms`, default 4000), at most `cloudflare_turn_calls_per_minute` calls in any
  rolling minute (default 30) and no retries. The connection verifies the certificate chain against the
  operating system's trust store (the container installs `ca-certificates`) and checks the name
  `rtc.live.cloudflare.com`; there is no insecure mode. On Windows the roots come from the CurrentUser and LocalMachine `ROOT` stores. Name
  resolution for the call is bounded by the same timeout and by shutdown: a lookup that outlives it is
  abandoned (the operating system finishes it in the background on a helper that owns only copied
  data). The number of such helpers is bounded by the per-minute call cap.
- If Cloudflare is unreachable, slow, refuses the request or answers with something unusable, the
  pairing still succeeds, without relay candidates, and the log gets one warning (never the token, the
  key ID or the response body). Players who can connect directly are unaffected.

  | Code | Meaning |
  | --- | --- |
  | `EAWR-NET-1555` | Startup: invalid or mismatched TURN provider configuration |
  | `EAWR-NET-1556` | Cloudflare call failed: unreachable, TLS verification failed, timed out, or not ready in time |
  | `EAWR-NET-1557` | Cloudflare refused the request (HTTP status other than 2xx; the status number is in the text) |
  | `EAWR-NET-1558` | Cloudflare's answer was malformed or contained no UDP `turn:` URL with credentials |
  | `EAWR-NET-1559` | The per-minute call cap or the worker queue was full; no call was made |

- **Revocation.** When a paired session ends, the server posts to Cloudflare's revoke endpoint
  (`.../credentials/<username>/revoke`) once, best effort and within the same call cap. If that call is
  skipped or fails, the credential simply expires with its TTL (session lifetime plus 120 s).
- **Hostnames.** Cloudflare's URLs are hostnames (`turn.cloudflare.com`). GNS only takes numeric
  addresses, so each player's client resolves them (IPv4 preferred, at most two addresses per URL) on its
  introduction worker thread before handing them to GNS. If nothing resolves, that player continues
  without relay candidates. coturn's numeric `turn:` URIs pass through untouched.
- Cloudflare bills relay traffic; at the time of writing the owner's pricing note (legacy EAWR-3627) gives $0.05/GB to
  players after the first 1,000 GB each month, shared with other Realtime products. Check Cloudflare's
  current pricing. Treat the API token like a password: it can mint unlimited credentials.
  Rotate it by creating a new key in the dashboard, updating the environment and restarting.

## Configuration keys and operations

Precedence is defaults, `--config` file, `EAWR_RELAY_<UPPERCASE_KEY>` environment,
then CLI. CLI accepts underscore or hyphen spelling (`--listen-address`). Files
use `key=value`, blank lines and whole-line `#` comments. Unknown keys, invalid
numbers, invalid limits and mismatched TURN URI/secret fail startup. The secrets
(`access_token`, `turn_secret`, `turn_fallback_secret` and the two Cloudflare values)
are refused as CLI arguments with `EAWR-NET-1555`; keep them in the protected config or environment.

| Keys | Default / meaning |
| --- | --- |
| `listen_address`, `port` | `127.0.0.1`, `27020`; numeric IPv4/IPv6; 0 selects an ephemeral port for tests |
| `certificate_file`, `key_file` | Required server PEM paths; private key must be unencrypted for unattended parsing |
| `require_access_token` | 0 (OFF) allows guest publishers; 1 requires the operator secret. Public slot-availability trade-off is described below. |
| `room_aliases`, `failed_guesses_per_minute` | 0 (aliases OFF), 100 alias misses per rolling minute globally; full codes retain the per-prefix guess limit |
| `access_token` | Optional publisher-only operator secret when `require_access_token=1`, 32..256 bytes; generate 256 random bits with `--generate-token` |
| `turn_uri`, `turn_secret` | Empty together disables TURN credentials; otherwise `turn:` URI and 32..256-byte shared secret (coturn provider only) |
| `turn_provider` | `coturn` (default) or `cloudflare`; mismatched combinations fail startup with `EAWR-NET-1555` |
| `turn_fallback_uri`, `turn_fallback_secret` | Cloudflare provider only: the operator's own coturn issued after Cloudflare in the same frames, one `turn:` URI and a 32..256-byte secret (`EAWR_RELAY_TURN_FALLBACK_SECRET`, never on the command line); both or neither. See [coturn-fallback.md](coturn-fallback.md) |
| `cloudflare_turn_key_id`, `cloudflare_turn_api_token` | Secrets of the Cloudflare provider; use `EAWR_RELAY_CLOUDFLARE_TURN_KEY_ID` / `EAWR_RELAY_CLOUDFLARE_TURN_API_TOKEN` or a protected config file |
| `cloudflare_turn_calls_per_minute`, `cloudflare_turn_timeout_ms` | 120 outbound calls per rolling minute (1..600), 4000 ms request timeout (500..30000) |
| `max_connections`, `max_sessions` | 1,024, 512 (caps 4096 / 2048); see Capacity |
| `connections_per_ip`, `accepts_per_minute`, `unpaired_sessions_per_ip` | 18 live connections (twice `max_match_seats`: nine room members behind one NAT, each with a directory and a room connection), 30 accepts/minute, 2 unpaired sessions per IPv4 address or IPv6 /64; mapped IPv4 shares the IPv4 key. Outstanding room seat reservations count as unpaired sessions |
| `room_operations_per_member_per_minute`, `room_bytes_per_member_per_minute` | 480 operations / 2,097,152 bytes per room member per minute (the room gets seat-count times that, a prefix `connections_per_ip` times); separate from the legacy session and per-prefix budgets. Provisional: raise them if the cross-network test shows signal bursts |
| `room_reservation_timeout_ms`, `room_hold_timeout_ms` | 30,000 for an admitted guest to attach (1 s..10 min); 300,000 a started match holds a lost seat for repair (1 s..24 h) |
| `directory_operations_per_minute`, `directory_bytes_per_minute` | 2,048 operations / 8,388,608 bytes per prefix for directory traffic; independent of legacy session budgets |
| `menu_operations_per_minute`, `menu_bytes_per_minute`, `menu_max_members` | 1,024 operations / 4,194,304 bytes per prefix and 512 members (clamped to 1,024, the largest roster a client decodes) for the browser's room-less presence and chat channel (legacy EAWR-3758); needs a relay redeploy to appear. **Connection budget:** a browsing player now holds two connections (directory + menu), so the per-prefix and global connection budgets roughly halve per browser (about 9 browsers per NAT and about 512 in total at the 18 / 1,024 defaults); raise `connections_per_ip` and `max_connections` before the redeploy if that is too tight |
| `operations_per_minute`, `bytes_per_minute` | 120 operations / 1,048,576 bytes per IP and per session; IP bytes include incoming TLS records, session bytes count protocol bodies |
| `queue_bytes`, `queue_frames` | 262,144 / 64 outgoing bytes/frames per connection |
| `admission_timeout_ms`, `max_join_lifetime_ms` | 10,000 before publish/join, 900,000 maximum accepted join lifetime; longer requests are capped |
| `idle_timeout_ms`, `session_lifetime_ms` | 60,000 admitted idle / 7,200,000 paired lease length; each renewal adds one lease |
| `max_session_lifetime_ms`, `renewal_window_ms` | 86,400,000 (24 h, cap 7 days) absolute paired session maximum counted from pairing; pairing TURN TTL is this maximum + 60 s, clamped to 48 h / 600,000 renewal window before a lease ends (at most half a lease) |
| `stats_directory` | Empty (off). An existing directory the service may write: one file of daily counts per UTC day, see [Daily statistics](#daily-statistics) |
| `address`, `certificate_name`, `ca_file`, `certificate_sha256` | Health/client numeric endpoint; name with no CA file or pin selects system CA trust; explicit pin takes precedence over CA/name; no insecure mode |

Public token-free publishing trades easy guest access for slot availability:
with the defaults, thirty-two IPv6 /64 prefixes can hold all sixty-four unpaired
session slots by publishing two invitations per prefix and republishing at expiry.
Admission and byte quotas bound the work but do not establish player identities.
Operators can enable `require_access_token=1` for controlled publisher access, or
tune `max_sessions`, `unpaired_sessions_per_ip` and admission lifetime to their
community's capacity. This is the documented cost of the public token-OFF policy.

The same client fields appear in `NetworkIntroductionOptions`; its access token
is used only by publish, and join sends the code and identity alone; application code
constructs `NetworkGnsIntroduction`, publishes or joins, waits for the host's
paired rendezvous, then supplies that endpoint to `GnsTransport`.
Identities are unauthenticated, self-asserted claims from publishers and
join-code holders, bound to their TLS connection. They do not prove players or
accounts. The server can observe signals and
owns TURN credential issuance; trust the chosen operator. Pin rotation requires
distributing the new fingerprint over a trusted channel. CA mode requires a
certificate with the correct DNS/IP name. Server restart or a signalling TCP
disconnect releases the pair; established GNS data connections follow the
adapter's existing signalling-outage behavior. Reconnect UI is outside this slice.

Upgrade by stopping the process, replacing the executable/container with a
validated build, retaining the private config/certificate/key, and starting it
again. Active introductions are in memory and are lost on restart. Rotate the
access token and TURN secret if leaked; outstanding TURN credentials may remain
usable until expiry unless coturn is restarted or explicitly revokes them.
Rotate/renew the certificate before its one-year expiry. Archive/rotate the
sanitized text log with the operator's normal tools; the binary does not rotate
logs itself. No scheduled task, DNS record, purchase or firewall change is part
of startup.

### Is anybody using it?

The service prints `relay usage connections=<n> rooms=<n>` to its standard output when either count changes, sampled every ten
seconds. The last such line is the current use. `connections` counts directory, menu, room and invitation connections (a player
holds one or two), never health probes; `rooms` counts rooms with an open signalling scope, started matches included. The line holds
counts only. Update when the last line reads `connections=0 rooms=0`; otherwise wait, because a restart ends every room.

How many players that is can only be narrowed down: at least half of `connections`, rounded up, and at most all of them. A player
browsing the room list holds two (directory and menu). A player in a room holds one, and a second one for as long as the game keeps
the directory open. Nine players in one match can show 11 connections.

### Daily statistics

Off by default. Set `stats_directory` to an existing directory that the service's user may write, and the service keeps one small
file of counts per UTC day there, `relay-stats-YYYY-MM-DD.json`. Read them on the host; both commands only read the files, need no
running service and open no port:

```sh
docker exec eawr-relay eawr_relay_server --stats --config /config/relay.local.conf        # the last 14 days and today so far
docker exec eawr-relay eawr_relay_server --stats-line --config /config/relay.local.conf   # yesterday in one line, for a mail
```

A container needs a second, writable mount for it next to the read-only config, for example
`--mount type=bind,source=/srv/eawr/stats,target=/stats` with `stats_directory=/stats`. See the checks below first.

| Field | Counts |
| --- | --- |
| `rooms`, `matches` | rooms whose host attached; rooms in which the host pressed Start |
| `joins`, `reconnects` | guests who took a seat, also a seat of a started match the host gave them; seats attached again in a started match after a link between players broke. Every player who has to reconnect counts, also one who never left, so this is a measure of broken links and not of returning players |
| `invitations`, `invitations_joined` | two-player invitation codes handed out (the path without a room); those somebody used |
| `peak_connections`, `peak_rooms` | the most in use at the same moment, as in the usage line above; what is open at midnight counts in the new day too |
| `signal_bytes` | introduction messages passed between players. This is **not** game traffic |
| `unique_ips_min`, `unique_ips_max` | different addresses that used the service (IPv4 address or IPv6 /64). Equal, unless the service restarted that day |
| `unique_ips_capped` | `true` when more than 65,536 addresses came; the count stopped there and reads `65536+` |
| `restarts`, `complete` | how often the counting was taken up again that day; whether the service was running when the day ended |

* **Not visible here.** Whether a match ran directly or over TURN, and how many bytes TURN carried. That traffic never passes
  through this service and no client reports it. Ask the TURN provider for totals.
* **Not players.** Players behind one router share an address, and one player may use several.
* **What is kept.** Only the fields above and the date. No address, hash, key, name, code or content is written or logged.
* **How addresses are counted.** For each address in use today the service holds a 16-byte HMAC-SHA256 in memory. The random key is
  made at start and at midnight UTC, is never written, and is overwritten together with dropping the hashes at midnight UTC and at a
  clean stop. If no secure random key can be made, the number is `null`; there is no weaker fallback.
* **How long.** The service removes its own day files after 400 days, at start and at midnight. It touches no other file.
* **Restarts.** The file is rewritten every five minutes, at midnight and at a clean stop; a crash loses at most five minutes. After a
  restart the counts go on in the same file. The old key is gone, so the addresses of before and after cannot be compared and the
  number becomes a range.
* **One directory per service.** Two running services must not share a `stats_directory`: each would overwrite the other's counts.
* **Failures.** If the file cannot be written, the log gets one `EAWR-NET-1560` and the service keeps serving players.

#### Before switching the statistics on

1. **A directory of its own.** Create it for the service's user alone, never a shared one such as `/tmp`:
   `install -d -o 10001 -g 10001 -m 0700 /srv/eawr/stats`. Somebody else who can write there could plant false numbers, or a link
   that makes the service overwrite another of its files.
2. **No core dumps.** A dump of the running service holds player addresses, with or without statistics. Start the container with
   `--ulimit core=0`. Linux ignores that limit when `/proc/sys/kernel/core_pattern` starts with `|`, because the dump then goes to a
   program on the host: turn that handler off too (for systemd-coredump, `Storage=none` and `ProcessSizeMax=0` in `coredump.conf`).
3. **The TURN server's own log.** The statistics say nothing about coturn, which logs by itself. Check whether its log holds player
   addresses, and how long it is kept.
4. **IPv6 players.** Depending on Docker's network setup, players on IPv6 can all arrive under Docker's own gateway address. They
   then count as one address and also share the per-address limits. Connect once over IPv6 and look at the address the container
   sees before trusting `unique_ips`.


## Activity in the log

Next to its warnings (stderr) the server writes what it does to stdout, each line stamped with the UTC time:

    2026-01-02T03:04:05Z session 12 opened
    2026-01-02T03:04:09Z session 12 paired
    2026-01-02T03:04:41Z room 3 seat 2 attached
    2026-01-02T03:05:00Z turn credentials issued=4 renewed=2 revoked=1 failed=0 (provider cloudflare)
    2026-01-02T03:05:00Z refused connections_per_ip=0 accept_rate=7 unpaired_sessions=1 capacity=0
    2026-01-02T03:06:12Z session 12 closed (lease ended)

* **Numbers.** Sessions and rooms are counted from 1 since the process started, and a seat is its slot in the room. They
  belong to this log only: no line holds a join code, room name, player identity, address, TURN username or secret.
* **`turn credentials`.** Once a minute, only when something was counted, and once more on a clean stop. `issued` counts the
  credentials the provider gave for a pairing or a room member, `renewed` those for a lease renewal, `revoked` the ones
  withdrawn at the provider (Cloudflare only) and `failed` every call that gave nothing, a call refused by the server's own
  call cap included. With `provider cloudflare`, `issued` above zero shows that Cloudflare made the credentials the players got;
  whether their traffic then used TURN is decided between the two players and is not visible here.
* **`refused`.** Once a minute, only when a client was turned away: at the connection limit of its address
  (`connections_per_ip`), at `accepts_per_minute` (`accept_rate`), at `unpaired_sessions_per_ip`, or because the whole server
  was full (`capacity`: `max_connections`, `max_sessions`, or too many new addresses at once).
* **Bound.** At most 240 session and room lines a minute. What is left out is counted: `activity lines suppressed=N`.

## Capacity

A browsing player holds two connections to the relay: the room directory and the menu channel. A room member
holds one or two (the room, and the directory while it is open), so plan with two. `max_connections` therefore counts connections, not players, and the defaults
(1,024 connections, 512 sessions, 512 menu members, 120 TURN calls per minute) carry about 512 concurrent players.
Per-address limits (`connections_per_ip`, `accepts_per_minute`) do not scale with the totals and stay as they are.

| Limit | Default | Hard cap | Notes |
| --- | --- | --- | --- |
| `max_connections` | 1,024 | 4,096 | about 2,048 players at two connections each |
| `max_sessions` | 512 | 2,048 | rooms and signalling sessions |
| `menu_max_members` | 512 | 1,024 (accepted up to 4,096, then clamped to the roster size a client decodes) | menu list is full beyond it |
| `cloudflare_turn_calls_per_minute` | 120 | 600 | one full room costs about 20 provider calls |

* **Open files.** Each connection is one file descriptor, plus a few for the listener and logs. The container's
  open-files limit must be at least 4,096 (`--ulimit nofile=4096:4096` on `docker run`, or `ulimits: nofile:
  {soft: 4096, hard: 4096}` in a compose file); a runtime default of 1,024 equals the connection default and
  refuses connections below it. Keep the open-files limit above `max_connections` with headroom (at least
  `max_connections` + 64); raise both together.
* **Memory.** Output queues are bounded by `max_connections` times `queue_bytes` (1,024 x 256 KiB = 256 MiB at the
  defaults) in the worst case where every client stalls; plain browsing is far below that (the load smoke measured about 58 MiB resident with 1,024
  idle directory and menu connections open on Linux). Leave the container a memory limit of at least 1 GiB at the defaults.
* **CPU.** The deployment default is `--cpus 1.5`. CPU use under load has not been measured yet; watch `docker stats`
  during a busy hour and raise the cap if the relay stays near it.
* **Replacing the container.** The limits live on the `docker run` line (or the compose file), not in the image: a
  new or swapped container must keep `--ulimit nofile=4096:4096` and `--memory 1g` (and `--cpus`), or it falls back to
  the runtime defaults and refuses connections early.
* **What to raise first.** Watch the refusals in the logs. When connections run out, raise `max_connections` (and
  the open-files limit and memory with it, up to 4,096). Raise `max_sessions` with it to keep the 2:1 ratio. Raise
  `cloudflare_turn_calls_per_minute` when pairings are delayed in busy hours. Leave the per-address limits alone
  unless a legitimate network (a school, a LAN party) is refused.
* **Restarts.** Restarting the relay drops every pending invitation, room and lobby state; clients reconnect and
  recreate their rooms. Apply configuration changes at a quiet moment.
* **Load smoke.** `python tools/net/relay_load_smoke.py <path to eawr_relay_server>` starts a local relay with its
  defaults and opens directory plus menu connections for 64, 128, 256 and 512 simulated players (each from its own
  loopback address), then a couple of players past the cap. It prints accepted and refused connections, the relay's memory
  and the first failure per step. It never contacts a deployed relay. The CTest `net_relay_load_smoke` runs a small
  version of it.
* **Beyond one process.** One relay process is the unit of scaling. Running several instances (for example one per
  supported version behind a front router) is tracked as a separate scaling plan; sharing one directory between
  processes would be a larger change.

## Directory and chat limits

The same optional TLS service hosts the always-on room directory. No accounts
or global chat are configured. Directory rooms use the `max_sessions` cap
independently of paired introductions; principal history is bounded to four
entries per configured connection slot, with at most four new principals per
prefix per minute and two concurrent rooms per prefix. Resumes and listings do
not consume that creation quota. Disconnected history lasts 60 seconds,
and rooms expire unless their owner renews the 30-second lease (client cadence:
10 seconds). Pages contain at most 50 rooms, queried at most once per second per
principal. Starting/closed rooms cannot admit new guests.

Private admission stores salted PBKDF2-HMAC-SHA256 hashes with 120,000 iterations,
never plaintext. Passwords are limited to 128 bytes. Five failed attempts per
prefix per rolling minute trigger a 60-second cooldown shared with aliases;
every hash (including successful publish/join) counts toward a four/minute prefix
cap, per-room verification is capped at 30/minute, and all hashes at 128/minute.
The fixed iteration count is a deliberate bound for short-lived room passwords.
PBKDF2 runs on one worker with at most 16 outstanding copied jobs; the relay
owner remains available for I/O and alone commits current-state admission.
Room IDs retain their long-form exemption from the global alias guess cap.

Room chat keeps 200 sanitized lines, at most 128 UTF-8 bytes each, with one send
per second per principal. Member names are capped at 20 bytes and room rosters
at 64 seats. The host may remove a guest from chat; operator integrations may
invoke `RelayServer::remove_chat_member` on the poll owner thread. Both deny
chat reads/writes while leaving the seat reserved until leave/disconnect.
Directory operation/byte budgets default to 2,048 requests and 8 MiB/minute per
prefix, independent of legacy signalling's 120 requests and 1 MiB/minute. At
default capacity a distributed fill needs at least 256 prefixes for all 512 rooms,
and 1,024 at sustained creation rates (512 in a boundary burst) for 4,096 principal
history slots; a prefix is not a verified account. Use directory budgets to control egress,
and coturn limits separately for game traffic. Do not add passwords, principal
or ownership capabilities, peer addresses, or rejoin secrets to logs/metrics.
The [service contract](../net-relay-server.md#room-directory-private-admission-and-room-chat)
documents directory framing, diagnostics, resources and client/source APIs.

## N-peer room limits

The room scope shares the TLS listener (see [the service contract](../net-relay-server.md#n-peer-rooms-signalling-scope)).
Operator-visible limits:

* A room has 2..9 members and its capacity is fixed when the host opens it. The
  directory still lists rooms up to 64 seats; only 2..9 can open a signalling scope.
* Each member holds up to two connections (directory and room), so a prefix needs
  `connections_per_ip` of at least 18 for nine members behind one NAT (the default).
  Raise `max_connections` (default 1,024, cap 4,096) to host more than 56 full rooms
  at two connections per member.
* Per-member room budgets (`room_operations_per_member_per_minute`,
  `room_bytes_per_member_per_minute`) replace the legacy 120-operation budget for
  room traffic. Output queues stay per connection (256 KiB, 64 frames), so total
  queue memory is bounded by `max_connections` times `queue_bytes`.
* TURN credentials are issued per member. With the Cloudflare provider a full room
  costs about 20 provider calls over its life (nine generates, nine revokes, one
  pair per kick, refused newcomer or reattach); at the default
  `cloudflare_turn_calls_per_minute` of 120 that serves roughly six full rooms
  filling per minute. Raise it on busy servers.
* **coturn credentials cannot be revoked.** A kicked or refused member keeps the
  right to allocate until its credential expires (`max_session_lifetime_ms` plus the
  60-second margin, clamped to 48 hours).
  Coturn's `user-quota` and `max-bps` bound the residual; lowering
  `max_session_lifetime_ms` also caps match length. Rotating coturn's shared
  secret would end every live allocation.
* A started match survives its directory row and a lost host: the room lives on
  until its lease ends (renewed by any member), everyone has left, or the held
  seats time out.
