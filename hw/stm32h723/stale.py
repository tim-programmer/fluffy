#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Runs stale.c, or another probe in C, three times on the board. CSV goes to stdout.
Build it first: build-dfu.sh stale.

Usage: stale.py SERIAL [stale|code|requests]"""
import struct
import sys

from capture import collect

def cases(*names):
    return [f"{name}_{how}" for name in names for how in ("wrong", "right")]


CODE = cases("rewritten", "not_cleaned", "by_dma", "data_cache_off")
REQUESTS = ["on_isr", "first_isr", "cycles_first_txe", "cycles_first_rxne", "cycles_first_tc"]
REQUESTS += ["first_end_isr", "first_rdr", "first_read_isr", "cycles_idle", "cycles_one"]
REQUESTS += ["two_isr", "cycles_two", "two_end_isr", "two_rdr", "two_read_isr", "two_rdr_again"]
REQUESTS += ["cycles_timeout", "timeout_isr", "fifo_isr", "fifo_full_isr", "fifo_end_isr"]
REQUESTS += ["fifo_rdr", "fifo_read_isr"]
REQUESTS += [f"ahead_{n}_{what}" for n in ("direct", 0, 1, 2, 3)
             for what in ("ndtr", "fcr", "isr", "off_cr", "off_isr", "off_fcr")]
REQUESTS += ["cycles_sent", "sent_isr", "cycles_received", "received_isr", "received_wrong_bytes"]
REQUESTS += ["received_usart_isr", "received_ndtr", "sent_ndtr"]
REQUESTS += ["words_ndtr", "words_fcr", "words_isr", "words_missing", "words_off_missing"]
REQUESTS += ["words_off_ndtr", "words_off_isr"]
REQUESTS += ["circ_ndtr", "circ_isr", "circ_cr", "circ_word0", "circ_word1", "circ_word2"]
REQUESTS += ["double_ndtr", "double_cr", "double_word0", "double_word1", "double_word8"]
REQUESTS += ["double_m1ar", "double_m1ar_on", "double_m0ar", "double_m0ar_on", "double_m0ar_isr"]
REQUESTS += ["no_dmar_ndtr", "no_dmat_ndtr", "no_requests_isr"] + cases("receives", "sends")

CASES = ("core_reads", "dma_reads", "dma_reads_after_all", "both_write", "dropped")
NAMES = cases(*CASES)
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
    probes = {"stale": NAMES, "code": CODE, "requests": REQUESTS}
    probe = sys.argv[2] if len(sys.argv) == 3 else "stale"
    if len(sys.argv) not in (2, 3) or probe not in probes:
        sys.exit(__doc__)
    names = probes[probe]
    runs = []
    for _ in range(3):
        words = struct.unpack("<256I", collect(sys.argv[1]))
        if words[12] != 1024 or any(words[16 + len(names):]):
            sys.exit("Unexpected results")
        runs.append(words[16:])
    print("name,run1,run2,run3")
    for n, name in enumerate(names):
        print(name, *(run[n] for run in runs), sep=",")
