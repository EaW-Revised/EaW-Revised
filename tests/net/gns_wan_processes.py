"""Native GNS/LockstepSession processes through a bounded WAN UDP shaper.

One host and one guest, or several with --guests. Every guest has its own proxy
socket and uplink; everything the host sends leaves through one shared uplink.
Each uplink has independent seeded loss, propagation delay, a wire MTU and
a byte-paced tail-drop queue. No host network settings or elevated rights.
"""
import argparse
import collections
import contextlib
import json
import queue
import random
import re
import select
import socket
import subprocess
import threading
import time
from pathlib import Path

from gns_wan_proxy import receive


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable")
    parser.add_argument("--ticks", type=int, default=300)
    parser.add_argument("--seed", type=int, default=1116)
    parser.add_argument("--loss", type=float, default=0.20)
    parser.add_argument("--rtt-ms", type=float, default=200)
    parser.add_argument("--mtu", type=int, default=1280)
    parser.add_argument("--queue", type=int, default=4)
    parser.add_argument("--bytes-per-second", type=int, default=125000)
    parser.add_argument("--bulk-bytes", type=int, default=0)
    # Fails the run when a bulk transfer takes longer than this (the send-rate floor regression guard).
    # Lifts the link floor before the bulk send, as a save transfer does (0: leave the configured 64 KiB/s minimum).
    parser.add_argument("--bulk-floor", type=int, default=0)
    parser.add_argument("--max-bulk-ms", type=int, default=0)
    # Measurement mode: lower/raise a live link's send-rate bounds and time one frame per step (prints STEP lines).
    parser.add_argument("--rate-probe", action="store_true")
    # #11139: run a real checkpoint transfer (net_galactic_setup_tests --wan-save) of this many bytes through the shaper.
    parser.add_argument("--save-bytes", type=int, default=0)
    parser.add_argument("--max-save-ms", type=int, default=0)
    # #9004: the number of guests that receive the save at the same time, over the host's one uplink.
    parser.add_argument("--guests", type=int, default=1)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if args.guests < 1 or (args.guests > 1 and not args.save_bytes):
        parser.error("--guests needs --save-bytes")
    processes = []
    outputs = {}
    threads = []
    done = threading.Event()
    flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)

    def start(name, role, port, seat=1):
        command = [args.executable, "--wan-rate-probe" if args.rate_probe else "--wan", role, str(port), str(args.ticks)]
        if args.save_bytes:
            command = [args.executable, "--wan-save", role, str(port), str(args.save_bytes)]
            if args.guests > 1:
                command += [str(seat), str(args.guests)]
        elif args.bulk_bytes:
            command.append(str(args.bulk_bytes))
            if args.bulk_floor:
                command.append(str(args.bulk_floor))
        process = subprocess.Popen(command,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                   stdin=subprocess.DEVNULL, creationflags=flags)
        processes.append(process)
        lines = outputs[name] = []
        first = queue.Queue()

        def read():
            for line in process.stdout:
                lines.append(line)
                first.put(line)
        thread = threading.Thread(target=read, daemon=True)
        thread.start()
        threads.append(thread)
        return process, first

    # One proxy socket per guest preserves the address GNS authenticates in its direct
    # handshake. Real encrypted UDP datagrams, ACKs and retries all cross it.
    with contextlib.ExitStack() as sockets:
        proxies = [sockets.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM)) for _ in range(args.guests)]
        for proxy in proxies:
            proxy.bind(("127.0.0.1", 0))
            proxy.setblocking(False)
        try:
            host, first = start("host", "host", 0)
            line = first.get(timeout=30)
            if "GNS disabled" in line:
                host.wait(timeout=10)
                print(line.strip())
                return 77
            if not line.startswith("PORT "):
                raise RuntimeError("host did not publish its port: " + line)
            targets = [("127.0.0.1", int(port)) for port in line.split()[1:]]
            if len(targets) != args.guests:
                raise RuntimeError("the host needs one port per guest: " + line)
            for guest, proxy in enumerate(proxies):
                start("client" if args.guests == 1 else f"client{guest + 1}", "client", proxy.getsockname()[1], guest + 1)
            # Directions 0 to guests - 1 are the guests' own uplinks; the last one is the host's, shared by all guests.
            uplink = args.guests
            directions = range(args.guests + 1)
            rng = [random.Random(args.seed + direction) for direction in directions]
            stats = [collections.Counter() for _ in directions]
            wire = [collections.deque() for _ in directions]
            propagation = [collections.deque() for _ in directions]
            client_addresses = [None] * args.guests

            def shape():
                while not done.is_set():
                    now = time.monotonic()
                    # Release serialized packets before admitting a new one;
                    # an already elapsed service interval cannot fill the queue.
                    for direction in directions:
                        while wire[direction] and wire[direction][0][0] <= now:
                            finish, packet, peer = wire[direction].popleft()
                            propagation[direction].append((finish + args.rtt_ms / 2000, packet, peer))
                    for proxy in select.select(proxies, [], [], 0.001)[0]:
                        guest = proxies.index(proxy)
                        datagram = receive(proxy)
                        if not datagram:
                            continue
                        packet, source = datagram
                        direction = uplink if source == targets[guest] else guest
                        if direction != uplink:
                            client_addresses[guest] = source
                        address = targets[guest] if direction != uplink else client_addresses[guest]
                        peer = address and (proxy, address)
                        counts = stats[direction]
                        counts["packets"] += 1
                        counts["bytes"] += len(packet)
                        counts["max_payload"] = max(counts["max_payload"], len(packet))
                        if len(packet) + 28 > args.mtu:
                            counts["mtu_drops"] += 1
                        elif rng[direction].random() < args.loss:
                            counts["loss_drops"] += 1
                        elif len(wire[direction]) >= args.queue:
                            counts["queue_drops"] += 1
                        elif peer:
                            # Queue occupancy ends at serialization, independent
                            # of the subsequent 100ms propagation delay (BDP).
                            finish = max(now, wire[direction][-1][0] if wire[direction] else now)
                            finish += (len(packet) + 28) / args.bytes_per_second
                            wire[direction].append((finish, packet, peer))
                    for direction in directions:
                        while wire[direction] and wire[direction][0][0] <= now:
                            finish, packet, peer = wire[direction].popleft()
                            propagation[direction].append((finish + args.rtt_ms / 2000, packet, peer))
                        while propagation[direction] and propagation[direction][0][0] <= now:
                            _, packet, (proxy, address) = propagation[direction].popleft()
                            proxy.sendto(packet, address)
                            stats[direction]["delivered"] += 1

            shaper = threading.Thread(target=shape, daemon=True)
            shaper.start()
            deadline = time.monotonic() + 190
            for process in processes:
                process.wait(timeout=max(1, deadline - time.monotonic()))
            done.set()
            shaper.join(timeout=5)
            for thread in threads:
                thread.join(timeout=5)
            results = {}
            for name, lines in outputs.items():
                text = "".join(lines)
                print(f"--- {name}\n{text}", flush=True)
                match = re.search(r"^RESULT (.+)$", text, re.MULTILINE)
                if match:
                    results[name] = dict(part.split("=", 1) for part in match[1].split())
            report = {"profile": {k: v for k, v in vars(args).items() if k not in ("executable", "out")},
                      "results": results, "wire": [dict(row) for row in stats],
                      "exit_codes": [process.returncode for process in processes]}
            for name, lines in outputs.items():
                match = re.search(r"^BULK bytes=(\d+) elapsed_ms=(\d+)$", "".join(lines), re.MULTILINE)
                if match:
                    report.setdefault("bulk", {})[name] = {"bytes": int(match[1]), "elapsed_ms": int(match[2])}
                floor = re.search(r"^FLOOR requested=(\d+) rate_before=(\d+) rate_after=(\d+) ping_ms=(-?\d+) controlled=(\d)$",
                                  "".join(lines), re.MULTILINE)
                if floor:
                    report.setdefault("floor", {})[name] = dict(zip(
                        ("requested", "rate_before", "rate_after", "ping_ms", "controlled"), map(int, floor.groups())))
            print(json.dumps(report, indent=2))
            if args.out:
                args.out.mkdir(parents=True, exist_ok=True)
                (args.out / "summary.json").write_text(json.dumps(report, indent=2) + "\n")
                for name, lines in outputs.items():
                    (args.out / f"{name}.log").write_text("".join(lines))
            if any(process.returncode for process in processes) or len(results) != args.guests + 1:
                return 1
            if args.bulk_floor:
                rows = report.get("floor", {})
                if len(rows) != 2 or not all(row["controlled"] and row["rate_after"] >= args.bulk_floor for row in rows.values()):
                    raise RuntimeError(f"the floor did not re-seed the live link: {rows}")
            if args.max_bulk_ms:
                bulk = report.get("bulk", {})
                if len(bulk) != 2:
                    raise RuntimeError("WAN bulk elapsed time missing from a peer")
                slow = {name: row["elapsed_ms"] for name, row in bulk.items() if row["elapsed_ms"] > args.max_bulk_ms}
                if slow:
                    raise RuntimeError(f"WAN bulk transfer slower than {args.max_bulk_ms} ms: {slow}")
            if args.save_bytes:
                for name, lines in outputs.items():
                    text = "".join(lines)
                    save = re.search(r"^SAVE side=\S+ bytes=(\d+) elapsed_ms=(\d+) mb_per_s=(\S+)$", text, re.MULTILINE)
                    first = re.search(r"^TRACE first-chunk .*controlled=(yes|no)", text, re.MULTILINE)
                    print(f"SAVE-SUMMARY {name}: bytes={save[1]} elapsed_ms={save[2]} mb_per_s={save[3]} controlled={first[1] if first else 'n/a'}")
                    if args.max_save_ms and int(save[2]) > args.max_save_ms:
                        raise RuntimeError(f"WAN save transfer slower than {args.max_save_ms} ms on {name}: {save[2]} ms")
                    if name == "host" and args.max_save_ms and not (first and first[1] == "yes"):
                        raise RuntimeError("the save transfer pacer did not control the link (controlled=no)")
            if len({row["hash"] for row in results.values()}) != 1:
                raise RuntimeError("WAN canonical input hashes differ")
            return 0
        finally:
            done.set()
            for process in processes:
                if process.poll() is None:
                    process.kill()
                process.wait(timeout=10)


if __name__ == "__main__":
    raise SystemExit(main())
