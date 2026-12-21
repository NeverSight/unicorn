#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run identical, independently checked x86 workloads in alternating order."""

import argparse
import csv
import os
from pathlib import Path
import statistics
import subprocess
import sys


def collect(command, workload):
    output = subprocess.check_output([command, workload], text=True)
    return list(csv.reader(output.splitlines()))


def measure(engines, cases, rounds):
    samples = []
    counts = {}
    names = list(engines)
    for turn in range(rounds):
        # Reverse each pair of rounds and rotate which engine goes first.
        start = (turn // 2) % len(names)
        order = names[start:] + names[:start]
        if turn % 2:
            order.reverse()
        for case, modes in cases.items():
            for pos, name in enumerate(order, 1):
                rows = collect(engines[name], case)
                if [row[0] for row in rows if row] != modes:
                    raise ValueError(f"{name} returned unexpected modes for {case}")
                for mode, workload, instructions, wall, cpu in rows:
                    key = mode, case
                    n, wall_ns, cpu_ns = map(int, (instructions, wall, cpu))
                    if workload != case or counts.setdefault(key, n) != n:
                        raise ValueError(f"{name} workload mismatch for {key}")
                    if min(n, wall_ns, cpu_ns) <= 0:
                        raise ValueError(f"{name} invalid sample for {key}")
                    samples.append((turn + 1, pos, name, mode, case, n, wall_ns, cpu_ns))
    return samples


def summarize(engines, samples, column, clock):
    times = {}
    for row in samples:
        key = row[3], row[4]
        times.setdefault(key, {}).setdefault(row[2], []).append(row[column])
    first, *others = engines
    print(f"\n{clock} time in ms, speedup of {first} over each comparison engine")
    ratios = {other: [] for other in others}
    for (mode, case), by_name in times.items():
        med = {name: statistics.median(values) for name, values in by_name.items()}
        fields = [f"{mode:>2} {case:<16}", f"{first} {med[first] / 1e6:9.4f}"]
        for other in others:
            speedup = med[other] / med[first]
            ratios[other].append(speedup)
            fields.append(f"{other} {med[other] / 1e6:9.4f} ({speedup:.3f}x)")
        print("  ".join(fields))
    for name, values in ratios.items():
        mean = statistics.geometric_mean(values)
        print(f"{first} vs {name} geometric mean {mean:.3f}x over {len(values)} pairs")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("engines", nargs="+", metavar="LABEL=EXECUTABLE")
    parser.add_argument("--rounds", type=int, default=8)
    parser.add_argument("--cpu", type=int, help="pin all engines to a logical CPU")
    parser.add_argument("--csv", type=Path, help="save all samples to a new file")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--only", action="append", default=[], metavar="WORKLOAD")
    group.add_argument("--exclude", action="append", default=[], metavar="WORKLOAD")
    args = parser.parse_args()
    engines = {}
    for spec in args.engines:
        name, sep, path = spec.partition("=")
        if not sep or not path or not name or name in engines:
            parser.error("each engine needs a distinct label and a path")
        engines[name] = str(Path(path).resolve())
    if len(engines) < 2 or args.rounds < 2 or args.rounds % 2:
        parser.error("supply at least two engines and a positive even number of rounds")
    if args.csv and args.csv.exists():
        parser.error(f"output exists at {args.csv}")
    if args.cpu is not None:
        if not hasattr(os, "sched_setaffinity"):
            parser.error("CPU affinity is unavailable on this platform")
        os.sched_setaffinity(0, {args.cpu})

    listing = collect(next(iter(engines.values())), "--list")
    cases = {name: modes for name, *modes in listing}
    if len(cases) != len(listing) or any(not modes for modes in cases.values()):
        parser.error("invalid workload list")
    unknown = set(args.only + args.exclude) - cases.keys()
    if unknown:
        parser.error(f"unknown workloads {sorted(unknown)}")
    cases = {
        name: modes for name, modes in cases.items()
        if (not args.only or name in args.only) and name not in args.exclude
    }
    if not cases:
        parser.error("no workloads selected")
    samples = measure(engines, cases, args.rounds)
    if args.csv:
        with args.csv.open("x", newline="", encoding="utf-8") as output:
            writer = csv.writer(output)
            writer.writerow(["round", "position", "engine", "mode", "workload",
                             "guest_instructions", "wall_ns", "thread_cpu_ns"])
            writer.writerows(samples)
    summarize(engines, samples, 7, "Thread CPU")
    summarize(engines, samples, 6, "Wall")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        sys.exit(f"comparison failed: {exc}")
