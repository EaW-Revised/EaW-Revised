"""Seat claims (hot join) against the real relay program: a stranger in a process of its own takes a seat of a started match.

Raw wire, no GNS and no game, so it also checks a relay built alone from the Dockerfile's inputs. Waits of a minute and more are
left to relay_claim_tests.cpp, which has a clock of its own. usage: relay_claim_processes.py <eawr_relay_server> <artifact directory>
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import signal
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import threading

from relay_server_processes import field, receive, send, text

ERROR, FORWARDED = 9, 40
OPENED, ATTACH, ATTACHED, ROSTER, SIGNAL, LOCK, REATTACH, ACK = 35, 36, 37, 38, 39, 44, 45, 47
PROBE, READY, ALLOW, ALLOWED, SEAT, PARKED, NOTICE, ANSWER, CLOSED, RESULT, RUNNING, RUNNING_PAGE, OFFERS = range(58, 71)
CLAIM_VERSION = 3
VACANT, IN, HELD = 0, 2, 3  # seat states of a roster
POSIX = os.name != "nt"  # only there can a test stop the program cleanly, which writes the day's statistics
HOST, PRIVATE_HOST, LOUD = "127.0.0.1", "127.0.0.31", "127.0.0.66"


def u32(*values: int) -> bytes:
    return struct.pack(f"!{len(values)}I", *values)


class Body:
    def __init__(self, raw: bytes):
        self.raw = raw

    def number(self) -> int:
        value = struct.unpack("!I", self.raw[:4])[0]; self.raw = self.raw[4:]; return value

    def text(self) -> str:
        value, self.raw = field(self.raw); return value


class Peer:
    """One TLS connection. `roster` is the newest player list; other frames than the awaited one stay in `kept`."""

    def __init__(self, port: int, ca: str, source: str):
        native = socket.create_connection(("127.0.0.1", port), timeout=20, source_address=(source, 0))
        self.stream = ssl.create_default_context(cafile=ca).wrap_socket(native, server_hostname="localhost")
        self.kept: list[bytes] = []
        self.roster: list[tuple[int, str]] = []  # state and identity of every seat

    def send(self, kind: int, payload: bytes = b"") -> "Peer":
        send(self.stream, kind, payload); return self

    def next(self) -> bytes:
        frame = receive(self.stream)
        if frame[1] == ROSTER:
            body = Body(frame[2:]); body.number(); body.number(); body.number()  # revision, capacity, started
            self.roster = [(body.number(), body.text()) for _ in range(body.number())]
        return frame

    def take(self, kind: int) -> Body:
        for index, frame in enumerate(self.kept):
            if frame[1] == kind:
                return Body(self.kept.pop(index)[2:])
        while True:
            frame = self.next()
            if frame[1] == kind:
                return Body(frame[2:])
            assert frame[1] != ERROR, f"waited for {kind}, refused with {struct.unpack('!I', frame[2:])[0]}"
            if frame[1] != ROSTER:
                self.kept.append(frame)

    def error(self) -> int:
        while True:
            frame = receive(self.stream)
            if frame[1] == ERROR:
                return struct.unpack("!I", frame[2:])[0]

    def numbers(self, kind: int, count: int) -> tuple[int, ...]:
        body = self.take(kind); values = tuple(body.number() for _ in range(count))
        assert body.raw == b"", (kind, body.raw); return values

    def until_seat(self, seat: int, state: int, identity: str) -> None:
        while not self.roster or self.roster[seat] != (state, identity):
            frame = self.next()
            assert frame[1] != ERROR, "the connection ended"
            if frame[1] != ROSTER:
                self.kept.append(frame)

    def close(self) -> None:
        self.stream.close()


def attached(body: Body) -> dict:
    seat, capability, identity, alias = body.number(), body.text(), body.text(), body.text()
    uri, user, password = body.text(), body.text(), body.text()
    return dict(seat=seat, capability=capability, identity=identity, alias=alias, uri=uri, user=user, password=password)


def claim(room: str, identity: str, password: str = "", faction: int = 1, kind: int = 0) -> bytes:
    return b"".join(text(value) for value in (room, password, identity, "Nova Stranger", "proof-build", "proof-content")) + u32(faction, kind)


def rows(body: Body, running: bool) -> dict[str, dict]:
    if running:
        assert body.number() == 0x484A0001
    assert body.text() == "", "one page"
    found = {}
    for _ in range(body.number()):
        room = body.text(); words = [body.text() for _ in range(8)]
        if running:
            assert (words[7], words[2], words[4]) == ("Outer Rim", "proof-build", "proof-content")
        occupancy, capacity, _starting, _closed, private = (body.number() for _ in range(5))
        found[room] = dict(name=words[0], host=words[1], occupancy=occupancy, capacity=capacity, private=private, free=body.number() if running else 0)
    assert body.raw == b""; return found


def newcomer() -> None:
    """The stranger: asks, waits for the host, attaches with the grant and talks to the host. Secrets travel on stdin/stdout only."""
    port, ca, source = int(sys.argv[2]), sys.argv[3], sys.argv[4]
    order = json.loads(sys.stdin.read())
    # The stranger first reads what can be played, then asks for one of these factions.
    offers = Peer(port, ca, source).send(SEAT, claim(order["code"], order["identity"], faction=0)).take(OFFERS)
    assert (offers.number(), offers.text(), offers.text(), offers.text()) == (CLAIM_VERSION, "Outer Rim", "proof-build", "proof-content")
    assert (offers.number(), offers.number(), offers.text(), offers.number(), offers.raw) == (1, 1, "REBEL", 0, b""), "the host's list"
    asking = Peer(port, ca, source).send(SEAT, claim(order["code"], order["identity"]))
    assert asking.numbers(PARKED, 1) == (60000,), "the stranger hears how long the host has"
    result = asking.take(RESULT); assert result.number() == 0, "the host said yes"
    room, seat, capability = result.text(), result.number(), result.text()
    try:
        assert asking.stream.recv(1) == b"", "the relay closes the asking connection"
    except (ssl.SSLError, ConnectionError):
        pass
    member = Peer(port, ca, source).send(REATTACH, text(room) + text(capability) + text(order["identity"]))
    got = attached(member.take(ATTACHED))
    member.send(SIGNAL, u32(0) + b"stranger to host")
    answer = member.take(FORWARDED); assert (answer.number(), answer.text(), answer.raw) == (0, "proof-host", b"host to stranger")
    print(json.dumps(dict(got, room=room, granted=seat, grant=capability)))


def main() -> None:
    exe = str(Path(sys.argv[1]).resolve())
    artifacts = Path(sys.argv[2]); artifacts.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=artifacts) as temporary:
        directory = Path(temporary)
        cert, key, stats = directory / "cert.pem", directory / "key.pem", directory / "stats"
        stats.mkdir()
        subprocess.run([exe, "--generate-certificate", "--certificate-file", str(cert), "--key-file", str(key)], check=True, capture_output=True)
        turn_secret, password = "t" * 48, "proof-password"
        config = directory / "relay.local.conf"
        config.write_text(f"certificate_file={cert}\nkey_file={key}\nport=0\nroom_aliases=1\nstats_directory={stats}\n"
                          f"turn_uri=turn:127.0.0.1:3478\nturn_secret={turn_secret}\n", encoding="utf-8")
        environment = {name: value for name, value in os.environ.items() if not name.startswith("EAWR_RELAY_")}
        relay = subprocess.Popen([exe, "--config", str(config)], env=environment, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        peers: list[Peer] = []
        secrets = [turn_secret, password, "wrong-password", "127.0.0.", "Nova Stranger", "Proof match", "proof-host", "proof-build", "proof-content"]
        strangers = 0
        out = err = ""
        try:
            ready = relay.stdout.readline(); assert ready.startswith("relay ready port="), ready
            port, ca = int(ready.split("=")[1]), str(cert)
            log: list[str] = []
            reader = threading.Thread(target=lambda: log.extend(relay.stdout), daemon=True); reader.start()

            def connect(source: str) -> Peer:
                peers.append(Peer(port, ca, source)); return peers[-1]

            def stranger(room: str, identity: str, words: str = "") -> Peer:
                """Every stranger comes from an address of its own, so no wait of one counts for the next."""
                nonlocal strangers
                strangers += 1; secrets.append(identity)
                return connect(f"127.0.0.{100 + strangers}").send(SEAT, claim(room, identity, words))

            def refused(room: str, identity: str, words: str = "") -> int:
                return stranger(room, identity, words).numbers(RESULT, 1)[0]

            def publish(source: str, name: str, identity: str, words: str = "") -> tuple[Peer, Peer, str, dict]:
                lobby = connect(source).send(20, text("")); principal = lobby.take(30).text()
                metadata = b"".join(text(value) for value in (name, "Proof Host", "proof-build", "p", "proof-content", "m", "mode", "map"))
                lobby.send(22, text("") + metadata + u32(1, 4, 0, 0) + text(words) + text("") + text(""))
                reply = lobby.take(32); room, ownership = reply.text(), reply.text()
                host = connect(source).send(34, text(room) + text(ownership) + text(principal) + text(identity) + u32(1))
                opened = attached(host.take(OPENED)); secrets.extend([principal, room, ownership, opened["capability"], opened["user"], opened["password"]])
                return lobby, host, room, opened

            def allow(host: Peer, on: int, free: int) -> None:
                game = text("Outer Rim") + text("proof-build") + text("proof-content")
                assert host.send(ALLOW, u32(CLAIM_VERSION, on, free) + game + u32(1, 1) + text("REBEL") + u32(0)).numbers(ALLOWED, 2) == (on, free)

            def notice(host: Peer) -> tuple[int, str]:
                body = host.take(NOTICE); number, identity = body.number(), body.text()
                assert [body.text() for _ in range(3)] == ["Nova Stranger", "proof-build", "proof-content"]
                body.number(); body.number()  # the faction, and how it was on offer
                assert body.raw == b"", "the host is told nothing else, so no address and no password"
                return number, identity

            lobby, host, room, opened = publish(HOST, "Proof match", "proof-host")
            alias = opened["alias"]; assert re.fullmatch("[A-Z0-9]{4}", alias), "a code for the match"
            if not alias.isdigit():
                secrets.append(alias)
            guests = []
            for index in (1, 2):
                guest = connect(f"127.0.0.{10 + index}").send(ATTACH, text(alias) + text("") + text(f"proof-guest-{index}"))
                guests.append((guest, attached(guest.take(ATTACHED)))); assert guests[-1][1]["seat"] == index
                secrets.extend([f"proof-guest-{index}", guests[-1][1]["capability"], guests[-1][1]["user"], guests[-1][1]["password"]])
            host.send(LOCK).take(ACK)

            # Asking the relay costs nothing, and a match is closed until its host says otherwise.
            assert connect(HOST).send(PROBE).numbers(READY, 1) == (CLAIM_VERSION,)
            assert refused(room, "proof-early") == 1820
            assert host.send(ALLOW, u32(1, 2)).numbers(ALLOWED, 2) == (0, 0), "a host of the first version keeps its room"
            assert refused(room, "proof-old-host") == 1820, "and nobody new comes in"
            allow(host, 1, 2)
            assert [state for state, _ in host.roster] == [IN, IN, IN, VACANT], host.roster
            listed = rows(connect(HOST).send(RUNNING, text("") + u32(50)).take(RUNNING_PAGE), True)
            assert listed == {room: dict(name="Proof match", host="Host", occupancy=3, capacity=4, private=0, free=2)}, listed
            assert rows(lobby.send(21, text("") + u32(50)).take(31), False) == {}, "released clients' list has no started match"
            assert refused("a" * 32, "proof-lost") == 1772 and refused("ZZZ9" if alias != "ZZZ9" else "ZZZ8", "proof-lost") == 1523
            assert refused(room, "proof-guest-1") == 1774, "nobody asks under a player's identity"
            allow(host, 1, 2); assert not [frame for frame in host.kept if frame[1] == NOTICE], "the host heard of none of these"

            # Handover: a player's connection is lost, a stranger in another process asks by code and gets the seat.
            guests[0][0].close(); host.until_seat(1, HELD, "proof-guest-1"); secrets.append("proof-stranger")
            process = subprocess.Popen([sys.executable, __file__, "--newcomer", str(port), ca, "127.0.0.21"],
                                       stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            process.stdin.write(json.dumps(dict(code=alias, identity="proof-stranger"))); process.stdin.close(); process.stdin = None
            try:
                number, identity = notice(host); assert identity == "proof-stranger"
                allow(host, 1, 2); assert host.roster[1] == (HELD, "proof-guest-1"), "nothing moves before the host answers"
                host.send(ANSWER, u32(number, 1, 1, 0)); assert host.numbers(CLOSED, 3) == (number, 0, 1)
                signalled = host.take(FORWARDED)
                assert (signalled.number(), signalled.text(), signalled.raw) == (1, "proof-stranger", b"stranger to host")
                assert host.roster[1] == (IN, "proof-stranger"), host.roster
                host.send(SIGNAL, u32(1) + b"host to stranger")
                printed, complaint = process.communicate(timeout=20)
            finally:
                if process.poll() is None:
                    process.kill(); process.wait(timeout=5)
            assert process.returncode == 0, complaint
            got = json.loads(printed); secrets.extend([got["grant"], got["user"], got["password"]])
            assert (got["room"], got["granted"], got["seat"], got["identity"]) == (room, 1, 1, "proof-stranger")
            assert got["grant"] == got["capability"] != guests[0][1]["capability"] and got["user"], "a capability and relay credentials of its own"
            for identity in ("proof-guest-1", "proof-stranger"):
                old = connect("127.0.0.11").send(REATTACH, text(room) + text(guests[0][1]["capability"]) + text(identity))
                assert old.error() == 1773, "the former player's capability is dead, whatever the name"

            # The player comes back while the host still thinks: the return wins.
            guests[1][0].close(); host.until_seat(2, HELD, "proof-guest-2"); asking = stranger(room, "proof-late"); number, _ = notice(host)
            back = connect("127.0.0.12").send(REATTACH, text(room) + text(guests[1][1]["capability"]) + text("proof-guest-2"))
            returned = attached(back.take(ATTACHED)); assert returned["seat"] == 2; secrets.extend([returned["user"], returned["password"]])
            host.send(ANSWER, u32(number, 1, 2, 0))
            assert asking.take(PARKED) and asking.numbers(RESULT, 1) == (1825,) and host.numbers(CLOSED, 3) == (number, 1825, 0)

            # A no with a reason, a second person meanwhile, and a stranger who goes away.
            asking = stranger(room, "proof-other-build"); number, _ = notice(host)
            assert refused(room, "proof-second") == 1821, "one at a time"
            host.send(ANSWER, u32(number, 0, 0, 1826)); asking.take(PARKED)
            assert asking.numbers(RESULT, 1) == (1826,) and host.numbers(CLOSED, 3) == (number, 1826, 0)
            asking = stranger(room, "proof-gone"); number, _ = notice(host); source = f"127.0.0.{100 + strangers}"; asking.close()
            assert host.numbers(CLOSED, 3) == (number, 1829, 0)
            assert connect(source).send(SEAT, claim(room, "proof-gone-2")).numbers(RESULT, 1) == (1547,), "and has to wait"
            # A guest cannot answer or open the match; that connection ends and nobody else's.
            asking = stranger(room, "proof-guest-says-yes"); number, _ = notice(host)
            assert back.send(ANSWER, u32(number, 1, 3, 0)).error() == 1773

            # The host's connection is lost with a claim open; afterwards the match takes people again without being told.
            host.close(); asking.take(PARKED); assert asking.numbers(RESULT, 1) == (1824,)
            host = connect(HOST).send(REATTACH, text(room) + text(opened["capability"]) + text("proof-host"))
            again = attached(host.take(ATTACHED)); assert again["seat"] == 0; secrets.extend([again["user"], again["password"]])
            asking = stranger(alias, "proof-after"); number, _ = notice(host)
            host.send(ANSWER, u32(number, 0, 0, 1822)); asking.take(PARKED); assert asking.numbers(RESULT, 1) == (1822,)

            # A private match: the host is asked only after the right password.
            _, private_host, private_room, _ = publish(PRIVATE_HOST, "Proof private", "proof-private-host", password)
            private_host.send(LOCK).take(ACK); allow(private_host, 1, 3)
            assert refused(private_room, "proof-no-word") == 1546 and refused(private_room, "proof-bad-word", "wrong-password") == 1546
            allow(private_host, 1, 3); assert not [frame for frame in private_host.kept if frame[1] == NOTICE]
            asking = stranger(private_room, "proof-right-word", password); number, _ = notice(private_host)
            allow(private_host, 0, 0); asking.take(PARKED)
            assert asking.numbers(RESULT, 1) == (1820,), "closing the match ends an open claim"
            assert set(rows(connect(PRIVATE_HOST).send(RUNNING, text("") + u32(50)).take(RUNNING_PAGE), True)) == {room}

            # Broken and endless requests end their own connection; the match goes on.
            assert connect(LOUD).send(SEAT, claim(room, "two words")).error() == 1521
            assert connect(LOUD).send(SEAT, claim(room, "proof-long") + b"x" * 1024).error() == 1521
            loud = connect(LOUD).send(RUNNING, text("") + u32(50)); loud.take(RUNNING_PAGE); ended = 0
            for _ in range(40):  # 16 at a time stays below the relay's 64 queued frames; 512 requests a minute are allowed
                try:
                    for _ in range(16):
                        loud.send(PROBE)
                    for _ in range(16):
                        frame = receive(loud.stream)
                        if frame[1] == ERROR:
                            ended = struct.unpack("!I", frame[2:])[0]; break
                        assert frame[1] == READY
                except (OSError, EOFError):
                    ended = ended or -1
                if ended:
                    break
            assert ended in (1525, -1), f"the flood ends with its own budget, not {ended}"
            asking = stranger(room, "proof-last"); number, _ = notice(host)
            host.send(ANSWER, u32(number, 1, 3, 0)); asking.take(PARKED); result = asking.take(RESULT)
            assert result.number() == 0 and result.text() == room and result.number() == 3, "the match next to the flood still takes people"
            secrets.append(result.text())
        finally:
            for peer in peers:
                peer.close()
            if POSIX:
                relay.send_signal(signal.SIGTERM)
            else:
                relay.terminate()
            try:
                relay.wait(timeout=10)
            except subprocess.TimeoutExpired:
                relay.kill(); relay.wait(timeout=5)
            err = relay.stderr.read()
        reader.join(timeout=5); out = ready + "".join(log)
        assert not POSIX or relay.returncode == 0, (relay.returncode, err)
        lines = [re.sub(r"^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ ", "", line) for line in out.splitlines()]
        assert "room 1 seat 1 lost" in lines and lines.count("room 1 seat 1 attached") == 2, "the log has the handover as a lost and a filled seat"
        written = out + err + "".join(path.name + path.read_text(encoding="ascii") for path in stats.iterdir())
        leaked = [index for index, secret in enumerate(secrets) if secret and secret in written]
        assert not leaked, f"the relay wrote test values {leaked}"  # by number: the values are secrets
        files = list(stats.iterdir())
        if POSIX and len(files) == 1:  # a run over midnight UTC splits the day
            day = json.loads(files[0].read_text(encoding="ascii"))
            assert (day["rooms"], day["matches"], day["joins"], day["reconnects"]) == (2, 2, 3, 2), day  # the stranger is a join
    print("Relay seat claim process contracts passed")


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--newcomer":
        newcomer()
    else:
        main()
