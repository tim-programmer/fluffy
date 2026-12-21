#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare Cortex-M4 execution from a common ELF function with Unicorn."""
import argparse
import ctypes as ct
import hashlib
from pathlib import Path
import statistics
import time


FLASH_SIZE = 4 * 1024 * 1024
RAM_BASE = 0x20000000
RAM_SIZE = 4 * 1024 * 1024
STOP = FLASH_SIZE - 0x1000
U32, U64, PTR = ct.c_uint32, ct.c_uint64, ct.c_void_p


class Options(ct.Structure):
    # The C API accepts a shortened, size-versioned options record.
    _fields_ = [("size", U32), ("board_file", ct.c_char_p), ("core_type", U32),
                ("cores", U32), ("features", U32), ("irqs", U32), ("vector_table", U32)]


class RunOptions(ct.Structure):
    _fields_ = [("size", U32), ("flags", U32), ("max_cycles", U64),
                ("max_instructions", U64), ("max_host_ns", U64), ("until", U32)]


class Stats(ct.Structure):
    _fields_ = [
        ("size", U32),
        ("cycles", U64),
        ("instructions", U64),
        ("bus_accesses", U64),
        ("translated_instructions", U64),
    ]


def load_image(path, entry):
    from elftools.elf.elffile import ELFFile  # Not needed by compare-m4-boundaries.py.

    with path.open("rb") as stream:
        elf = ELFFile(stream)
        if elf.elfclass != 32 or elf["e_machine"] != "EM_ARM" or not elf.little_endian:
            raise ValueError("Expected a little-endian ARM ELF")
        symbols = elf.get_section_by_name(".symtab")
        functions = symbols.get_symbol_by_name(entry) if symbols else None
        if not functions:
            raise ValueError(f"No symbol {entry} in {path}")
        segments = [(segment["p_vaddr"], segment.data())
                    for segment in elf.iter_segments() if segment["p_type"] == "PT_LOAD"]
        data_ranges = [(segment["p_vaddr"], segment["p_memsz"])
                       for segment in elf.iter_segments()
                       if segment["p_type"] == "PT_LOAD" and segment["p_vaddr"] >= RAM_BASE]
        return functions[0]["st_value"] & ~1, segments, data_ranges


def fingerprint(read, data_ranges, result):
    digest = hashlib.sha256()
    for address, size in data_ranges:
        digest.update(read(address, size))
    return result, digest.hexdigest()


class Fluffy:
    def __init__(self, path, core_type=1):
        self.core_type = core_type
        self.lib = ct.CDLL(str(path.resolve()))
        for name, args in {
            "fluffy_open": [ct.POINTER(Options), ct.POINTER(PTR)],
            "fluffy_mem_map": [PTR, U32, U64, U32],
            "fluffy_mem_write": [PTR, U32, PTR, ct.c_size_t],
            "fluffy_mem_read": [PTR, U32, PTR, ct.c_size_t],
            "fluffy_reg_write": [PTR, U32, U32, U32],
            "fluffy_reg_read": [PTR, U32, U32, ct.POINTER(U32)],
            "fluffy_run": [PTR, ct.POINTER(RunOptions), ct.POINTER(U32)],
            "fluffy_get_stats": [PTR, ct.POINTER(Stats)],
        }.items():
            function = getattr(self.lib, name)
            function.argtypes = args
            function.restype = ct.c_int
        self.lib.fluffy_close.argtypes = [PTR]
        self.lib.fluffy_close.restype = None
        self.lib.fluffy_message.argtypes = [PTR]
        self.lib.fluffy_message.restype = ct.c_char_p

    def run(self, image):
        entry, segments, data_ranges = image
        f = PTR()

        def check(error):
            if error:
                raise RuntimeError(f"Fluffy error {error}: {self.lib.fluffy_message(f).decode()}")

        options = Options(size=ct.sizeof(Options), core_type=self.core_type,
                          features=1 if self.core_type == 0 else 7)
        check(self.lib.fluffy_open(ct.byref(options), ct.byref(f)))
        try:
            check(self.lib.fluffy_mem_map(f, 0, FLASH_SIZE, 5))
            check(self.lib.fluffy_mem_map(f, RAM_BASE, RAM_SIZE, 3))
            for address, data in segments:
                if data:
                    check(self.lib.fluffy_mem_write(f, address, data, len(data)))
            for reg, value in ((13, RAM_BASE + RAM_SIZE), (14, STOP | 1), (15, entry)):
                check(self.lib.fluffy_reg_write(f, 0, reg, value))
            options = RunOptions(size=ct.sizeof(RunOptions), flags=1,
                                 max_cycles=1_000_000_000, until=STOP)
            reason = U32()
            start = time.perf_counter()
            check(self.lib.fluffy_run(f, ct.byref(options), ct.byref(reason)))
            elapsed = time.perf_counter() - start
            if reason.value != 3:
                raise RuntimeError(f"Fluffy stopped with reason {reason.value}")
            result, pc = U32(), U32()
            check(self.lib.fluffy_reg_read(f, 0, 0, ct.byref(result)))
            check(self.lib.fluffy_reg_read(f, 0, 15, ct.byref(pc)))
            if pc.value != STOP:
                raise RuntimeError(f"Fluffy returned at {pc.value:#x}")
            stats = Stats(size=ct.sizeof(Stats))
            check(self.lib.fluffy_get_stats(f, ct.byref(stats)))

            def read(address, size):
                buf = ct.create_string_buffer(size)
                check(self.lib.fluffy_mem_read(f, address, buf, size))
                return buf.raw

            return elapsed, fingerprint(read, data_ranges, result.value), stats.instructions, stats.cycles
        finally:
            self.lib.fluffy_close(f)


def run_unicorn(image, fpu=False):
    from unicorn import (Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS,
                         UC_PROT_READ, UC_PROT_WRITE, UC_PROT_EXEC)
    from unicorn.arm_const import (UC_CPU_ARM_CORTEX_M4, UC_ARM_REG_PC,
                                   UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_R0)

    entry, segments, data_ranges = image
    uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
    uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M4)
    uc.mem_map(0, FLASH_SIZE, UC_PROT_READ | UC_PROT_EXEC)
    uc.mem_map(RAM_BASE, RAM_SIZE, UC_PROT_READ | UC_PROT_WRITE)
    if fpu:
        # The kernel writes CPACR. Unicorn is a CPU engine and does not
        # provide Fluffy's system-space device at this address.
        uc.mem_map(0xE000E000, 0x1000, UC_PROT_READ | UC_PROT_WRITE)
    for address, data in segments:
        if data:
            uc.mem_write(address, data)
    uc.reg_write(UC_ARM_REG_SP, RAM_BASE + RAM_SIZE)
    uc.reg_write(UC_ARM_REG_LR, STOP | 1)
    start = time.perf_counter()
    uc.emu_start(entry | 1, STOP, timeout=30_000_000)
    elapsed = time.perf_counter() - start
    if uc.reg_read(UC_ARM_REG_PC) != STOP:
        raise RuntimeError("Unicorn did not return to the stop address")
    return elapsed, fingerprint(uc.mem_read, data_ranges, uc.reg_read(UC_ARM_REG_R0)), None, None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("libraries", nargs="+", type=Path, help="Fluffy shared libraries to compare")
    parser.add_argument("--elf", type=Path, default=Path("build/gcc/tests/mixed_m4.elf"))
    parser.add_argument("--entry", default="main")
    parser.add_argument("--fpu", action="store_true", help="map CPACR for the floating-point kernel")
    parser.add_argument("--repeat", type=int, default=5)
    parser.add_argument("--no-unicorn", action="store_true",
                        help="compare the Fluffy libraries with one another only")
    args = parser.parse_args()
    if args.repeat <= 0:
        parser.error("--repeat must be positive")
    image = load_image(args.elf, args.entry)
    engines = [(str(path), Fluffy(path).run) for path in args.libraries]
    if not args.no_unicorn:
        engines.append(("Unicorn", lambda image: run_unicorn(image, args.fpu)))
    samples = {name: [] for name, _ in engines}
    expected = None
    expected_counts = None
    for i in range(args.repeat):
        for name, run in engines[::(-1 if i % 2 else 1)]:
            elapsed, result, instructions, cycles = run(image)
            if expected is not None and result != expected:
                raise SystemExit(f"{name}: result {result} != {expected}")
            expected = result
            if instructions is not None:
                counts = (instructions, cycles)
                if expected_counts is not None and counts != expected_counts:
                    raise SystemExit(f"{name}: counts {counts} != {expected_counts}")
                expected_counts = counts
            samples[name].append(elapsed)
            print(f"{name}: {elapsed:.6f}s, result {result[0]}, memory SHA-256 {result[1]}", flush=True)
    print(f"Fluffy instructions and cycles: {expected_counts}")
    print("Median wall time and guest MIPS (using Fluffy's instruction count)")
    for name, durations in samples.items():
        median = statistics.median(durations)
        print(f"{name}: {median:.6f}s, {expected_counts[0] / median / 1e6:.2f} MIPS")


if __name__ == "__main__":
    main()
