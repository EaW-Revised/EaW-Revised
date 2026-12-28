"""The daily statistics of the real relay program: used from several addresses, stopped, started again, read with its own commands."""
from __future__ import annotations

import datetime
import json
import os
from pathlib import Path
import signal
import socket
import ssl
import struct
import subprocess
import sys
import tempfile

from relay_server_processes import field, receive, send, text

ADDRESSES = ["127.0.0.1", "127.0.0.21", "127.0.0.22", "127.0.0.23"]
POSIX = os.name != "nt"  # only there can a test stop the program cleanly, which writes the day so far


def main() -> None:
    exe = str(Path(sys.argv[1]).resolve())
    artifacts = Path(sys.argv[2]); artifacts.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=artifacts) as temporary:
        directory = Path(temporary)
        cert, key, stats = directory / "cert.pem", directory / "key.pem", directory / "stats"
        stats.mkdir()
        subprocess.run([exe, "--generate-certificate", "--certificate-file", str(cert), "--key-file", str(key)], check=True, capture_output=True)
        config = directory / "relay.local.conf"
        config.write_text(f"certificate_file={cert}\nkey_file={key}\nport=0\nstats_directory={stats}\n", encoding="utf-8")
        environment = {name: value for name, value in os.environ.items() if not name.startswith("EAWR_RELAY_")}
        context = ssl.create_default_context(cafile=str(cert))
        printed: list[str] = []
        secrets = ADDRESSES + ["stats-host", "stats-guest", "Stats room", "Alice"]

        def command(*arguments: str) -> str:
            done = subprocess.run([exe, *arguments], env=environment, capture_output=True, text=True, timeout=10)
            printed.append(done.stdout + done.stderr)
            assert done.returncode == 0, done
            return done.stdout

        def day_files() -> list[Path]:
            return sorted(stats.glob("relay-stats-*.json"))

        def session(addresses: list[str]) -> None:
            process = subprocess.Popen([exe, "--config", str(config)], env=environment, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            streams: list[ssl.SSLSocket] = []
            try:
                ready = process.stdout.readline(); printed.append(ready)
                port = int(ready.split("=")[1])

                def connect(source: str) -> ssl.SSLSocket:
                    native = socket.create_connection(("127.0.0.1", port), timeout=5, source_address=(source, 0))
                    streams.append(context.wrap_socket(native, server_hostname="localhost")); return streams[-1]

                host = connect(addresses[0]); send(host, 1, text("") + text("stats-host") + struct.pack("!II", 60000, 0))
                code, _ = field(receive(host)[2:]); secrets.append(code)
                guest = connect(addresses[1]); send(guest, 2, text(code) + text("stats-guest"))
                assert receive(host)[:2] == receive(guest)[:2] == b"\x02\x06"
                send(host, 3, bytes(1000)); assert receive(guest)[:2] == b"\x02\x07"
                menu = connect(addresses[2]); send(menu, 50, text("Alice")); assert receive(menu)[1] == 53
                lobby = connect(addresses[0]); send(lobby, 20, text("")); principal, _ = field(receive(lobby)[2:])
                metadata = b"".join(text(value) for value in ("Stats room", "Host", "build", "protocol", "content", "mod", "mode", "map"))
                send(lobby, 22, text("") + metadata + struct.pack("!IIII", 1, 2, 0, 0) + text("") + text("") + text(""))
                room, raw = field(receive(lobby)[2:]); ownership, _ = field(raw); secrets.extend([principal, room, ownership])
                member = connect(addresses[0]); send(member, 34, text(room) + text(ownership) + text(principal) + text("stats-host") + struct.pack("!I", 0))
                assert receive(member)[:2] == b"\x02\x23"
                health = command("--health", "--address", "127.0.0.1", "--port", str(port), "--ca-file", str(cert), "--certificate-name", "localhost")
                assert health.strip() == "healthy"
            finally:
                if POSIX:
                    process.send_signal(signal.SIGTERM)
                else:
                    process.terminate()
                out, err = process.communicate(timeout=10); printed.append(out + err)
                for stream in streams:
                    stream.close()
            assert not POSIX or process.returncode == 0, (process.returncode, err)

        session(ADDRESSES[:3])
        session([ADDRESSES[0], ADDRESSES[1], ADDRESSES[3]])
        files = day_files()
        assert files and {path.name for path in stats.iterdir()} == {path.name for path in files}, list(stats.iterdir())
        rows = [json.loads(path.read_text(encoding="ascii")) for path in files]
        assert all(set(row) == {"format", "date_utc", "complete", "restarts", "rooms", "matches", "joins", "reconnects", "invitations",
                                "invitations_joined", "peak_connections", "peak_rooms", "signal_bytes", "unique_ips_min", "unique_ips_max",
                                "unique_ips_capped"} for row in rows), rows
        if POSIX and len(rows) == 1:  # a run over midnight UTC splits the day; the C++ contracts cover that
            row = rows[0]
            assert (row["rooms"], row["matches"], row["joins"], row["invitations"], row["invitations_joined"]) == (2, 0, 0, 2, 2), row
            assert row["signal_bytes"] == 2000 and row["peak_connections"] == 5 and row["peak_rooms"] == 1, row
            assert (row["restarts"], row["unique_ips_min"], row["unique_ips_max"]) == (1, 3, 6), row
        table = command("--stats", "--config", str(config))
        assert files[-1].name[12:22] in table and "(so far)" in table, table
        assert "no statistics for this day" in command("--stats-line", "--config", str(config)) or len(rows) > 1
        yesterday = (datetime.datetime.now(datetime.timezone.utc) - datetime.timedelta(days=1)).strftime("%Y-%m-%d")
        copy = files[-1].read_text(encoding="ascii").replace(files[-1].name[12:22], yesterday).replace('"complete": false', '"complete": true')
        (stats / f"relay-stats-{yesterday}.json").write_text(copy, encoding="ascii", newline="\n")
        line = command("--stats-line", "--config", str(config))
        assert line.startswith(f"EAWR relay {yesterday} (UTC): ") and line.count("\n") == 1, line
        off = subprocess.run([exe, "--stats"], env=environment, capture_output=True, text=True, timeout=10)
        assert off.returncode == 1 and "EAWR-NET-1560" in off.stderr, off
        # The addresses, names and codes this test used are in nothing the relay printed or wrote.
        everything = "".join(printed) + "".join(path.name + path.read_text(encoding="ascii") for path in stats.iterdir())
        for secret in secrets:
            assert secret not in everything, "The relay leaked a test value"
        print(table + line + "Relay statistics process contracts passed")


if __name__ == "__main__":
    main()
