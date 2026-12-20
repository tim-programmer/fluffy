#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare H723 host runners on the same ITCM/DTCM firmware image."""
import argparse
from pathlib import Path
import re
import statistics
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("programs", nargs="+", type=Path)
    parser.add_argument("--board", type=Path, default=Path("hw/stm32h723/board.toml"))
    parser.add_argument("--image", type=Path, default=Path("build/gcc/tests/stm32h723_mixed.elf"))
    parser.add_argument("--repeat", type=int, default=5)
    parser.add_argument("--same-cycles", action="store_true",
                        help="require identical timing between all runners")
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error("--repeat must be positive")
    samples = {program: [] for program in args.programs}
    counts = {}
    for repeat in range(args.repeat):
        for program in args.programs[::(-1 if repeat % 2 else 1)]:
            output = subprocess.check_output(
                [program.resolve(), args.board, args.image], text=True).strip()
            match = re.fullmatch(
                r"(\d+) DWT cycles, checksum ([0-9a-f]+), (\d+) instructions, "
                r"(\d+) system cycles, ([\d.eE+-]+) seconds", output)
            if not match:
                raise SystemExit(f"{program}: unexpected output: {output}")
            dwt, checksum, instructions, cycles = (
                int(match[1]), int(match[2], 16), int(match[3]), int(match[4]))
            actual = (dwt, checksum, instructions, cycles)
            if program in counts and actual != counts[program]:
                raise SystemExit(f"{program}: inconsistent guest results across runs")
            if counts:
                reference = next(iter(counts.values()))
                if actual[1:3] != reference[1:3] or (args.same_cycles and actual != reference):
                    raise SystemExit(f"{program}: guest results differ from reference")
            elapsed = float(match[5])
            if elapsed <= 0:
                raise SystemExit(f"{program}: invalid duration")
            counts[program] = actual
            samples[program].append(elapsed)
            print(f"{program} {output}", flush=True)

    print("\nMedians")
    for program, times in samples.items():
        dwt, checksum, instructions, cycles = counts[program]
        wall = statistics.median(times)
        print(f"{program}: {wall:.6f} seconds, {instructions / wall / 1e6:.2f} MIPS, "
              f"{cycles / wall / 1e6:.2f} Mcycles/s, {dwt} DWT cycles, "
              f"checksum {checksum:08x}")


if __name__ == "__main__":
    main()
