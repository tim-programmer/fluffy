#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Writes the timing probe for the ESP32-C6's LP core, and shows its captures.

  lptiming.py write timing FILE.c          writes the HP CPU's half of the probe, for build.sh
  lptiming.py show timing CAPTURE [OTHER]  lists the cycles of each sequence, beside another capture

With "mixed" for "timing", it is the lpmixed probe: mostly random sequences.

Each case is a short sequence of instructions between two reads of a counter. The HP CPU copies it
to 0x50001000 in LP SRAM, and lptiming_core.c runs it there, four times for each count. While it
runs, the HP CPU leaves LP SRAM alone, except in the "busy" run, when it reads it in a loop.
The probe gives two pairs for each case, in the order of cases():
  (first | second << 16, fourth | busy << 16)                 in cycles
  (instructions | loads' waits << 16, fetches' waits | 0)     by minstret and events 3 and 4
"""

import random
import sys

NEAR = "li a0,0x50001C00;"  # LP SRAM is all one memory to the LP core.
SETTLE = "nop;nop;nop;nop;"

DEVICES = {
    "hpsram": 0x40860000,
    "lpuart": 0x600B1404,
    "lptimer": 0x600B0C3C,
    "pmu": 0x600B0174,
    "lpperi": 0x600B2820,
    "lpaon": 0x600B1000,
    "systimer": 0x6000A034,
    "uart": 0x6000005C,
    "pcr": 0x60096004,
}


def wide(code):
    """All of it in 32-bit instructions."""
    return ".option push;.option norvc;" + code + ".option pop;"


def sequence(pick, stores=("sw",)):
    """Instructions at random, with their registers, sizes and jumps."""
    code = NEAR + "li t0,3;li t1,5;li t2,7;li a1,9;li a2,-4;li a3,0;"
    regs = ("t0", "t1", "t2", "a1", "a2", "a3")
    label = 1
    for _ in range(pick.randrange(10, 20)):
        rd, rs, rt = (pick.choice(regs) for _ in range(3))
        kind = pick.randrange(16)
        skipped = ""
        if kind < 4:
            one = f"add {rd},{rs},{rt};"
        elif kind < 6:
            one = f"lw {rd},{4 * pick.randrange(8)}(a0);"
        elif kind == 6:
            one = f"lw {rd},{pick.randrange(32)}(a0);"
        elif kind == 7:
            one = f"lhu {rd},{pick.randrange(32)}(a0);"
        elif kind < 10:
            one = f"sw {rs},{4 * pick.randrange(8, 16)}(a0);"
            if len(stores) > 1:
                one = f"{pick.choice(stores)} {rs},{pick.randrange(32, 64)}(a0);"
        elif kind == 10:
            one = f"mul {rd},{rs},{rt};"
        elif kind == 11:
            one = pick.choice(("mulh", "divu", "rem")) + f" {rd},{rs},{rt};"
        elif kind == 12:
            one = f"csrr {rd},mscratch;"
        elif kind == 13:
            one = f"amoadd.w {pick.choice(('a4', 'a7'))},{rs},(a0);"
        else:
            jump = pick.choice(("j ", "beq zero,zero,", "bne zero,zero,", f"beq {rs},{rs},"))
            one = f"{jump}{label}f;"
            skipped = "c.nop;" * pick.randrange(4) + f"{label}:"
            label = label % 9 + 1
        code += one if pick.randrange(2) else wide(one)
        code += skipped
    return code


def cases():
    yield "nothing", ""
    yield "8 nop", wide("nop;" * 8)
    yield "8 c.nop", "c.nop;" * 8
    yield "c.nop, 4 nop, c.nop", "c.nop;" + wide("nop;" * 4) + "c.nop;"
    # Jumps and branches.
    yield "j to a word", wide(".balign 8;j 1f;nop;1: nop;")
    yield "j to a split nop", wide(".balign 8;j 1f;") + "c.nop;" + wide("1: nop;") + "c.nop;"
    yield "j to c.nop at 2", wide(".balign 8;j 1f;") + "c.nop;1: c.nop;"
    yield "c.j", ".balign 8;c.j 1f;c.nop;1: c.nop;c.nop;"
    yield "j, j", wide(".balign 8;j 1f;.balign 8;1: j 2f;.balign 8;2: nop;")
    yield "beq on, taken", wide(".balign 8;beq zero,zero,1f;nop;1: nop;")
    yield "beq on, taken, split", (
        wide(".balign 8;beq zero,zero,1f;") + "c.nop;" + wide("1: nop;") + "c.nop;"
    )
    yield "beq on, not taken", wide(".balign 8;bne zero,zero,1f;nop;1: nop;")
    yield "4 beq, not taken", wide(".balign 8;bne zero,zero,1f;bne zero,zero,1f;bne zero,zero,1f;"
                                   "bne zero,zero,1f;1: nop;")
    yield "c.beqz, taken", "li a1,0;.balign 4;c.beqz a1,1f;c.nop;1: c.nop;c.nop;"
    yield "beq back, taken", wide(
        ".balign 8;j 2f;.balign 8;1: nop;j 3f;.balign 8;2: nop;beq zero,zero,1b;.balign 8;3: nop;"
    )
    yield "jr", wide("la t0,1f;nop;nop;.balign 8;jr t0;.balign 8;1: nop;")
    yield "jr to a split nop", (
        wide("la t0,1f;nop;nop;.balign 8;jr t0;") + "c.nop;" + wide("1: nop;") + "c.nop;"
    )
    yield "call and return", wide(
        ".balign 8;j 2f;.balign 8;1: nop;ret;.balign 8;2: nop;jal ra,1b;.balign 8;nop;"
    )
    for count in (1, 2, 10):
        yield f"loop of {count}", wide(f"li t1,{count};.balign 8;1: addi t1,t1,-1;bne t1,zero,1b;")
        yield f"short loop of {count}", f"li a1,{count};.balign 8;1: c.addi a1,-1;c.bnez a1,1b;"
    yield "split loop of 10", (
        "li a1,10;.balign 4;c.nop;1:" + wide("addi a1,a1,-1;bne a1,zero,1b;") + "c.nop;"
    )
    for name, code in {
        "lw, other": "lw t0,0(a0);add t1,t2,t2;",
        "lw, use": "lw t0,0(a0);add t1,t0,t0;",
        "lw, nop, use": "lw t0,0(a0);nop;add t1,t0,t0;",
        "lbu, use": "lbu t0,0(a0);add t1,t0,t0;",
        "lw, store it": "lw t0,0(a0);sw t0,4(a0);",
        "lw, beq on it": "lw t0,0(a0);bne t0,t0,1f;1: nop;",
        "lw, mul": "lw t0,0(a0);mul t1,t0,t0;",
        "4 lw": "lw t0,0(a0);" * 4,
        "8 lw": "lw t0,0(a0);" * 8,
        "8 lw in turn": "".join(f"lw t0,{4 * i}(a0);" for i in range(8)),
        "4 sw": "sw t0,0(a0);" * 4,
        "8 sw": "sw t0,0(a0);" * 8,
        "sw, 4 nop, sw": "sw t0,0(a0);nop;nop;nop;nop;sw t0,0(a0);",
        "sw, lw": "sw t0,0(a0);lw t1,0(a0);",
        "lw, sw": "lw t1,0(a0);sw t0,0(a0);",
        "lw, address": "sw a0,0(a0);lw t0,0(a0);lw t1,0(t0);",
        "lw across words": "lw t0,2(a0);nop;",
        "lw across words, use": "lw t0,2(a0);add t0,t0,t0;",
        "lh across words": "lh t0,3(a0);nop;",
        "lh within a word": "lh t0,1(a0);nop;",
        "sw across words": "sw t0,1(a0);nop;",
        "mul": "mul t0,t1,t2;nop;",
        "mul, use": "mul t0,t1,t2;add t0,t0,t0;",
        "4 mul": "mul t0,t1,t2;" * 4,
        "mulh": "mulh t0,t1,t2;nop;",
        "mulhu, use": "mulhu t0,t1,t2;add t0,t0,t0;",
        "3 mulhsu": "mulhsu t0,t1,t2;" * 3,
        "div": "li t1,1000;li t2,7;div t0,t1,t2;nop;",
        "div, small": "li t1,1;li t2,7;div t0,t1,t2;nop;",
        "div, negative": "li t1,-1000;li t2,7;div t0,t1,t2;nop;",
        "div by 0": "li t1,1000;li t2,0;div t0,t1,t2;nop;",
        "divu by 0, use": "li t2,0;divu t0,t1,t2;add t0,t0,t0;",
        "rem by 0": "li t2,0;rem t0,t1,t2;nop;",
        "remu": "li t1,1000;li t2,7;remu t0,t1,t2;nop;",
        "2 divu": "li t1,1000;li t2,7;divu t0,t1,t2;divu t0,t1,t2;",
        "lr": "lr.w t1,(a0);nop;",
        "sc that fails": "nop;sc.w t2,t1,(a0);nop;",
        "lr, 2 nop, sc": "lr.w t1,(a0);nop;nop;sc.w t2,t1,(a0);nop;",
        "amoadd": "amoadd.w t1,t2,(a0);nop;",
        "amoadd, use": "amoadd.w t1,t2,(a0);add t1,t1,t1;",
        "2 amoadd": "amoadd.w t1,t2,(a0);" * 2 + "nop;",
        "amoswap": "amoswap.w t1,t2,(a0);nop;",
        "amomax": "amomax.w t1,t2,(a0);nop;",
        "fence": ".balign 8;nop;fence;nop;",
        "2 fence": ".balign 8;fence;.balign 8;fence;.balign 8;nop;",
        "fence.i": ".balign 8;nop;.word 0x0000100f;nop;",
    }.items():
        yield name, wide(NEAR + SETTLE + code)
        # The same from the second half of a word.
        yield name + ", at 2", wide(NEAR + SETTLE) + "c.nop;" + wide(code) + "c.nop;"
    yield "c.lw, c.add", NEAR + "li a1,1;.balign 4;c.lw a2,0(a0);c.add a1,a1;"
    yield "4 c.lw", NEAR + ".balign 4;" + "c.lw a2,0(a0);" * 4
    yield "8 c.lw", NEAR + ".balign 4;" + "c.lw a2,0(a0);" * 8
    yield "8 c.sw", NEAR + ".balign 4;" + "c.sw a2,0(a0);" * 8
    yield "8 c.lw, c.nop", NEAR + ".balign 4;" + "c.lw a2,0(a0);c.nop;" * 8
    # CSRs.
    for csr in (0x300, 0x301, 0x304, 0x305, 0x320, 0x340, 0x341, 0x342, 0x344, 0x3A0, 0x7A1, 0xB00,
                0xB02, 0xF14):
        yield f"csrr {csr:03x}", wide(f"csrr t0,{csr};nop;nop;")
    for csr in (0x300, 0x304, 0x305, 0x320, 0x340, 0x341, 0x7A0):
        yield f"csrw {csr:03x}", wide(f"csrr t0,{csr};" + SETTLE + f"csrw {csr},t0;nop;nop;")
    yield "csrsi, csrci mstatus", wide("csrsi mstatus,0;csrci mstatus,0;nop;nop;")
    # Devices, and HP SRAM. What is on another clock takes a time that varies.
    for name, address in DEVICES.items():
        ready = f"li a0,{address};" + SETTLE + "lw t0,0(a0);" + "nop;" * 24
        yield f"{name}: lw", wide(ready + "lw t0,0(a0);nop;")
        yield f"{name}: lw, use", wide(ready + "lw t0,0(a0);add t0,t0,t0;")
        yield f"{name}: 3 lw", wide(ready + "lw t0,0(a0);" * 3 + "nop;")
        yield f"{name}: sw", wide(ready + "sw t0,0(a0);nop;")
        yield f"{name}: 3 sw", wide(ready + "sw t0,0(a0);" * 3 + "nop;")
        # A division leaves time for the fetches.
        yield f"{name}: lw, div", wide(ready + "li t2,7;lw t0,0(a0);div t1,a0,t2;nop;")
        yield f"{name}: sw, div", wide(ready + "li t2,7;sw t0,0(a0);div t1,a0,t2;nop;")
        yield f"{name}: div, 2 lw", wide(
            ready + "li t2,7;div t1,a0,t2;" + "lw t0,0(a0);" * 2 + "div t1,a0,t2;"
        )
        yield f"{name}: 32 lw", wide(ready + "lw t0,0(a0);" * 32 + "nop;")
    # Traps. The results are the time from one read of the counter, in t1, to another. Exceptions
    # and interrupts have vectors, so all of them jump on.
    start = "la t0,7f;csrr t3,mtvec;csrw mtvec,t0;" + SETTLE
    end = "csrw mtvec,t3;j 8f;.balign 256;7:" + "j 6f;" * 32
    span = ".balign 8;8: nop;sub t0,{},{};csrr a6,0xb00;sub a6,a6,t0;nop;"
    back = "6: csrr t5,0xb00;csrr t4,mepc;addi t4,t4,4;csrw mepc,t4;nop;nop;csrr t6,0xb00;mret;"
    trap = start + ".balign 8;csrr t1,0xb00;{};csrr t2,0xb00;nop;" + end + back
    yield "ecall to its handler", wide(trap.format("ecall") + span.format("t5", "t1"))
    yield "illegal to its handler", wide(trap.format(".word -1") + span.format("t5", "t1"))
    yield "mret", wide(trap.format("ecall") + span.format("t2", "t6"))
    # The LP UART's interrupt "transmit FIFO empty", which is raw from the start.
    handler = "6: csrr t5,0xb00;sw zero,0(t0);lw zero,0(t0);" + SETTLE * 4 + "mret;"
    ready = start + "li t0,0x600B140C;li t2,2;li t4,1<<30;csrw mie,t4;"
    tail = "nop;" * 24 + "csrci mstatus,8;csrw mie,zero;" + end + handler + span.format("t5", "t1")
    raise_it = "csrsi mstatus,8;" + SETTLE + ".balign 8;csrr t1,0xb00;sw t2,0(t0);"
    yield "sw to its handler", wide(ready + raise_it + tail)
    yield "the same, in divisions", wide(ready + raise_it + "div t4,t0,t2;" * 6 + tail)
    yield "pending, then enabled", wide(
        ready + "sw t2,0(t0);lw zero,0(t0);" + SETTLE * 5
        + ".balign 8;csrr t1,0xb00;csrsi mstatus,8;" + tail
    )
    yield "wfi, pending", wide(
        "li t0,0x600B140C;li t2,2;li t4,1<<30;csrw mie,t4;sw t2,0(t0);lw zero,0(t0);" + SETTLE * 5
        + "wfi;nop;sw zero,0(t0);csrw mie,zero;"
    )
    for name, code in {
        "4 sb": "sb t0,1(a0);" * 4,
        "4 sh": "sh t0,2(a0);" * 4,
        "4 sh within a word": "sh t0,1(a0);" * 4,
        "sb, lw": "sb t0,0(a0);lw t1,0(a0);nop;",
        "sb, nop, lw": "sb t0,0(a0);nop;lw t1,0(a0);nop;",
        "sb, 2 nop, lw": "sb t0,0(a0);nop;nop;lw t1,0(a0);nop;",
        "sw, j": "sw t0,0(a0);j 1f;.balign 8;1: nop;",
        "sb, j": "sb t0,0(a0);j 1f;.balign 8;1: nop;",
        "sw, beq": "sw t0,0(a0);beq zero,zero,1f;.balign 8;1: nop;",
        "sh across words": "sh t0,3(a0);nop;",
        "sw across words by 2": "sw t0,2(a0);nop;",
        "2 sw across words": "sw t0,2(a0);" * 2,
        "sb, amoadd": "sb t0,0(a0);amoadd.w t1,t2,(a0);nop;",
    }.items():
        yield name, wide(NEAR + SETTLE + code)
    # To judge a model by.
    for number in range(80):
        yield f"random {number}", sequence(random.Random(0x1B3C0 + number))
    for number in range(40):
        yield f"random stores {number}", sequence(
            random.Random(0x2C6A1 + number), ("sb", "sh", "sw", "sw")
        )


def mix(pick):
    """Everything else that the rules cover, in any order, with slow and fast memory."""
    code = NEAR + "li t3,0x40860000;li t4,0x600B0C3C;li a4,0;"
    code += "".join(f"sw zero,{4 * i}(t3);" for i in range(4))
    code += "li t0,3;li t1,5;li t2,7;li a1,9;li a2,-4;li a3,0;"
    regs = ("t0", "t1", "t2", "a1", "a2", "a3")
    label = 1
    for _ in range(pick.randrange(8, 22)):
        rd, rs, rt = (pick.choice(regs) for _ in range(3))
        near = f"{pick.randrange(32)}(a0)"
        far = f"{pick.randrange(32, 64)}(a0)"
        kind = pick.randrange(26)
        skipped = ""
        if kind < 4:
            one = f"{pick.choice(('add', 'sub', 'xor', 'and', 'or', 'sltu'))} {rd},{rs},{rt};"
        elif kind < 7:
            one = f"{pick.choice(('lw', 'lh', 'lhu', 'lb', 'lbu'))} {rd},{near};"
        elif kind < 10:
            one = f"{pick.choice(('sw', 'sh', 'sb'))} {rs},{far};"
        elif kind == 10:
            one = f"{pick.choice(('mul', 'mulh', 'mulhu', 'mulhsu'))} {rd},{rs},{rt};"
        elif kind == 11:
            one = f"{pick.choice(('div', 'divu', 'rem', 'remu'))} {rd},{rs},{rt};"
        elif kind == 12:
            one = f"csrrw {rd},mscratch,{rs};"
        elif kind == 13:
            one = f"csrrci {rd},{pick.choice(('mstatus', 'mie', 'mcause'))},{pick.choice((0, 1))};"
        elif kind == 14:
            name = pick.choice(("amoadd.w", "amoswap.w", "amoor.w", "amominu.w"))
            one = f"{name} {pick.choice(('a4', 'zero'))},{rs},(a0);"
        elif kind == 15:
            one = f"lr.w a4,(a0);{pick.choice(('', 'nop;', 'c.nop;'))}sc.w a4,{rs},(a0);"
        elif kind == 16:
            one = f"sc.w a4,{rs},(a0);"
        elif kind == 17:
            one = pick.choice(("fence;", ".word 0x0000100f;"))
        elif kind == 18:
            one = f"lw {rd},{4 * pick.randrange(4)}(t3);"
        elif kind == 19:
            one = f"sw {rs},{4 * pick.randrange(4)}(t3);"
        elif kind == 20:
            one = f"lw {rd},0(t4);"
        elif kind == 21:
            one = "sw zero,0(t4);"
        elif kind == 22:
            body = pick.choice(("c.nop;", "nop;", f"lw {rd},0(a0);", f"sw {rs},32(a0);"))
            one = f"li a4,{pick.randrange(1, 5)};{label}:{body}addi a4,a4,-1;bne a4,zero,{label}b;"
            label = label % 9 + 1
        else:
            jump = pick.choice(("j ", "jal a4,", "beq zero,zero,", "bne zero,zero,",
                                f"beq {rs},{rs},", f"bltu {rs},{rt},"))
            one = f"{jump}{label}f;"
            skipped = "c.nop;" * pick.randrange(4) + f"{label}:"
            label = label % 9 + 1
        code += one if pick.randrange(2) or "c.nop" in one else wide(one)
        code += skipped
    return code


def mixed():
    # What comes after a slow access, with the prefetch buffer full and not.
    setup = NEAR + "li a2,9;li t1,5;lui a4,0x40860;sw zero,0(a4);lui a3,0x600b1;addi a3,a3,-0x3c4;"
    for slow in ("lw a1,0(a3)", "sw zero,0(a3)", "lw a1,0(a4)", "sw zero,0(a4)"):
        for after in ("lw a2,0(a0)", "sw a2,32(a0)", "beq zero,zero,1f;1:c.nop", "mul t2,t1,t1"):
            for count in (0, 1):
                code = setup + "fence;nop;nop;" + "c.nop;" * count
                yield f"{slow}; {after}; {count}", f"{code}{slow};{after};c.nop;c.nop;"
    for number in range(260):
        yield f"mix {number}", mix(random.Random(0xC6A0000 + number))


SETS = {"timing": cases, "mixed": mixed}


def write(path, chosen):
    code = [".balign 4"]
    listed = list(SETS[chosen]())
    for number, (_, body) in enumerate(listed):
        code += [".balign 256" if "balign 256" in body else ".balign 16", f"case{number}:"]
        code += ["mv a5,ra", ".option norvc", "nop", "nop", "nop"]
        code += [".balign 4", "csrr a6,0xb00", ".option rvc", *filter(None, body.split(";"))]
        code += [".balign 4", ".option norvc", "csrr a7,0xb00", ".option rvc", "sub a0,a7,a6"]
        code += ["jr a5", ".balign 4", f"end{number}:"]
    code += [".globl cases", "cases:"]
    code += [f".word case{number},end{number}" for number in range(len(listed))]
    text = "\n".join(f'    "{line.strip()}\\n"' for line in code)
    with open(path, "w", encoding="ascii") as out:
        out.write(f"""// Written by lptiming.py.
#include "lp_host.h"
extern const uint32_t* const cases[][2];
__asm__(
    ".section .text\\n.option push\\n.option norelax\\n"
{text}
    ".option pop\\n");

// The sequence, but counting with this counter for mcycle.
static void copy(uint32_t number, uint32_t counter) {{
  volatile uint32_t* to = (volatile uint32_t*)0x50001000;
  for (const uint32_t* from = cases[number][0]; from != cases[number][1]; ++from) {{
    uint32_t word = *from;
    if (word == 0xB0002873 || word == 0xB00028F3) word += (counter - 0xB00) << 20;
    *to++ = word;
  }}
  for (uint32_t i = 0; i < 16; ++i) REG(0x50001C00 + 4 * i) = 0;  // Its data.
}}

// Runs it. Returns 0 if it does not end, and then starts the LP core again.
static int run(uint32_t* results, int busy) {{
  static uint32_t runs;
  MAIL->stop = ++runs;
  if (busy) {{
    const uint32_t start = now();
    while (now() - start < 16 * 100) {{
      for (uint32_t i = 0; i < 64; ++i) (void)REG(0x50003F00);
    }}
  }} else {{
    wait_us(100);
  }}
  if (MAIL->step != runs) wait_us(1000);
  const int ended = MAIL->step == runs;
  for (uint32_t i = 0; i < 4; ++i) results[i] = ended ? MAIL->pairs[i] & 0xFFFF : 0xDEAD;
  if (!ended) {{
    LP_CPU_PWR1 = SLEEP_REQUEST;
    wait_us(100);
    runs = 0;
    start_stage(0);
    wait_us(100);
  }}
  return ended;
}}

int main(void) {{
  signature[0] = 0;
  load();
  allow(0);
  start_stage(0);
  wait_us(200);
  for (uint32_t i = 0; i < {len(listed)}; ++i) {{
    uint32_t quiet[4], busy[4], instructions[4], loads[4], fetches[4];
    copy(i, 0xB00);
    run(quiet, 0);
    run(busy, 1);
    copy(i, 0xB02);
    run(instructions, 0);
    copy(i, 0xB03);
    run(loads, 0);
    copy(i, 0xB04);
    run(fetches, 0);
    put(quiet[0] | quiet[1] << 16, quiet[3] | busy[3] << 16);
    put(instructions[3] | loads[3] << 16, fetches[3]);
  }}
  put_back();
  return 0;
}}
""")


def read(path):
    with open(path, encoding="ascii") as lines:
        pairs = [[int(v, 16) for v in line.split()[:2]] for line in lines if line.startswith("0x")]
    halves = [(a & 0xFFFF, a >> 16, b & 0xFFFF, b >> 16) for a, b in pairs]
    return [one + two[:3] for one, two in zip(halves[::2], halves[1::2])]


def show(chosen, paths):
    captures = [read(path) for path in paths]
    print(f"{'':28}" + "   first second fourth   busy  instr  loads  fetch  " * len(captures))
    for number, (name, _) in enumerate(SETS[chosen]()):
        rows = [capture[number] for capture in captures]
        mark = "" if all(row == rows[0] for row in rows) else "  *"
        print(f"{name:28}" + "".join("".join(f"{v:7}" for v in row) + "  " for row in rows) + mark)


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "write" and sys.argv[2] in SETS:
        write(sys.argv[3], sys.argv[2])
    elif len(sys.argv) >= 4 and sys.argv[1] == "show" and sys.argv[2] in SETS:
        show(sys.argv[2], sys.argv[3:])
    else:
        sys.exit(__doc__)
