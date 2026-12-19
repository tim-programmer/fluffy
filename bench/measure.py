#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare one or more Fluffy binaries on the same prebuilt guest images."""
import argparse
import os
import re
import statistics
import subprocess
import time
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("programs", nargs="+")
parser.add_argument("--images", type=Path, default=Path("build/gcc/tests"))
parser.add_argument("--repeat", type=int, default=3)
args = parser.parse_args()
cases = {
    "M0+": ["run", "--stats", args.images / "mixed.elf"],
    "M4": ["run", "--stats", "--core", "cortex-m4", args.images / "mixed_m4.elf"],
    "M33": ["run", "--stats", "--core", "cortex-m33", args.images / "mixed_m33.elf"],
    "dual": ["run", "--stats", "--cores", "2", args.images / "dual_short.elf"],
    "sliced": ["run", "--stats", "--cores", "2", "--slice", "1000", args.images / "dual_short.elf"],
    "trace": ["test", args.images / "freertos-suite.toml", "--trace", os.devnull],
}
for case, command in cases.items():
    samples = {program: [] for program in args.programs}
    expected = None
    for iteration in range(args.repeat):
        for program in args.programs[::(-1 if iteration % 2 else 1)]:
            start = time.perf_counter()
            run = subprocess.run([program, *command], check=True, text=True, capture_output=True)
            elapsed = time.perf_counter() - start
            if case == "trace":
                result = run.stdout
                value = elapsed
            else:
                match = re.search(r"(\d+ instructions, \d+ cycles), ([\d.]+) million", run.stderr + run.stdout)
                result, rate = match.groups()
                value = float(rate)
            if expected is not None and result != expected:
                raise SystemExit(f"{case} changed results: {result} vs {expected}")
            expected = result
            samples[program].append(value)
    print(case, expected.strip(), flush=True)
    for program, runs in samples.items():
        print(program, statistics.median(runs), "seconds" if case == "trace" else "MIPS", flush=True)
