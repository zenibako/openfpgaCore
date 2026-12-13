#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Show the clocks and worst timing results from a Pocket Quartus STA report."""

from collections import defaultdict
from pathlib import Path
import re
import sys


CHECKS = ("Setup", "Hold", "Recovery", "Removal", "Minimum Pulse Width")


def short_name(clock):
    match = re.search(r"\|(mp_ram|mp1)\|.*?general\[(\d+)\].*?\|divclk$", clock)
    if match:
        return ("ram_out" if match[1] == "mp_ram" else "pll_out") + match[2]
    return clock


def read_report(text):
    targets = {}
    fmax = {}
    checks = defaultdict(list)
    panel, corner = "", ""
    for line in text.splitlines():
        if not line.startswith(";"):
            continue
        row = [field.strip() for field in line.split(";")[1:-1]]
        if len(row) == 1:
            match = re.fullmatch(r"(.+) Model (.+) Summary", row[0])
            corner, panel = match.groups() if match else ("", row[0])
        elif panel == "Clocks" and len(row) >= 4 and row[3].endswith(" MHz"):
            targets[row[0]] = row[3]
        elif panel == "Fmax" and len(row) >= 3 and row[0].endswith(" MHz"):
            value = float(row[0].split()[0])
            fmax[row[2]] = min(value, fmax.get(row[2], value))
        elif panel in CHECKS and len(row) == 3 and row[1] != "Slack":
            checks[panel].append((float(row[1]), float(row[2]), row[0], corner))
    return targets, fmax, checks


def main(path):
    text = Path(path).read_text(errors="replace")
    targets, fmax, checks = read_report(text)
    if not checks["Setup"] or not checks["Hold"] or "Timing Analyzer was successful" not in text:
        raise SystemExit(f"Missing or incomplete Quartus timing report in {path}")

    print("  Lowest Fmax   Target        Clock")
    for clock, mhz in sorted(fmax.items(), key=lambda item: item[1]):
        print(f"  {mhz:6.2f} MHz    {targets.get(clock, '—'):<12}  {short_name(clock)}")

    # Fmax alone misses cross-clock paths and does not cover hold.
    worst_setup = {}
    for result in sorted(checks["Setup"]):
        worst_setup.setdefault(result[2], result)
    print("\n  Worst slack across reported corners (ns)")
    print(f"  {'Check':<20} {'Slack':>8} {'TNS':>10}  {'Corner':<18} Clock")
    for check in CHECKS:
        if not checks[check]:
            continue
        rows = worst_setup.values() if check == "Setup" else [min(checks[check])]
        for slack, tns, clock, corner in rows:
            print(f"  {check:<20} {slack:8.3f} {tns:10.3f}  {corner:<18} {short_name(clock)}")
    results = [r for group in checks.values() for r in group]
    failed = sum(slack < 0 or tns < 0 for slack, tns, _, _ in results)
    print(f"\n  {failed} of {len(results)} clock/corner checks failed")
    if "Design is not fully constrained" in text:
        print("  Quartus reports unconstrained paths. See the STA report for details.")


if __name__ == "__main__":
    main(sys.argv[1])
