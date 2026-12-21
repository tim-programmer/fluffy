#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare a core's architectural state at every cycle of a short loop."""

import argparse
import ctypes as ct
import runpy
import subprocess as sp
import tempfile
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("compare-unicorn.py")))
Fluffy = helpers["Fluffy"]
PTR = helpers["PTR"]
U32 = helpers["U32"]
Options = helpers["Options"]
RunOptions = helpers["RunOptions"]
Stats = helpers["Stats"]
RAM_BASE = helpers["RAM_BASE"]
CodeHook = ct.CFUNCTYPE(None, PTR, U32, U32, PTR)
ASLEEP = 5  # FLUFFY_STOP_ASLEEP


def sample(lib, image, cut, address=None, patch=False):
    img, offset, labels, core = image
    f = PTR()

    def ok(x):
        if x:
            raise RuntimeError(x, lib.fluffy_message(f))

    o = Options(
        # MPU, FPU and DSP, and on the Cortex-M33 the Security extension.
        size=ct.sizeof(Options),
        core_type=core,
        features=(0, 7, 15)[core],
        irqs=32,
    )
    ok(lib.fluffy_open(ct.byref(o), ct.byref(f)))
    try:
        ok(lib.fluffy_mem_map(f, 0, 4096, 5))
        ok(lib.fluffy_mem_map(f, RAM_BASE, 4096, 3))
        ok(lib.fluffy_mem_write(f, 0, img, len(img)))
        for r, v in [(13, RAM_BASE + 4096), (15, offset)]:
            ok(lib.fluffy_reg_write(f, 0, r, v))

        def run(limit):
            ro = RunOptions(size=ct.sizeof(RunOptions), max_cycles=limit)
            reason = U32()
            ok(lib.fluffy_run(f, ct.byref(ro), ct.byref(reason)))
            st = Stats(size=ct.sizeof(Stats))
            ok(lib.fluffy_get_stats(f, ct.byref(st)))
            regs = []
            for j in range(17):
                r = U32()
                ok(lib.fluffy_reg_read(f, 0, j, ct.byref(r)))
                regs.append(r.value)
            word = U32()
            ok(lib.fluffy_mem_read(f, RAM_BASE + 0x200, ct.byref(word), 4))
            data = ct.create_string_buffer(256)
            ok(lib.fluffy_mem_read(f, RAM_BASE + 0x200, data, 256))
            return (
                reason.value,
                st.cycles,
                st.instructions,
                st.bus_accesses,
                regs,
                word.value,
                data.raw,
            )

        a = run(cut)
        if patch:
            # No hook invalidation here. Only the host write retires the
            # warmed translation for CMP/BNE at the end of the loop.
            ok(lib.fluffy_mem_write(f, labels["next6"], b"\x00\xbf", 2))
            end = run(300)
            if end[0] != ASLEEP or end[4][0] >= 23:
                raise RuntimeError("A cached branch ran after a host write")
            return [a, end]
        if address is not None:
            # Attach after warming the decode cache. Check each half of a
            # pair separately, remove the hook and change a cached branch.
            events = []

            @CodeHook
            def on_instruction(system, core, pc, user):
                events.append(pc)

            hook = ct.c_uint64()
            ok(
                lib.fluffy_hook_code(
                    f, address, address + 2, on_instruction, None, ct.byref(hook)
                )
            )
            b = run(120)
            if not events:
                raise RuntimeError(f"Missing callback at {address:#x}")
            ok(lib.fluffy_hook_remove(f, hook))
            ok(lib.fluffy_mem_write(f, labels["next6"], b"\x00\xbf", 2))
            c = run(300)
            if c[0] != ASLEEP or c[4][0] >= 23:
                raise RuntimeError("The patched branch should fall through to WFI")
            return [a, b, c, events]
        if a[0] == ASLEEP:
            return [a]
        # Pulse IRQ 0 across the recognition delay and compare again
        # during exception entry and after returning to the loop.
        ok(lib.fluffy_irq_set(f, 0, 0, 1))
        b = run(5)
        ok(lib.fluffy_irq_set(f, 0, 0, 0))
        return [a, b, run(2000)]
    finally:
        lib.fluffy_close(f)


def assemble(offset, variant=None, core=None):
    m0 = variant == "m0_loop"
    source = Path(__file__).with_name("firmware") / ("m0_loop.s" if m0 else "m4_pairs.s")
    with tempfile.TemporaryDirectory() as tmp:
        obj = Path(tmp) / "pairs.o"
        binary = Path(tmp) / "pairs.bin"
        sp.run(
            [
                "arm-none-eabi-as",
                "--defsym",
                f"start_address={offset}",
                *(["--defsym", f"{variant}=1"] if variant and not m0 else []),
                "-o",
                obj,
                source,
            ],
            check=True,
        )
        sp.run(["arm-none-eabi-objcopy", "-O", "binary", obj, binary], check=True)
        symbols = sp.check_output(["arm-none-eabi-nm", obj], text=True)
        labels = {}
        for line in symbols.splitlines():
            value, _, name = line.split()
            if name.startswith(("pair", "next")):
                labels[name] = int(value, 16)
        if len(labels) != 12 and not m0:
            raise RuntimeError("Expected six labeled instruction pairs")
        # The core type: FLUFFY_CORTEX_M0PLUS, FLUFFY_CORTEX_M4 or FLUFFY_CORTEX_M33.
        return binary.read_bytes(), offset, labels, (0 if m0 else 1) if core is None else core


def library(path):
    lib = Fluffy(path).lib
    lib.fluffy_hook_code.argtypes = [
        PTR,
        U32,
        ct.c_uint64,
        CodeHook,
        PTR,
        ct.POINTER(ct.c_uint64),
    ]
    lib.fluffy_hook_remove.argtypes = [PTR, ct.c_uint64]
    lib.fluffy_irq_set.argtypes = [PTR, U32, U32, ct.c_int]
    return lib


def compare(libs, image, cut, address=None, patch=False):
    expected = sample(libs[0], image, cut, address, patch)
    for lib in libs[1:]:
        actual = sample(lib, image, cut, address, patch)
        if actual != expected:
            raise RuntimeError(
                f"{lib._name} at entry {image[1]:#x}, cycle limit {cut}, "
                f"hook {address}: expected {expected}, got {actual}"
            )
    return expected


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidates", nargs="+", type=Path)
    args = parser.parse_args()
    libs = [library(path) for path in [args.baseline, *args.candidates]]
    image = assemble(256)
    compare(libs, image, 210, patch=True)
    for address in image[2].values():
        compare(libs, image, 180, address)
    print(f"{len(image[2])} hook and code replacement cases passed")

    # Move the loop across the 1 KiB decode page boundary, including a
    # wide instruction straddling it. Start each cycle limit from reset.
    for offset in (256, 984, 990, 996, 1006, 1014):
        check_limits(libs, offset)
    check_limits(libs, 256, "word_loop")
    check_limits(libs, 256, "memory_loop")
    check_limits(libs, 990, "memory_loop")
    check_limits(libs, 256, "it_loop")
    check_limits(libs, 990, "it_loop")
    check_limits(libs, 256, "m0_loop")
    check_limits(libs, 990, "m0_loop")
    # The Cortex-M4's loops again, with the Cortex-M33's timing.
    for offset in (256, 990, 996):
        check_limits(libs, offset, core=2)
    check_limits(libs, 256, "memory_loop", core=2)
    check_limits(libs, 990, "it_loop", core=2)
    # The Cortex-M0+'s loop, which has a literal load, BL and SP adjustments, on the others.
    for core in (1, 2):
        check_limits(libs, 256, "m0_loop", core)
        check_limits(libs, 990, "m0_loop", core)


def check_limits(libs, offset, variant=None, core=None):
    image = assemble(offset, variant, core)
    word_loop = variant == "word_loop"
    limit = 600 if variant in (None, "word_loop") else 1500
    for cut in range(1, limit):
        states = compare(libs, image, cut)
        if states[-1][0] != ASLEEP or states[-1][4][0] != 23:
            raise RuntimeError(f"Loop did not finish at {offset:#x}, limit {cut}")
        if word_loop and states[-1][5] != 23 * 3:
            raise RuntimeError(f"Wrong stored word at cycle limit {cut}")
        if cut == 100 and states[-1][4][6] != 1:
            raise RuntimeError("Expected one IRQ handler invocation in R6")
        if len(states) == 1:
            label = f"{variant} at {offset:#x}" if variant else f"Entry {offset:#x}"
            label += {None: "", 1: " on the Cortex-M4", 2: " on the Cortex-M33"}[core]
            print(f"{label} passed {cut} cycle limits")
            break
    else:
        raise RuntimeError(f"Loop at {offset:#x} exceeded {limit - 1} cycles")


if __name__ == "__main__":
    main()
