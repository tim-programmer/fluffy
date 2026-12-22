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
parser.add_argument("--m7", action="store_true", help="include the generic Cortex-M7 image")
parser.add_argument("--mpu", action="store_true", help="include Cortex-M0+, Cortex-M4 and Cortex-M33 with MPU enabled")
parser.add_argument("--fpu", action="store_true", help="include single-precision loops on the Cortex-M4 and M33")
parser.add_argument("--rv32", action="store_true", help="include the generic RV32IMC image")
args = parser.parse_args()
if args.repeat < 1:
    parser.error("--repeat must be positive")
cases = {
    "M0+": ["run", "--stats", args.images / "mixed.elf"],
    "M4": ["run", "--stats", "--core", "cortex-m4", args.images / "mixed_m4.elf"],
    "M33": ["run", "--stats", "--core", "cortex-m33", args.images / "mixed_m33.elf"],
    "dual": ["run", "--stats", "--cores", "2", args.images / "dual_short.elf"],
    "sliced": ["run", "--stats", "--cores", "2", "--slice", "1000", args.images / "dual_short.elf"],
    "trace": ["test", args.images / "freertos-suite.toml", "--trace", os.devnull],
}
if args.fpu:
    for core in ("m4", "m33"):
        for name in ("fir", "biquad", "matrix", "control"):
            cases[f"{core} {name}"] = ["run", "--stats", "--core", f"cortex-{core}",
                                       args.images / f"{core}_float_{name}.elf"]
if args.m7:
    cases["M7"] = ["run", "--stats", "--core", "cortex-m7", args.images / "mixed_m7.elf"]
if args.rv32:
    board = Path(__file__).resolve().parent.parent / "boards/riscv32.toml"
    cases["RV32"] = ["run", "--stats", "--board", board, args.images / "mixed_rv32.elf"]
if args.mpu:
    cases["M0+ MPU"] = ["run", "--stats", args.images / "mixed_mpu_m0plus.elf"]
    cases["M4 MPU"] = ["run", "--stats", "--core", "cortex-m4", args.images / "mixed_mpu_m4.elf"]
    cases["M33 MPU"] = ["run", "--stats", "--core", "cortex-m33", args.images / "mixed_mpu_m33.elf"]

for case, command in cases.items():
    samples = {program: [] for program in args.programs}
    rates = {program: [] for program in args.programs}
    expected = None
    output = None
    for iteration in range(args.repeat):
        for program in args.programs[::(-1 if iteration % 2 else 1)]:
            start = time.perf_counter()
            run = subprocess.run([program, *command], check=True, text=True, capture_output=True)
            elapsed = time.perf_counter() - start
            result = run.stdout
            if case != "trace":
                match = re.search(r"(\d+) instructions, (\d+) cycles, ([\d.]+) million", run.stderr)
                if not match:
                    raise SystemExit(f"{program}: no instruction counts for {case}: {run.stderr}")
                instructions, cycles = int(match[1]), int(match[2])
                rates[program].append(float(match[3]))
                result = f"{instructions} instructions, {cycles} cycles"
            if expected is not None and (result != expected or run.stdout != output):
                raise SystemExit(f"{case}: {program} changed counts or output: {result} vs {expected}")
            expected, output = result, run.stdout
            samples[program].append(elapsed)
    print(case, expected.strip(), flush=True)
    for program, runs in samples.items():
        wall = statistics.median(runs)
        detail = ""
        if case != "trace":
            detail = (f", {statistics.median(rates[program]):.1f} MIPS (--stats)"
                      f", {instructions / wall / 1e6:.2f} MIPS, {cycles / wall / 1e6:.2f} Mcycles/s (wall)")
        print(f"{program} {wall:.6f} seconds{detail}", flush=True)
