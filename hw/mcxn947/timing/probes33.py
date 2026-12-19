#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
#
# Writes probes33.S: timing probes for the Cortex-M33, added to hw/nrf52/timing's, which were
# made for the Cortex-M4 and run the same way. Each probe is a list of lines run between two
# reads of the cycle counter, optionally after some setup that is not timed.
import sys

probes = []  # (name, setup lines, body lines, whether the body ends the probe itself)


def probe(name, body, setup=(), ends=False):
    probes.append((name, list(setup), list(body), ends))


def both(name, body, setup=()):
    """The body from a word boundary, and after a 16-bit NOP, from a halfword."""
    probe(name, body, setup)
    probe(name + "_o", ["nop"] + list(body), setup)


def rep(n, *lines):
    return list(lines) * n


# Runs of the same instruction.
for n in (1, 2, 3, 4):
    probe(f"x_nop_{n}", rep(n, "nop"))
for n in (1, 2):
    probe(f"x_nopw_{n}", rep(n, "nop.w"))
for n in (1, 2, 3, 8):
    probe(f"x_ldr_{n}", rep(n, "ldr r3, [r4]"))
    probe(f"x_str_{n}", rep(n, "str r3, [r4, #16]"))
for n in (1, 2):
    probe(f"x_ppb_{n}", rep(n, "ldr r3, [r0]"))
probe("x_ldm2_1", ["ldm r4, {r8, r9}"])
probe("x_ldm3_1", ["ldm r4, {r3, r8, r9}"])

# A load, then instructions that do not use what it loaded, or one that does.
for gap in range(5):
    probe(f"ld_gap{gap}", ["ldr r3, [r4]"] + rep(gap, "nop.w"))
for gap in range(4):
    probe(f"ld_use{gap}", ["ldr r3, [r4]"] + rep(gap, "nop.w") + ["add.w r3, r3, r6"])
for gap in range(3):
    probe(f"ld_addr{gap}", ["ldr r3, [r4]"] + rep(gap, "nop.w") + ["ldr.w r8, [r3]"])
probe("ld_ld0", ["ldr r3, [r4]", "ldr.w r8, [r4, #4]"])
probe("ld_st0", ["ldr r3, [r4]", "str.w r8, [r4, #16]"])
probe("ld_st_data0", ["ldr r3, [r4]", "str.w r3, [r4, #16]"])
probe("ld_st_data1", ["ldr r3, [r4]", "nop.w", "str.w r3, [r4, #16]"])
for gap in range(4):
    probe(f"st_gap{gap}", ["str r3, [r4, #16]"] + rep(gap, "nop.w"))
probe("st_ld0", ["str r3, [r4, #16]", "ldr.w r8, [r4, #4]"])
probe("st_ld_same0", ["str r3, [r4, #16]", "ldr.w r8, [r4, #16]"])
probe("st_st0", ["str r3, [r4, #16]", "str.w r8, [r4, #20]"])

# Pairs of instructions, four of each.
pairs = {
    "nop_nop": ("nop", "nop"),
    "adds_adds": ("adds r2, r2, #1", "adds r3, r3, #1"),
    "adds_dep": ("adds r2, r2, #1", "adds r3, r2, #1"),
    "movs_movs": ("movs r2, #1", "movs r3, #2"),
    "mov_mov": ("mov r2, r6", "mov r3, r7"),
    "mov_hi": ("mov r8, r6", "mov r9, r7"),
    "lsls_lsls": ("lsls r2, r6, #1", "lsls r3, r7, #1"),
    "add3": ("adds r2, r6, r7", "subs r3, r7, r6"),
    "nop_adds": ("nop", "adds r3, r3, #1"),
    "adds_nop": ("adds r3, r3, #1", "nop"),
    "cmp_nop": ("cmp r5, r6", "nop"),
    "nop_cmp": ("nop", "cmp r5, r6"),
    "ands_eors": ("ands r2, r6", "eors r3, r7"),
    "uxtb_uxth": ("uxtb r2, r6", "uxth r3, r7"),
    "movs_ldr": ("movs r2, #1", "ldr r3, [r4]"),
    "ldr_movs": ("ldr r3, [r4]", "movs r2, #1"),
    "ldr_ldr": ("ldr r3, [r4]", "ldr r2, [r4, #4]"),
    "str_movs": ("str r3, [r4, #16]", "movs r2, #1"),
    "movs_str": ("movs r2, #1", "str r3, [r4, #16]"),
    "adds_mul": ("adds r2, r2, #1", "muls r3, r6"),
    "mul_adds": ("muls r3, r6", "adds r2, r2, #1"),
    "nop_mrs": ("nop", "mrs r3, apsr"),
    "nop_nopw": ("nop", "nop.w"),
    "nopw_nop": ("nop.w", "nop"),
    "add_sp": ("add r2, sp, #4", "add r3, sp, #8"),
    "adr_adr": ("adr r2, .", "adr r3, ."),
    "cmp_bne": ("cmp r5, r5", "bne . + 2"),
    "cmp_beq": ("cmp r5, r6", "beq . + 2"),
    "adds_cbz": ("adds r2, r2, #1", "cbz r6, . + 4"),
    "ldr_nop": ("ldr r3, [r4]", "nop"),
    "str_nop": ("str r3, [r4, #16]", "nop"),
    "adds_bne": ("adds r2, r2, #1", "bne . + 2"),
    "nop_bne": ("nop", "bne . + 2"),
    "movs_bne": ("movs r2, #1", "bne . + 2"),
    "adds_yield": ("adds r2, r2, #1", "yield"),
    "adds_it": ("adds r2, r2, #1", "it eq\n  addeq r3, r3, #1"),
    "cmp_it": ("cmp r5, r5", "it eq\n  addeq r3, r3, #1"),
    "muls_nop": ("muls r3, r6", "nop"),
    "nop_b": ("nop", "b . + 2"),
    "adds_b": ("adds r2, r2, #1", "b . + 2"),
    "ldr_adds": ("ldr r3, [r4]", "adds r2, r2, #1"),
    "ldr_use": ("ldr r3, [r4]", "adds r3, r3, #1"),
    "ldr_use_addr": ("ldr r3, [r4]", "ldr r2, [r3]"),
    "mov_lr": ("mov r2, lr", "nop"),
    "add_pc": ("add r2, pc", "nop"),
}
for name, (a, b) in pairs.items():
    both("p_" + name, rep(4, a, b))

# Multiply and DSP results used at once, or a cycle later.
probe("mul_dep2_4", rep(4, "mul r3, r3, r6", "nop.w"))
probe("qadd_indep_8", rep(8, "qadd r3, r7, r6"))
probe("qadd_dep2_4", rep(4, "qadd r3, r3, r7", "nop.w"))
probe("mul_addr_4", rep(4, "mul r3, r5, r6", "ldr r8, [r4, r3]"))
probe("mul_st_4", rep(4, "mul r3, r5, r6", "str r3, [r4, #16]"))
probe("add_dep_mul_4", rep(4, "add r3, r3, r6", "mul r8, r3, r6"))
probe("sel_dep_8", rep(8, "sel r3, r3, r7"))
probe("usad8_dep_8", rep(8, "usad8 r3, r3, r7"))
probe("smlad_acc_8", rep(8, "smlad r3, r6, r7, r3"))

# Branches, one at a time.
both("b1", ["b 1f", "1:"])
both("b2", ["b 1f", "1:", "b 1f", "1:"])
both("b1_skip", ["b 1f", "nop", "1:"])
both("b1_skip2", ["b 1f", "nop", "nop", "1:"])
both("bw1", ["b.w 1f", "1:"])
both("bw1_skip", ["b.w 1f", "nop", "1:"])
both("beq1", ["beq 1f", "1:"])
both("cmp_beq1", ["cmp r5, r5", "beq 1f", "1:"])
both("beq1_nt", ["cmp r5, r6", "beq 1f", "1:"])
both("cbz1", ["cbz r5, 1f", "1:"])
both("cbz1_nt", ["cbz r6, 1f", "1:"])
both("bl1", ["bl 1f", "1:"])
both("bx1", ["adr r3, 1f + 1", "bx r3", ".balign 4", "1:"])
both("bx1_nop", ["adr r3, 1f + 1", "nop", "bx r3", ".balign 4", "1:"])
both("b1_w", ["b 1f", "1:", "add.w r3, r3, r6"])
both("b1_ww", ["b 1f", "nop", "1:", "add.w r3, r3, r6"])
both("b1_adds", ["b 1f", "1:", "adds r3, r3, #1"])
both("b1_nop", ["b 1f", "1:", "nop"])
both("b1_ldr", ["b 1f", "1:", "ldr r3, [r4]"])
both("adds_b1", ["adds r3, r3, #1", "b 1f", "1:"])
both("ldr_b1", ["ldr r3, [r4]", "b 1f", "1:"])
both("mul_b1", ["mul r3, r3, r6", "b 1f", "1:"])

# How long results take: an instruction, then one that uses its result, four times.
latency = {
    "add": "add.w r3, r6, r7",
    "ssat": "ssat r3, #8, r7",
    "usat": "usat r3, #8, r7",
    "clz": "clz r3, r7",
    "rbit": "rbit r3, r7",
    "rev": "rev r3, r7",
    "uxtb": "uxtb r3, r7",
    "uxtab": "uxtab r3, r6, r7",
    "sxth": "sxth r3, r7",
    "bfi": "bfi r3, r7, #4, #4",
    "ubfx": "ubfx r3, r7, #1, #4",
    "lsl_reg": "lsl.w r3, r7, r6",
    "ror": "ror r3, r7, #3",
    "add_shift": "add.w r3, r6, r7, lsl #2",
    "mul": "mul r3, r6, r7",
    "muls": "muls r3, r6",
    "mla": "mla r3, r6, r7, r6",
    "mls": "mls r3, r6, r7, r6",
    "umull_lo": "umull r3, r8, r6, r7",
    "umull_hi": "umull r8, r3, r6, r7",
    "smull_lo": "smull r3, r8, r6, r7",
    "umlal_lo": "umlal r3, r8, r6, r7",
    "smulbb": "smulbb r3, r6, r7",
    "smlabb": "smlabb r3, r6, r7, r6",
    "smuad": "smuad r3, r6, r7",
    "smmul": "smmul r3, r6, r7",
    "qadd": "qadd r3, r6, r7",
    "qsub": "qsub r3, r6, r7",
    "sadd8": "sadd8 r3, r6, r7",
    "uadd8": "uadd8 r3, r6, r7",
    "shadd16": "shadd16 r3, r6, r7",
    "uqadd8": "uqadd8 r3, r6, r7",
    "sel": "sel r3, r6, r7",
    "usad8": "usad8 r3, r6, r7",
    "usada8": "usada8 r3, r6, r7, r6",
    "pkhbt": "pkhbt r3, r6, r7",
    "ssat16": "ssat16 r3, #8, r7",
    "sxtb16": "sxtb16 r3, r7",
    "udiv": "udiv r3, r7, r6",
    "movw": "movw r3, #5",
    "mrs": "mrs r3, apsr",
}
for name, first in latency.items():
    probe("l_" + name, rep(4, first, "add.w r8, r3, r6"))
uses = {
    "mul_addr": ("mul r3, r5, r6", "ldr.w r8, [r4, r3]"),
    "mul_store": ("mul r3, r5, r6", "str.w r3, [r4, #16]"),
    "mul_acc": ("mul r3, r6, r7", "mla r8, r6, r7, r3"),
    "mul_acc2": ("mul r3, r6, r7", "smlabb r8, r6, r7, r3"),
    "mul_shift": ("mul r3, r6, r7", "add.w r8, r6, r3, lsl #2"),
    "mul_mul": ("mul r3, r6, r7", "mul r8, r3, r7"),
    "qadd_qadd": ("qadd r3, r6, r7", "qadd r8, r3, r7"),
    "mul_cmp": ("muls r3, r6", "cmp r3, r5"),
    "mul_flags": ("muls r3, r6", "it eq\n  addeq r8, r8, #1"),
    "qadd_vmov": ("qadd r3, r6, r7", "vmov s0, r3"),
    "ldr_vmov": ("ldr r3, [r4]", "vmov s0, r3"),
    "mul_nopw": ("mul r3, r6, r7", "nop.w"),
    "add_addr": ("add.w r3, r4, #4", "ldr.w r8, [r3]"),
    "ldr_addr": ("ldr.w r3, [r4]", "ldr.w r8, [r3]"),
}
for name, (a, b) in uses.items():
    probe("l_" + name, rep(4, a, b))

# Which 16-bit instruction can go with the one before it: each first instruction with each
# second, four times, with the flags set so that conditional branches are not taken (Z clear).
firsts = {
    "nop": "nop", "adds": "adds r2, r2, #1", "cmp": "cmp r5, r6", "cmpi": "cmp r5, #1",
    "ldr": "ldr r3, [r4]", "str": "str r3, [r4, #16]", "movs": "movs r2, #1",
    "mov": "mov r2, r6", "tst": "tst r6, r6", "add3": "adds r2, r6, r7", "addhi": "add r2, r6",
    "ldrsp": "ldr r3, [sp]", "lsls": "lsls r2, r6, #1", "mvns": "mvns r2, r6",
}
seconds = {
    "nop": "nop", "cbznt": "cbz r6, . + 4", "cbnznt": "cbnz r5, . + 4", "beqnt": "beq . + 4",
    "movs": "movs r3, #2", "yield": "yield", "it": "it eq\n  addeq r8, r8, #1",
}
for fname, first in firsts.items():
    for sname, second in seconds.items():
        probe(f"q_{fname}_{sname}", rep(4, first, second), ["cmp r5, r6"])

# Branches: each kind, taken or not, to the next instruction or past one or two halfwords of
# NOPs, from a word boundary or a halfword, after the counter's load or another instruction.
kinds = {
    "b": ("b", True), "bw": ("b.w", True), "bl": ("bl", True),
    "beqT": ("beq", True), "beqN": ("beq", False), "beqwT": ("beq.w", True),
    "beqwN": ("beq.w", False), "cbzT": ("cbz r5,", True), "cbzN": ("cbz r6,", False),
}
befores = {"": [], "A": ["adds r2, r2, #1"], "W": ["add.w r2, r2, #1"]}
for kname, (insn, taken) in kinds.items():
    for skip in (0, 1, 2):
        for bname, before in befores.items():
            if bname and skip == 1:
                continue
            body = before + [f"{insn} 1f"] + rep(skip, "nop") + ["1:"]
            flags = ["cmp r5, r5"] if taken else ["cmp r5, r6"]
            if bname == "A":  # ADDS sets Z from r2, which the setup clears.
                flags = ["movs r2, #0" if not taken else "movs r2, #0", "cmp r5, r5" if taken else "cmp r5, r6"]
                body = ["cmp r5, r5" if taken else "cmp r5, r6"] + [f"{insn} 1f"] + rep(skip, "nop") + ["1:"]
            both(f"k{kname}{skip}{bname}", body, flags)

# Barriers and other instructions.
for n in (1, 2):
    probe(f"dsb_{n}", rep(n, "dsb"))
    probe(f"isb_{n}", rep(n, "isb"))
probe("dmb_1", ["dmb"])
probe("str_dsb_1", ["str r3, [r4, #16]", "dsb"])
probe("nop_isb_1", ["nop", "isb"])
probe("cpsie_1", ["cpsie i"])
probe("sev_1", ["sev"])

# Divides, one at a time, after the dividend and divisor are set up.
def div(name, n, d, insn="udiv", after=()):
    probe(name, [f"{insn} r8, r2, r3"] + list(after), [f"ldr r2, ={n}", f"ldr r3, ={d}"])


for n, d in [
    (1, 1), (0, 1), (1, 0), (1, 2), (0xFF, 1), (0x100, 1), (0xFFFF, 1), (0x10000, 1),
    (0xFFFFFFFF, 1), (0xFFFFFFFF, 0xFF), (0xFFFFFFFF, 0xFFFFFFFF), (0xFF, 0xFF), (0xFF, 0x80),
    (0xFF, 0x7F), (0xFFFF, 0xFF), (0x8000, 1), (0x7FFF, 1), (0x1FF, 1), (0x3FF, 1), (0x7FF, 1),
    (0xFFF, 1), (0x1FFF, 1), (0x3FFF, 1), (0x1FFFF, 1), (0xFFFFFF, 1), (0x1000000, 1), (3, 1),
    (7, 1), (0xF, 1), (0x1F, 1), (0x3F, 1), (0x7F, 1), (0xFF, 2), (0xFF, 3), (0xFF, 0xF),
    (0xFF, 0x10), (0xFFFFFFFF, 0x10000), (0xFFFFFFFF, 0xFFFF), (0xFFFFFFFF, 0x80000000),
    (0x80000000, 1),
]:
    div(f"d1_{n:x}_{d:x}", n, d)
for name, n, d in [
    ("m1_1", -1, 1), ("m256_1", -256, 1), ("255_m1", 255, -1), ("m255_m1", -255, -1),
    ("min_m1", 0x80000000, -1), ("min_1", 0x80000000, 1), ("m1_0", -1, 0), ("m255_16", -255, 16),
]:
    div(f"s1_{name}", n, d, "sdiv")
for name, after in [
    ("add", ["add.w r9, r8, r6"]), ("indep", ["add.w r9, r7, r6"]),
    ("indep2", ["add.w r9, r7, r6", "add.w r10, r7, r6"]), ("ldr", ["ldr.w r9, [r4]"]),
    ("mul", ["mul r9, r7, r6"]), ("div", ["udiv r9, r2, r3"]), ("nop", ["nop"]),
]:
    div(f"du_{name}", 0xFF, 1, after=after)

# PendSV, pended with a barrier so that it is taken before the counter is read again.
# When a PendSV pended by a store is taken: after k 32-bit NOPs, whether its handler has
# run by a load that follows them (1), or not (0). The data's word 21, at 84, starts as 21.
for k in range(8):
    probe(f"pend_w{k}", ["str r3, [r2]"] + rep(k, "nop.w") + [
        "ldr r2, [r4, #84]", "subs r0, r2, #21", "it ne", "movne r0, #1", "bx r11",
        ".ltorg"], ["ldr r2, =0xE000ED04", "mov r3, #1 << 28"], ends=True)
probe("pend_sled_w", ["str r3, [r2]"] + rep(24, "nop.w") + [
    "ldr r2, [r4, #84]", "subs r0, r2, r1", "bx r11", ".ltorg"],
    ["ldr r2, =0xE000ED04", "mov r3, #1 << 28"], ends=True)
probe("pend_sled_n", ["str r3, [r2]"] + rep(48, "nop") + [
    "ldr r2, [r4, #84]", "subs r0, r2, r1", "bx r11", ".ltorg"],
    ["ldr r2, =0xE000ED04", "mov r3, #1 << 28"], ends=True)
probe("pend_sled_add", ["str r3, [r2]"] + rep(24, "add.w r8, r8, #1") + [
    "ldr r2, [r4, #84]", "subs r0, r2, r1", "bx r11", ".ltorg"],
    ["ldr r2, =0xE000ED04", "mov r3, #1 << 28"], ends=True)
probe("pend_sled_dsb", ["str r3, [r2]", "dsb"] + rep(24, "nop.w") + [
    "ldr r2, [r4, #84]", "subs r0, r2, r1", "bx r11", ".ltorg"],
    ["ldr r2, =0xE000ED04", "mov r3, #1 << 28"], ends=True)
probe("pend_sled_isb", ["str r3, [r2]", "isb"] + rep(24, "nop.w") + [
    "ldr r2, [r4, #84]", "subs r0, r2, r1", "bx r11", ".ltorg"],
    ["ldr r2, =0xE000ED04", "mov r3, #1 << 28"], ends=True)
probe("pend_sled_wd", ["str r3, [r2]", "nop.w", "dsb"] + rep(24, "nop.w") + [
    "ldr r2, [r4, #84]", "subs r0, r2, r1", "bx r11", ".ltorg"],
    ["ldr r2, =0xE000ED04", "mov r3, #1 << 28"], ends=True)
probe("pend_sled_wwd", ["str r3, [r2]", "nop.w", "nop.w", "dsb"] + rep(24, "nop.w") + [
    "ldr r2, [r4, #84]", "subs r0, r2, r1", "bx r11", ".ltorg"],
    ["ldr r2, =0xE000ED04", "mov r3, #1 << 28"], ends=True)

for k in range(9):
    for name, gap, tail in (("n", "nop", ["dsb", "isb"]), ("d", "nop.w", ["dsb", "isb"]),
                            ("l", "nop.w", ["ldm r4, {r5, r6, r7, r8, r9, r10}"])):
        probe(f"pend_{name}{k}", ["str r3, [r2]"] + rep(k, gap) + tail + [
            "ldr r2, [r4, #84]", "movs r5, #0", "movs r6, #1", "movs r7, #3",
            "subs r0, r2, r1", "bx r11", ".ltorg"],
            ["ldr r2, =0xE000ED04", "mov r3, #1 << 28"], ends=True)

# Its handler stores the counter at offset 84 of the data.
for n in (0, 1, 2, 4):
    probe(f"pendsv_nops{n}", ["str r3, [r2]"] + rep(n, "nop") + [
        "dsb", "isb", "ldr r2, [r4, #84]", "subs r0, r2, r1", "bx r11", ".ltorg"],
        ["ldr r2, =0xE000ED04", "mov r3, #1 << 28"], ends=True)

# Check both latency and the stacked PC (bytes from STR). Moving the code
# by a halfword distinguishes alignment from the instruction sequence.
for name, body in (
    ("mov", ["mov r6, r6"] * 2),
    ("pair", ["nop"] * 5),
    ("mix", ["nop.w", "mov r6, r6"]),
    ("load", ["ldr r5, [r4]"]),
    ("stm", ["stm r4, {r5-r10}"]),
    ("div", ["udiv r5, r3, r6"]),
    ("ldm", ["nop", "ldm r4, {r5-r10}"]),
    ("bar", ["nop.w", "dsb"]),
):
    for offset in range(2):
        setup = rep(offset, "nop") + ["ldr r2, =0xE000ED04", "mov r3, #1 << 28"]
        code = ["1:", "str r3, [r2]"] + body + rep(6, "nop.w")
        for result, read in (
            ("time", ["ldr r2, [r4, #84]"]),
            ("pc", ["ldr r2, [r4, #88]", "adr r1, 1b"]),
        ):
            probe(f"pend_{name}_{result}{offset}", code + read + [
                "subs r0, r2, r1", "bx r11", ".ltorg"], setup, ends=True)

out = sys.stdout
out.write("""// SPDX-License-Identifier: Apache-2.0
//
// Generated by probes33.py: timing probes for the Cortex-M33, which run with hw/nrf52/timing's
// (see probes.S there for the registers a probe starts with).
  .syntax unified
  .cpu cortex-m33
  .fpu fpv5-sp-d16
  .thumb
""")
for name, setup, body, ends in probes:
    assert len(name) < 24, name
    out.write(f"""
  .section .probes, "a"
  .word fn_{name}
  998: .ascii "{name}"
  .space 24 - (. - 998b)
  .section .probes.text, "ax"
  .balign 16
  .thumb_func
fn_{name}:
  mov r11, lr
""")
    for line in setup:
        out.write(f"  {line}\n")
    out.write("  ldr r1, [r0]\n")
    for line in body:
        out.write(f"{line}\n" if line.endswith(":") else f"  {line}\n")
    if not ends:
        out.write("  ldr r2, [r0]\n  subs r0, r2, r1\n  bx r11\n  .ltorg\n")
