"""The random-ties build does order equal elements differently from process to process (#4333).

Without this a libc++ that ignores the setting would make the whole check pass while testing nothing."""
import subprocess
import sys

runs = [subprocess.run([sys.argv[1]], capture_output=True, text=True, check=True).stdout.splitlines() for _ in range(8)]
for name, orders in zip(("sort", "partial_sort", "nth_element"), zip(*runs, strict=True), strict=True):
    if any(sorted(map(int, order.split())) != list(range(12)) for order in orders):
        sys.exit(f"std::{name} lost elements: {orders}")
    if len(set(orders)) < 2:
        sys.exit(f"std::{name} ordered equal elements the same way in all {len(orders)} processes: {orders[0]}")
print("equal elements were ordered differently between processes")
