#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Runs stale.c three times on the board. Build it first: build-dfu.sh stale. CSV goes to stdout.

Usage: stale.py SERIAL"""
import struct
import sys

from capture import collect

CASES = ("core_reads", "dma_reads", "dma_reads_after_all", "both_write", "dropped")
NAMES = [f"{case}_{how}" for case in CASES for how in ("wrong", "right")]
NAMES += [f"cycles_words_{n}" for n in (4, 16, 64)] + [f"cycles_fifo_{n}" for n in range(3)]
NAMES += [f"cycles_{s}_to_{t}" for s in (1, 2, 4) for t in (1, 2, 4)] + ["cycles_bursts"]
NAMES += ["fcr_reset", "none_cr", "none_fcr", "none_isr", "none_off_isr", "none_off_cr"]
NAMES += ["odd_source_isr", "odd_source_word", "odd_source_par"]
NAMES += ["odd_target_isr", "odd_target_word0", "odd_target_word1", "odd_target_m0ar"]
NAMES += ["dtcm_isr", "dtcm_ndtr", "dtcm_cr", "burst_isr", "burst_ndtr", "burst_cr"]
NAMES += ["circ_isr", "circ_cr", "circ_off_isr", "circ_off_cr"]
NAMES += ["stop_isr", "stop_moved", "stop_cr", "stop_beyond"]
NAMES += ["busy_par", "busy_ndtr_kept", "busy_cr", "busy_isr", "busy_new_cr", "busy_new_isr"]
NAMES += ["request_cr", "request_isr", "request_ndtr", "request_off_isr"]

if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    runs = []
    for _ in range(3):
        words = struct.unpack("<256I", collect(sys.argv[1]))
        if words[12] != 1024 or any(words[16 + len(NAMES):]):
            sys.exit("Unexpected results")
        runs.append(words[16:])
    print("name,run1,run2,run3")
    for n, name in enumerate(NAMES):
        print(name, *(run[n] for run in runs), sep=",")
