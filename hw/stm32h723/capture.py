#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run the WeAct STM32H723 RAM probes. CSV goes to stdout, diagnostics to stderr."""
import argparse
import csv
import hashlib
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BIN = ROOT / "build" / "dfu"


def collect(serial):
    tool = [BIN / "dfu", serial]
    subprocess.run([*tool, "batch"], cwd=ROOT, stdout=sys.stderr, check=True)
    for _ in range(40):
        time.sleep(0.25)
        result = subprocess.run([*tool, "results"], capture_output=True)
        if result.returncode == 0:
            return result.stdout
        if result.returncode != 2:
            sys.exit(result.stderr.decode())
    sys.exit("Board did not return to DFU. Keep power on and reset with BOOT0 held.")


def simulate(mixed=False):
    dump = BIN / "fluffy.bin"
    dump.unlink(missing_ok=True)
    result = subprocess.run([HERE / "fluffy.sh", "build/gcc", "batch"], cwd=ROOT,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60,
                            env={**os.environ, "MAX_CYCLES": "300000000" if mixed else "1000000"})
    if result.returncode or not dump.exists():
        sys.exit(result.stdout.decode())
    return dump.read_bytes()


def names_for(profile):
    names = []
    if profile == "frames":
        asm = (HERE / "frames.S").read_text()
        for mode, off in re.findall(r"^ +frame (\w+), (\d+)", asm, re.M):
            names.extend(f"{mode}_{part}_off{2*int(off)}" for part in ("entry", "return"))
    elif profile in ("context", "integer", "state"):
        asm = (HERE / f"{profile}.S").read_text()
        for kind, name in re.findall(r"^ +(pair|result) (\w+),", asm, re.M):
            names.extend([name + "_lo", name + "_hi"] if kind == "pair" else [name])
    else:
        asm = (HERE / (profile + ".inc" if profile in ("flow", "pipeline", "split") else "batch.S")).read_text()
        for off in re.findall(r"^ +split (\d+)", asm, re.M):
            names.extend([f"entry_off{2*int(off)}", f"return_off{2*int(off)}"])
        names.extend(re.findall(r"^ +sample (\w+),", asm, re.M))
    if not 0 < len(names) <= 48 or len(names) != len(set(names)):
        sys.exit("Expected 1 to 48 distinct probe names")
    return names


def decode(data, names):
    if len(data) != 1024:
        sys.exit("Expected a 1024-byte result buffer")
    regs = struct.unpack_from("<13I", data)
    if regs[:5] != (16, 0x411fc272, 23, 17, 11) or regs[8] != 0x20026:
        sys.exit("Unexpected core or failed functional probe")
    if regs[9] & 0x30000 or regs[10] != 0x4d37524d or regs[12] != 64 + len(names) * 5 * 4:
        sys.exit("Caches enabled, incomplete batch or incompatible probe count")
    rows = struct.iter_unpack(f"<{len(names)}I", data[64:regs[12]])
    return dict(zip(names, zip(*rows)))


def compare(reference, actual):
    if reference.keys() != actual.keys():
        sys.exit("Profile does not match the reference capture")
    differences = 0
    for name, values in reference.items():
        if actual[name] != values:
            differences += 1
            print(f"{name}: chip {values}, Fluffy {actual[name]}", file=sys.stderr)
    print(f"{len(actual) - differences}/{len(actual)} probes match in all five sweeps",
          file=sys.stderr)
    return bool(differences)


PHASE_NAMES = ("generate", "sort_verify", "matrix", "crc_string")


def mixed_result(data, phases=False):
    if len(data) != 1024:
        sys.exit("Incomplete benchmark results")
    regs = struct.unpack_from("<13I", data)
    if (regs[:5] != (16, 0x411fc272, 23, 17, 11) or regs[8] != 0x20026 or
            regs[9] & 0x30000 or regs[10] != 0x4d37524d or regs[12] != (92 if phases else 76)):
        sys.exit("Incorrect CPU, enabled caches or failed benchmark startup")
    cycles, status, checksum = struct.unpack_from("<3I", data, 64)
    if status or checksum != 0x75076540 or not cycles:
        sys.exit(f"Benchmark failed: {cycles} cycles, exit {status}, checksum {checksum:#x}")
    timings = struct.unpack_from("<4I", data, 76) if phases else ()
    if phases and (not all(timings) or sum(timings) > cycles):
        sys.exit("Invalid phase timings")
    return cycles, status, checksum, timings


def mixed(args):
    phases = args.profile == "mixed-phases"
    if args.dump or args.dtcm or args.repeat < 1:
        sys.exit("Use a mixed profile with --local or --serial and a positive repeat count")
    subprocess.run([HERE / "build-dfu.sh", args.profile], check=True)
    digest = hashlib.sha256((BIN / "batch.bin").read_bytes()).hexdigest()
    writer = csv.writer(sys.stdout, lineterminator="\n")
    names = PHASE_NAMES if phases else ()
    writer.writerow(["image_sha256", "run", "cycles", "exit", "checksum", *names])
    observations = []
    for run in range(1, args.repeat + 1):
        data = collect(args.serial) if args.serial else simulate(mixed=True)
        cycles, status, checksum, timings = mixed_result(data, phases)
        observations.append((cycles, *timings))
        writer.writerow([digest, run, cycles, status, hex(checksum), *timings])
    if not args.compare:
        return 0
    if args.serial:
        counts = observations
        cycles, _, _, timings = mixed_result(simulate(mixed=True), phases)
        observations = [(cycles, *timings)]
    else:
        with (HERE.parent / "captures" / f"stm32h723-{args.profile}.csv").open() as f:
            rows = list(csv.DictReader(f))
        if not rows or any(row["image_sha256"] != digest or int(row["exit"]) != status or
                           int(row["checksum"], 0) != checksum for row in rows):
            sys.exit("Firmware image or result differs from the reference")
        counts = [tuple(int(row[name]) for name in ("cycles", *names)) for row in rows]
    mismatch = False
    for i, name in enumerate(("cycles", *names)):
        low, high = min(row[i] for row in counts), max(row[i] for row in counts)
        actual = [row[i] for row in observations]
        print(f"{name}: board range {low} to {high} cycles, Fluffy {actual}", file=sys.stderr)
        mismatch |= any(not low <= value <= high for value in actual)
    return int(mismatch)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--serial", help="run on the selected STM32H723 in USB DFU mode")
    source.add_argument("--local", action="store_true", help="run in Fluffy without a board")
    source.add_argument("--dump", type=Path, help="decode a saved result block")
    profiles = parser.add_mutually_exclusive_group()
    for name, help_text in (
        ("flow", "branch alignment and DTCM burst timing"),
        ("pipeline", "ITCM execution and DTCM operand timing"),
        ("mixed", "mixed integer benchmark with ITCM code and DTCM data"),
        ("mixed-phases", "instrumented mixed benchmark with per-phase DWT deltas"),
        ("state", "inspect ROM handoff and clock registers on the board"),
        ("frames", "basic and FP frame timing"),
        ("integer", "DSP, memory and branches"),
        ("itcm", "run batch from ITCM"),
        ("context", "FPv5 and nested exceptions"),
        ("split", "measure SVC entry and return separately"),
    ):
        profiles.add_argument("--" + name, dest="profile", action="store_const",
                              const=name, default="batch", help=help_text)
    parser.add_argument("--dtcm", action="store_true",
                        help="record timing samples in DTCM before copying the results to AXI")
    parser.add_argument("--cached", action="store_true",
                        help="code, data and stack in AXI SRAM with both caches on")
    parser.add_argument("--compare", action="store_true",
                        help="compare Fluffy to hardware, returning 1 for any mismatch")
    parser.add_argument("--repeat", type=int, default=1, help="independent mixed runs")
    args = parser.parse_args()
    if args.profile in ("mixed", "mixed-phases"):
        return mixed(args)
    if args.repeat != 1:
        parser.error("--repeat requires a mixed profile")
    profile = args.profile
    if profile == "state" and (args.local or args.compare):
        parser.error("--state reads chip-specific clock registers. Use --serial or --dump.")
    if args.dtcm and profile not in ("batch", "split", "frames", "itcm"):
        parser.error("--dtcm is only for timing profiles")
    if args.cached and (args.dtcm or profile not in ("batch", "split", "frames", "pipeline", "flow")):
        parser.error("--cached is only for timing profiles, without --dtcm")
    names = names_for(profile)
    if not args.dump or args.compare:
        subprocess.run([HERE / "build-dfu.sh", profile if profile != "batch" else "",
                        "dtcm" if args.dtcm else "cached" if args.cached else ""], check=True)
    if args.dtcm:
        profile += "_dtcm"
    if args.cached:
        profile += "_cached"
    if args.serial:
        data = collect(args.serial)
        (BIN / f"{profile}-hardware.bin").write_bytes(data)
    elif args.local:
        data = simulate()
    else:
        data = args.dump.read_bytes()
    readings = decode(data, names)
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(["probe", "run1", "run2", "run3", "run4", "run5"])
    for name, values in readings.items():
        writer.writerow([name, *values])
    if args.compare:
        if args.local:
            with (HERE.parent / "captures" / f"stm32h723-{profile}.csv").open() as f:
                rows = csv.reader(f)
                next(rows)
                reference = {name: tuple(map(int, values)) for name, *values in rows}
            return compare(reference, readings)
        return compare(readings, decode(simulate(), names))
    return 0


if __name__ == "__main__":
    sys.exit(main())
