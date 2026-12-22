#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Writes the ESP32-C6 timing probe, and shows its captures.

  timing.py write timing.c            writes the probe, for build.sh
  timing.py show capture.txt [other]  lists the cycles of each sequence, beside another capture

Each case is a short sequence of instructions between two reads of mpccr, at a multiple of 64
bytes. It runs four times, counting cycles, cycles, cycles and instructions. The probe gives the pair
(first | second << 16, third | instructions << 16) for each, in the order of cases(), so the first
run shows what a jump costs before its target is remembered.
"""

import sys

NEAR = "li a0,0x40808000;"  # In the same 128 KB of SRAM as the code.
FAR = "li a0,0x40860000;"
SETTLE = "nop;nop;nop;nop;"
LR = ".word 0x1005232f;"  # lr.w t1,(a0): the assembler is told of no A extension.
SC = ".word 0x186523af;"  # sc.w t2,t1,(a0)
AMO = ".word 0x0065232f;"  # amoadd.w t1,t1,(a0)

DEVICES = {
    "clint": 0x20001810,
    "plic": 0x20001090,
    "intpri": 0x600C508C,
    "systimer": 0x6000A034,
    "uart": 0x6000005C,
    "pcr": 0x60096004,
    "intmtx": 0x60010000,
    "lpsram": 0x50000000,
}


def wide(code):
    """All of it in 32-bit instructions."""
    return ".option push;.option norvc;" + code + ".option pop;"


def jumps(count, extra=""):
    """A loop of eight, with this many jumps besides the one back."""
    body = "".join("j 1f;nop;.balign 8;1: nop;" for _ in range(count))
    return wide(
        "li t1,8;.balign 8;9:" + body + extra
        + "addi t1,t1,-1;beq t1,zero,8f;j 9b;.balign 8;8: nop;"
    )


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
    yield "j, j, j", wide(".balign 8;j 1f;.balign 8;1: j 2f;.balign 8;2: j 3f;.balign 8;3: nop;")
    yield "j, nop, j", wide(".balign 8;j 1f;.balign 8;1: nop;j 2f;.balign 8;2: nop;")
    yield "branch on, taken", wide(".balign 8;beq zero,zero,1f;nop;1: nop;")
    yield "branch on, taken, split", (
        wide(".balign 8;beq zero,zero,1f;") + "c.nop;" + wide("1: nop;") + "c.nop;"
    )
    yield "branch on, not taken", wide(".balign 8;bne zero,zero,1f;nop;1: nop;")
    yield "branch back, taken", wide(
        ".balign 8;j 2f;.balign 8;1: nop;j 3f;.balign 8;2: nop;beq zero,zero,1b;.balign 8;3: nop;"
    )
    yield "branch back, not taken", wide(
        ".balign 8;j 2f;.balign 8;1: nop;.balign 8;2: nop;bne zero,zero,1b;nop;"
    )
    yield "jr", wide("la t0,1f;nop;nop;.balign 8;jr t0;.balign 8;1: nop;")
    yield "jr to a split nop", (
        wide("la t0,1f;nop;nop;.balign 8;jr t0;") + "c.nop;" + wide("1: nop;") + "c.nop;"
    )
    yield "call and return", wide(
        ".balign 8;j 2f;.balign 8;1: nop;ret;.balign 8;2: nop;jal ra,1b;.balign 8;nop;"
    )
    for count in (1, 2, 5, 10):
        yield f"loop of {count}", wide(f"li t1,{count};.balign 8;1: addi t1,t1,-1;bne t1,zero,1b;")
        yield f"short loop of {count}", f"li a1,{count};.balign 8;1: c.addi a1,-1;c.bnez a1,1b;"
    yield "split loop of 10", (
        "li a1,10;.balign 4;c.nop;1:" + wide("addi a1,a1,-1;bne a1,zero,1b;") + "c.nop;"
    )
    for count in (1, 2, 3, 4, 5, 8):
        yield f"{count + 1} jumps, 8 times", jumps(count)
    yield "4 jumps and a branch on", jumps(3, "beq zero,zero,1f;nop;.balign 8;1: nop;")
    yield "4 jumps and a branch back", jumps(3, "1: nop;bne zero,zero,1b;nop;nop;")
    # Waits for results.
    for name, code in {
        "lw, other": "lw t0,0(a0);add t1,t2,t2;",
        "lw, use": "lw t0,0(a0);add t1,t0,t0;",
        "lbu, use": "lbu t0,0(a0);add t1,t0,t0;",
        "lw, nop, use": "lw t0,0(a0);nop;add t1,t0,t0;",
        "lw, store it": "lw t0,0(a0);sw t0,4(a0);",
        "lw, branch on it": "lw t0,0(a0);bne t0,t0,1f;1: nop;",
        "lw, multiply": "lw t0,0(a0);mul t1,t0,t0;",
        "lw, divide": "lw t0,0(a0);div t1,t0,t0;",
        "lw, csrw": "lw t0,0(a0);csrw mscratch,t0;",
        "lw, lw, use the first": "lw t0,0(a0);lw t1,4(a0);add t2,t0,t0;",
        "4 lw": "lw t0,0(a0);" * 4,
        "4 sw": "sw t0,0(a0);" * 4,
        "sw, lw": "sw t0,0(a0);lw t1,0(a0);",
        "add, address": "addi a0,a0,0;lw t0,0(a0);",
        "lw across words": "lw t0,2(a0);nop;",
        "lw across words, use": "lw t0,2(a0);add t0,t0,t0;",
        "lh across words": "lh t0,3(a0);nop;",
        "lh within a word": "lh t0,1(a0);nop;",
        "sw across words": "sw t0,1(a0);nop;",
        "mul, use": "mul t0,t1,t2;add t0,t0,t0;",
        "4 mul": "mul t0,t1,t2;" * 4,
        "mulh": "mulh t0,t1,t2;nop;",
        "mulhu, use": "mulhu t0,t1,t2;add t0,t0,t0;",
        "3 mulhsu": "mulhsu t0,t1,t2;" * 3,
        "div": "div t0,t1,t2;nop;",
        "divu, use": "divu t0,t1,t2;add t0,t0,t0;",
        "rem, remu": "rem t0,t1,t2;remu t0,t1,t2;",
        "lr": LR + "nop;",
        "lr, use": LR + "add t1,t1,t1;",
        "sc that fails": "nop;" + SC + "nop;",
        "lr, 2 nop, sc": LR + "nop;nop;" + SC + "nop;",
        "amoadd": AMO + "nop;",
        "amoadd, use": AMO + "add t1,t1,t1;",
        "2 amoadd": AMO * 2 + "nop;",
        "fence": ".balign 8;nop;fence;nop;",
        "2 fence": ".balign 8;fence;.balign 8;fence;.balign 8;nop;",
        "fence.i": ".balign 8;nop;.word 0x0000100f;nop;",
    }.items():
        yield name, wide(FAR + SETTLE + code)
    own = FAR + "sw a0,0(a0);sw zero,4(a0);" + SETTLE + "lw t0,0(a0);"
    yield "lw, address", wide(own + "lw t1,0(t0);")
    yield "lw, nop, address", wide(own + "nop;lw t1,0(t0);")
    yield "lw, 2 nop, address", wide(own + "nop;nop;lw t1,0(t0);")
    yield "lw, store address", wide(own + "sw zero,4(t0);")
    yield "lw, amo address", wide(own + ".word 0x0062a32f;nop;")
    yield "mul, address", wide(FAR + "li t2,1;nop;mul a0,a0,t2;lw t0,0(a0);")
    yield "mul, nop, address", wide(FAR + "li t2,1;nop;mul a0,a0,t2;nop;lw t0,0(a0);")
    yield "csrr, address", wide(
        FAR + "csrw mscratch,a0;" + SETTLE + "csrr t0,mscratch;lw t1,0(t0);"
    )
    yield "lw, jr", wide(
        FAR + "la t0,1f;sw t0,0(a0);" + SETTLE + ".balign 8;lw t0,0(a0);jr t0;.balign 8;1: nop;"
    )
    # Code and data in the same part of SRAM.
    yield "8 lw near", wide(NEAR + SETTLE + "lw t0,0(a0);" * 8)
    yield "8 lw near, 4 on", wide(NEAR + SETTLE + "lw t0,4(a0);" * 8)
    yield "8 lw near, in turn", wide(NEAR + SETTLE + "".join(f"lw t0,{4 * i}(a0);" for i in range(8)))
    # CSRs.
    for csr in (0x300, 0x303, 0x304, 0x305, 0x340, 0x341, 0x342, 0x343, 0x344, 0x000, 0x004, 0x005,
                0x041, 0x042, 0x044, 0x3A0, 0x3B0, 0x7A0, 0x7A1, 0x7A5, 0x7E0, 0x7E2, 0xBC0, 0xF14):
        yield f"csrr {csr:03x}", wide(f"csrr t0,{csr};nop;nop;")
    for csr in (0x300, 0x303, 0x304, 0x305, 0x340, 0x341, 0x000, 0x3A0, 0x3B0, 0x7A1, 0xBC0):
        yield f"csrw {csr:03x}", wide(f"csrr t0,{csr};" + SETTLE + f"csrw {csr},t0;nop;nop;")
    # Devices. A device on the slower bus begins an access at one of its own cycles.
    for name, address in DEVICES.items():
        ready = f"li a0,{address};" + SETTLE + "lw t0,0(a0);" + "nop;" * 24
        yield f"{name}: lw", wide(ready + "lw t0,0(a0);nop;")
        yield f"{name}: lw, use", wide(ready + "lw t0,0(a0);add t0,t0,t0;")
        yield f"{name}: 3 lw", wide(ready + "lw t0,0(a0);" * 3 + "nop;")
        yield f"{name}: sw", wide(ready + "sw t0,0(a0);nop;")
        yield f"{name}: 3 sw", wide(ready + "sw t0,0(a0);" * 3 + "nop;")
    # Traps. The results are the time from one read of mpccr, in t1, to another.
    start = "la t0,7f;csrr t3,mtvec;csrw mtvec,t0;" + SETTLE
    end = "csrw mtvec,t3;j 8f;.balign 256;7:"
    span = ".balign 8;8: nop;sub t0,{},{};csrr a6,0x7e2;sub a6,a6,t0;nop;"
    back = "csrr t5,0x7e2;csrr t4,mepc;addi t4,t4,4;csrw mepc,t4;nop;nop;csrr t6,0x7e2;mret;"
    trap = start + ".balign 8;csrr t1,0x7e2;{};csrr t2,0x7e2;nop;" + end + back
    yield "ecall to its handler", wide(trap.format("ecall") + span.format("t5", "t1"))
    yield "illegal to its handler", wide(trap.format(".word -1") + span.format("t5", "t1"))
    yield "mret", wide(trap.format("ecall") + span.format("t2", "t6"))
    handler = "j 6f;" * 32 + "6: csrr t5,0x7e2;sw zero,0(t0);lw zero,0(t0);" + SETTLE * 4 + "mret;"
    for name, address in (("intpri", 0x600C5090), ("clint", 0x20001800)):
        ready = start + f"li t0,{address};li t2,1;"
        tail = "nop;" * 24 + "csrci mstatus,8;" + end + handler + span.format("t5", "t1")
        raise_it = "csrsi mstatus,8;" + SETTLE + ".balign 8;csrr t1,0x7e2;sw t2,0(t0);"
        yield f"{name}: sw to its handler", wide(ready + raise_it + tail)
        yield f"{name}: the same, in divisions", wide(ready + raise_it + "div t4,t0,t2;" * 6 + tail)
        yield f"{name}: pending, then enabled", wide(
            ready + "sw t2,0(t0);lw zero,0(t0);" + SETTLE * 5
            + ".balign 8;csrr t1,0x7e2;csrsi mstatus,8;" + tail
        )


def write(path):
    code = []
    listed = list(cases())
    for number, (_, body) in enumerate(listed):
        code += [".balign 64", f"case{number}:", "mv a5,ra", ".option norvc", "nop", "nop", "nop"]
        code += [".balign 4", "csrr a6,0x7e2", ".option rvc", *filter(None, body.split(";"))]
        code += [".balign 4", ".option norvc", "csrr a7,0x7e2", ".option rvc", "sub a0,a7,a6", "jr a5"]
    code += [".balign 4", ".globl cases", "cases:"]
    code += [f".word case{number}" for number in range(len(listed))]
    text = "\n".join(f'    "{line.strip()}\\n"' for line in code)
    with open(path, "w", encoding="ascii") as out:
        out.write(f"""// Written by timing.py.
#include <stdint.h>
extern uint32_t signature[];
extern volatile uint32_t trap_record[4];
typedef uint32_t (*Case)(void);
extern const Case cases[];
#define REG(address) (*(volatile uint32_t*)(address))
#define WRITE(csr, value) __asm__ volatile("csrw " #csr ",%0" ::"r"(value))
void fatal(void) {{
  signature[0] = 1;
  signature[1] = trap_record[0];
  signature[2] = trap_record[1];
  for (;;) {{
  }}
}}
__asm__(
    ".section .text\\n.option push\\n.option norelax\\n"
{text}
    ".option pop\\n");
int main(void) {{
  static const uint8_t events[] = {{1, 1, 1, 2}};
  REG(0x60010000 + 4 * 22) = 5;  // The first software interrupt, to line 5.
  REG(0x600C500C + 4 * 5) = 3;
  REG(0x600C5000) |= 1u << 5;
  WRITE(mie, 1u << 5 | 1u << 3);
  WRITE(0x7E1, 1);
  for (uint32_t i = 0; i < {len(listed)}; ++i) {{
    uint32_t counts[4];
    for (uint32_t n = 0; n < 4; ++n) {{
      WRITE(0x7E0, events[n]);
      counts[n] = cases[i]() & 0xFFFF;
    }}
    signature[1 + 2 * i] = counts[0] | counts[1] << 16;
    signature[2 + 2 * i] = counts[2] | counts[3] << 16;
  }}
  signature[0] = {len(listed)};
  return 0;
}}
""")


def read(path):
    with open(path, encoding="ascii") as lines:
        pairs = [[int(v, 16) for v in line.split()[:2]] for line in lines if line.startswith("0x")]
    return [(a & 0xFFFF, a >> 16, b & 0xFFFF, b >> 16) for a, b in pairs]


def show(paths):
    captures = [read(path) for path in paths]
    print(f"{'':28}" + "   first second  third  instr" * len(captures))
    for number, (name, _) in enumerate(cases()):
        rows = [capture[number] for capture in captures]
        mark = "" if all(row == rows[0] for row in rows) else "  *"
        print(f"{name:28}" + "".join("".join(f"{v:7}" for v in row) + "  " for row in rows) + mark)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "write":
        write(sys.argv[2])
    elif len(sys.argv) >= 3 and sys.argv[1] == "show":
        show(sys.argv[2:])
    else:
        sys.exit(__doc__)
