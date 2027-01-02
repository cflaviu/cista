#!/usr/bin/env python3
"""Gates the run-time benchmark.

  compare.py --baseline baseline.txt current.txt [more.txt ...]
             [--targets targets.txt] [--exceptions exceptions.txt]
             [--tolerance 0.05] [--slack 64]
             [--allow-missing-counts]

Inputs are outputs of cista-bench-runtime. Checks:
  1. every file reports the same bytes and output hash per workload
     (wire compatibility across backends);
  2. no file executes more instructions than the baseline on any operation,
     within the tolerance and the slack (never slower than today's code);
  3. optionally, the instruction counts stay at or below absolute targets,
     given as lines "workload operation max_instructions".
Operations in the exceptions file (same format) have to stay below the limit
that it gives them, instead of check 2.

To compare two versions of the same code, build and run both on one machine and
use small values, such as --tolerance 0.02 --slack 4. With the default values,
an operation of 100 instructions may take 69 more.

Instruction counts are used because wall time is too noisy. A benchmark that
could not count (no perf_event_open: it prints -1) fails checks 2 and 3,
because nothing was compared. --allow-missing-counts skips them instead, for
machines without hardware counters; check 1 still runs.
Exit code 1 on any failure.
"""

import argparse
import sys


def read(path):
    rows = {}
    backend = "?"
    with open(path) as f:
        for line in f:
            line = line.strip()
            if line.startswith("# backend:"):
                backend = line.split(":", 1)[1].strip()
            if not line or line.startswith("#"):
                continue
            w, op, ns, instr, size, fnv = line.split()
            rows[(w, op)] = dict(ns=float(ns), instr=int(instr), size=int(size),
                                 fnv=fnv)
    return backend, rows


def read_limits(path):
    limits = {}
    if path:
        with open(path) as f:
            for line in f:
                line = line.strip()
                if line and not line.startswith("#"):
                    w, op, limit = line.split()
                    limits[(w, op)] = int(limit)
    return limits


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("--baseline", required=True)
    ap.add_argument("--targets")
    ap.add_argument("--exceptions")
    ap.add_argument("--tolerance", type=float, default=0.05)
    ap.add_argument("--slack", type=int, default=64,
                    help="instructions that are always allowed on top")
    ap.add_argument("--allow-missing-counts", action="store_true")
    ap.add_argument("current", nargs="+")
    args = ap.parse_args()

    base_name, base = read(args.baseline)
    failures = 0
    targets = read_limits(args.targets)
    exceptions = read_limits(args.exceptions)

    for path in args.current:
        name, cur = read(path)
        print(f"== {path} ({name}) against {args.baseline} ({base_name})")
        for key, b in sorted(base.items()):
            c = cur.get(key)
            label = f"{key[0]} {key[1]}"
            if c is None:
                print(f"  MISSING   {label}")
                failures += 1
                continue
            if (c["size"], c["fnv"]) != (b["size"], b["fnv"]):
                print(f"  OUTPUT    {label}: {c['size']}/{c['fnv']} != "
                      f"{b['size']}/{b['fnv']}")
                failures += 1
            uncounted = [n for n, r in (("baseline", b), ("current", c))
                         if r["instr"] < 0]
            if uncounted:
                status = "skipped" if args.allow_missing_counts else "NO-COUNT"
                print(f"  {status:9} {label}: no instruction count in "
                      f"{' and '.join(uncounted)}")
                if not args.allow_missing_counts:
                    failures += 1
            else:
                ratio = c["instr"] / max(b["instr"], 1)
                status = "ok"
                max_instr = exceptions.get(
                    key, b["instr"] * (1.0 + args.tolerance) + args.slack)
                if c["instr"] > max_instr:
                    status = "SLOWER"
                    failures += 1
                print(f"  {status:9} {label}: {c['instr']:>12} instr "
                      f"(baseline {b['instr']:>12}, x{1 / ratio if ratio else 0:.1f})"
                      f"  {c['ns']:.0f} ns")
            limit = targets.get(key)
            if limit is not None and c["instr"] > limit:
                print(f"  TARGET    {label}: {c['instr']} > {limit}")
                failures += 1
    if failures:
        print(f"{failures} failure(s)")
        return 1
    print("all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
