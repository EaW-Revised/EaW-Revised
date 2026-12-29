"""#3912: two real GNS processes relayed through a TURN server that lets permissions and allocations expire.

The session that failed on the real route went quiet about 300 s after the pair connected: GNS only created TURN
permissions when a new peer address appeared and never refreshed them, so coturn stopped forwarding in both directions
while the connection still said Connected. This runs the same shape with a server lifetime of a few seconds, long
enough for several expiries, and requires the frames to keep flowing in both directions.

The `nonce` case rotates the server nonce every two seconds, so each Refresh and CreatePermission is answered with
438 Stale Nonce first; the client has to repeat it with the new nonce or the relay lapses after one lifetime.

The `denied` case advertises a CGNAT candidate beside the real relay candidate. The server rejects a whole request
containing it with 403, as coturn does: the allowed peer must still be refreshed and deliver frames across expiries.

The `timeout` case answers no CreatePermission for the first PERMISSION_OUTAGE seconds, longer than one whole STUN
retransmit chain (about 5.3 s). The client must ask again soon after the chain gives up: the ICE checks that need the
permission do not wait for the 30 s retry of a refused address. Those checks have used up their own sends by then, so the
client must also repeat them once the permission is granted (#12881).
The `relay-only-host` and `relay-only-guest` cases set relay-only ("Hide my IP") on one peer while the other allows every
candidate and also advertises a witness socket of this test. The pair must be relayed for both, and the witness must be
reached from the TURN server only: a packet from any other port shows the relay-only player's own address to the peer.

Usage: gns_turn_processes.py <net_gns_introduced_tests>
    [permission|silent|nonce|denied|timeout|relay-only-host|relay-only-guest]
"""
import os
import queue
import re
import socket
import subprocess
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gns_turn_server import TurnServer, lan_address  # noqa: E402

SECONDS = 20
LIFETIME = 6
PERMISSION_OUTAGE = 6.5


class Witness(threading.Thread):
    """A UDP socket that records who sends to it and never answers."""

    def __init__(self, host):
        super().__init__(daemon=True)
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.socket.bind((host, 0))
        self.socket.settimeout(0.1)
        self.port = self.socket.getsockname()[1]
        self.sources = set()
        self.stopping = threading.Event()

    def run(self):
        while not self.stopping.is_set():
            try:
                self.sources.add(self.socket.recvfrom(65535)[1])
            except OSError:  # a timeout, or Windows reporting an ICMP refusal
                continue

    def stop(self):
        self.stopping.set()
        self.join(timeout=5)
        self.socket.close()


def run_case(executable, mode):
    address = lan_address()
    if address is None:
        print("No non-loopback IPv4 address: relayed TURN case skipped")
        return 77
    silent = mode == "silent"
    seconds = 40 if mode == "denied" else SECONDS
    # `silent`: nothing expires, but the path dies for good a few seconds after the first relayed packet.
    # `timeout`: nothing expires either, so only the first permission is under test.
    lifetime = 3600 if mode in ("silent", "timeout") else LIFETIME
    server = TurnServer(address, allocation_lifetime=lifetime,
                        permission_lifetime=lifetime, blackhole_after=5 if silent else None,
                        permission_outage=PERMISSION_OUTAGE if mode == "timeout" else 0.0,
                        nonce_lifetime=2 if mode == "nonce" else None,
                        denied_peers={"100.64.0.1"} if mode == "denied" else ())
    server.start()
    turn = f"{address}:{server.port}"
    one_sided = mode in ("relay-only-host", "relay-only-guest")
    witness = Witness(address)
    witness.start()
    extra = [] if mode == "permission" else [mode, str(witness.port)] if one_sided else [mode]
    processes = []
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0

    def start(*args):
        child = subprocess.Popen([executable, *args], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, text=True, creationflags=flags)
        processes.append(child)
        return child

    try:
        broker = start("broker")
        first_line = queue.Queue()
        threading.Thread(target=lambda: first_line.put(broker.stdout.readline()), daemon=True).start()
        line = first_line.get(timeout=15)
        if line.startswith("GNS disabled"):
            broker.wait(timeout=5)
            print(line.strip())
            return 77
        port = str(int(line.strip()))
        peers = [start("turn-peer", str(role), port, turn, str(seconds), *extra)
                 for role in range(2)]
        failed = False
        outputs = []
        for child in peers + [broker]:
            output, _ = child.communicate(timeout=110)
            outputs.append(output)
            print(output, end="")
            failed = failed or child.returncode != 0
        for entry in server.statistics():
            print(f"TURN allocation {entry}")
        if mode == "timeout":
            print(f"TURN permission outage {PERMISSION_OUTAGE} s: {server.permission_requests_lost} requests lost, "
                  f"first answer {server.permission_recovered_after} s after it ended")
        if one_sided:
            relays = {(address, entry["relay_port"]) for entry in server.statistics()}
            print(f"The witness saw {len(witness.sources)} sender(s)")
            if not witness.sources:
                print("The relay-only peer never checked the witness, so the test proves nothing", file=sys.stderr)
                failed = True
            if witness.sources - relays:
                print(f"The relay-only peer showed its own address: {sorted(witness.sources - relays)}", file=sys.stderr)
                failed = True
        if failed:
            return 1
        if silent:
            return 0
        if mode == "timeout":
            recovered = server.permission_recovered_after
            # Both chains lost all five sends; a retry is due 2 s after a chain ends, and its own resends stay sparse.
            if server.permission_requests_lost < 10 or recovered is None or recovered > 5:
                print("Expected both permission chains to time out and a prompt retry", file=sys.stderr)
                return 1
            if server.permission_requests_lost > 24:
                print("Expected bounded retries during the outage", file=sys.stderr)
                return 1
            return 0
        if one_sided:
            routes = [re.search(r"^ROUTE seat=\d turn_only=\d route=relayed received=(\d+)$", output, re.MULTILINE)
                      for output in outputs[:2]]
            if not all(routes):
                print("A peer did not report its route", file=sys.stderr)
                return 1
            frames = sum(int(match[1]) for match in routes)
            carried = sum(entry["relayed"] + entry["sent"] for entry in server.statistics())
            print(f"One-sided {mode}: {frames} frames received, {carried} packets through TURN")
            # Every frame needs at least one packet, so fewer packets than frames means frames went past the relay.
            if carried < frames:
                print("The frames did not go through the TURN server", file=sys.stderr)
                return 1
            return 0
        if mode == "denied":
            allocations = server.statistics()
            if len(allocations) != 2 or any(entry["permission_denials"] < 2 or entry["max_permission_peers"] != 1
                    or not entry["permission_successes"] or min(entry["permission_successes"].values()) < 3
                    for entry in allocations):
                print(f"Expected isolated 403 retries and repeated allowed-IP refreshes, got {allocations}", file=sys.stderr)
                return 1
        if mode == "nonce":
            print(f"TURN stale nonce replies: {server.stale_nonce_replies}")
            refreshes = [entry for entry in server.statistics() if entry["refreshes"] >= 3]
            if server.stale_nonce_replies < 6 or len(refreshes) != 2:
                print(f"Expected stale nonces to be answered and both allocations refreshed repeatedly, got "
                      f"{server.stale_nonce_replies} stale replies and {server.statistics()}", file=sys.stderr)
                return 1
        # Both pairs must have repeated CreatePermission: one per half lifetime, at least three over the run.
        refreshed = [entry for entry in server.statistics() if entry["permission_requests"] >= 3]
        if len(refreshed) != 2:
            print(f"Expected both allocations to refresh their permission repeatedly, got {server.statistics()}",
                  file=sys.stderr)
            return 1
        return 0
    except (ValueError, queue.Empty, subprocess.TimeoutExpired) as error:
        print(f"Relayed TURN process test failed: {error}", file=sys.stderr)
        return 1
    finally:
        for child in processes:
            if child.poll() is None:
                child.kill()
                child.communicate(timeout=10)
        server.stop()
        witness.stop()


if __name__ == "__main__":
    started = time.monotonic()
    result = run_case(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else "permission")
    print(f"TURN relayed case finished in {time.monotonic() - started:.1f} s with {result}")
    raise SystemExit(result)
