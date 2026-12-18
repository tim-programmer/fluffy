// SPDX-License-Identifier: Apache-2.0
//
// The Cortex-M33's coprocessor interface and custom instructions (CDE), in Secure state.
//
// The first part runs on an MCXN947 too (hw/captures/mcxn947-coprocessor.txt): which
// coprocessors CPACR and NSACR show, and how instructions for coprocessors that are absent
// or not enabled fault. Coprocessors that the chip has are never enabled.
//
// With SAMPLE, a second part uses the sample coprocessor of examples/vendor-coprocessor:
// coprocessor 3 through MCR, MRC, MCRR, MRRC and CDP, and coprocessor 4 through CX1 to CX3
// and VCX1 to VCX3. Instructions are written as numbers, so that any assembler will do.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define REG(address) (*(volatile uint32_t*)(address))
#define CFSR REG(0xE000ED28)
#define HFSR REG(0xE000ED2C)
#define SHCSR REG(0xE000ED24)
#define CPACR REG(0xE000ED88)
#define NSACR REG(0xE000ED8C)

extern uint32_t __vectors[];
static uint32_t table[64] __attribute__((aligned(256)));

// The faults since the last report: exception number and CFSR.
static volatile uint32_t seen[4][2];
static volatile unsigned seen_count;

// Notes a fault and skips the instruction.
void handler_c(uint32_t exc_return, uint32_t ipsr, uint32_t* msp) {
  uint32_t* frame = msp;
  if (exc_return & 4) __asm volatile("mrs %0, psp" : "=r"(frame));
  const uint32_t cfsr = CFSR;
  if (seen_count < 4) {
    seen[seen_count][0] = ipsr;
    seen[seen_count][1] = cfsr;
    ++seen_count;
  }
  CFSR = cfsr;
  HFSR = HFSR;
  frame[6] += 4;  // Every instruction here is 32 bits.
}
__attribute__((naked)) void handler_entry(void) {
  __asm volatile(
      "mov r0, lr\n mrs r1, ipsr\n mrs r2, msp\n"
      "push {r0, lr}\n bl handler_c\n pop {r0, pc}\n");
}

static void report(const char* name) {
  printf("%s:", name);
  if (seen_count == 0) printf(" ok");
  for (unsigned i = 0; i < seen_count; ++i) {
    printf(" [exc %lu cfsr %08lx]", (unsigned long)seen[i][0], (unsigned long)seen[i][1]);
  }
  printf("\n");
  seen_count = 0;
}

// Runs one instruction, given as its two halfwords, with r0 to r3 holding a to d first (and
// S0 to S3 the same with VRUN), and keeps r0 to r3 (or S0 to S3) and the flags after.
static uint32_t out[5];
static uint32_t run_flags;  // APSR before RUN_WITH's instruction.
#define RUN_WITH(name, hw1, hw2, a, b, c, d)                                          \
  do {                                                                                \
    register uint32_t r0 __asm("r0") = (a), r1 __asm("r1") = (b), r2 __asm("r2") = (c), \
                                    r3 __asm("r3") = (d);                             \
    uint32_t flags;                                                                   \
    __asm volatile("msr apsr_nzcvq, %5\n"                                             \
                   ".inst.w (" #hw1 " << 16) | " #hw2 "\n"                            \
                   "mrs %4, apsr\n"                                                   \
                   : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "=&r"(flags)              \
                   : "r"(run_flags)                                                   \
                   : "memory", "cc");                                                 \
    out[0] = r0, out[1] = r1, out[2] = r2, out[3] = r3, out[4] = flags;               \
    report(name);                                                                     \
  } while (0)
#define RUN(name, hw1, hw2) RUN_WITH(name, hw1, hw2, 0x10, 0x20, 0x30, 0x40)
#define VRUN(name, hw1, hw2, a, b, c, d)                                              \
  do {                                                                                \
    register uint32_t r0 __asm("r0") = (a), r1 __asm("r1") = (b), r2 __asm("r2") = (c), \
                                    r3 __asm("r3") = (d);                             \
    __asm volatile("vmov s0, s1, r0, r1\n vmov s2, s3, r2, r3\n"                       \
                   ".inst.w (" #hw1 " << 16) | " #hw2 "\n"                            \
                   "vmov r0, r1, s0, s1\n vmov r2, r3, s2, s3\n"                       \
                   : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3)::"memory", "s0", "s1", "s2", \
                     "s3");                                                           \
    out[0] = r0, out[1] = r1, out[2] = r2, out[3] = r3, out[4] = 0;                   \
    report(name);                                                                     \
  } while (0)
__attribute__((unused)) static void show_out(void) {
  printf("  r0 %08lx r1 %08lx r2 %08lx r3 %08lx flags %lx\n", (unsigned long)out[0],
         (unsigned long)out[1], (unsigned long)out[2], (unsigned long)out[3],
         (unsigned long)(out[4] >> 28));
}

static void absent(void) {
  // Which coprocessors there are: CPACR and NSACR keep the bits of only those.
  CPACR = 0xFFFFFFFF;
  NSACR = 0xFFFFFFFF;
  printf("cpacr %08lx nsacr %08lx\n", (unsigned long)CPACR, (unsigned long)NSACR);
  // Coprocessor 7, which the MCXN947 does not have, with its CPACR bits set as far as they
  // go, then coprocessors 0 and 7 with them clear.
  CPACR = 0x00F0C000;
  for (int pass = 0; pass < 2; ++pass) {
    printf("%s\n", pass == 0 ? "cpacr cp7 on" : "cpacr cp0 and cp7 off");
    RUN("mcr p7", 0xEE23, 0x07B4);
    RUN("mrc p7", 0xEE33, 0x07B4);
    RUN("mcr2 p7", 0xFE23, 0x07B4);
    RUN("mcrr p7", 0xEC41, 0x0735);
    RUN("mrrc p7", 0xEC51, 0x0735);
    RUN("cdp p7", 0xEE32, 0x1783);
    RUN("cdp2 p7", 0xFE32, 0x1783);
    RUN("ldc p7", 0xED9D, 0x1700);  // [sp]
    RUN("stc p7", 0xED8D, 0x1700);
    RUN("mrc p0", 0xEE33, 0x00B4);
    RUN("cdp p0", 0xEE32, 0x1083);
    CPACR = 0x00F00000;
  }
}

#ifdef SAMPLE
#define COUNT REG(0x40100000)  // The sample's count of instructions.
#define DWT_CTRL REG(0xE0001000)
#define DWT_CYCCNT REG(0xE0001004)
#define DEMCR REG(0xE000EDFC)

// Cycles CDP p3, opc1, c4, c3, c1, 0 takes, less those of a NOP.
#define CDP_CYCLES(opc1)                                                               \
  ({                                                                                   \
    uint32_t before, after, nop_before, nop_after;                                     \
    __asm volatile("ldr %0, [%4]\n nop\n ldr %1, [%4]\n"                                \
                   "ldr %2, [%4]\n .inst.w (0xEE03 | " #opc1 " << 4) << 16 | 0x4301\n"  \
                   "ldr %3, [%4]\n"                                                    \
                   : "=&r"(nop_before), "=&r"(nop_after), "=&r"(before), "=&r"(after)  \
                   : "r"(&DWT_CYCCNT)                                                 \
                   : "memory");                                                       \
    (after - before) - (nop_after - nop_before);                                       \
  })

static void sample(void) {
  // CPACR full access to coprocessors 3 and 4, and the FPU; coprocessor 0 too, which is not
  // modelled.
  CPACR = 0x00F00000 | 3u << 6 | 3u << 8 | 3u;
  printf("sample: cpacr %08lx\n", (unsigned long)CPACR);
  RUN("mcr p3 c1", 0xEE01, 0x0310);
  RUN("mcr p3 c2", 0xEE02, 0x1310);
  RUN("cdp p3 c3 = c1 * c2", 0xEE11, 0x3302);
  RUN("mrc p3 c3", 0xEE13, 0x2310);
  show_out();
  RUN("cdp p3 c4 = c3 + c1", 0xEE23, 0x4301);
  RUN("mrrc p3 c4", 0xEC51, 0x0304);
  show_out();
  RUN("mcrr p3 c6", 0xEC43, 0x2306);
  RUN_WITH("mrrc p3 c6", 0xEC51, 0x0306, 0, 0, 0, 0);
  show_out();
  RUN_WITH("mcr p3 c0", 0xEE00, 0x0310, 0x90000000, 0, 0, 0);
  RUN_WITH("mrc p3 apsr_nzcv", 0xEE10, 0xF310, 0, 0, 0, 0);
  show_out();
  RUN("mcr p3 opc1 1", 0xEE20, 0x0310);
  RUN("mcr2 p3", 0xFE00, 0x0310);
  RUN("ldc p3", 0xED9D, 0x1300);
  RUN("mrc p0", 0xEE10, 0x0010);
  DEMCR |= 1u << 24;
  DWT_CTRL |= 1;
  const uint32_t add = CDP_CYCLES(2);
  const uint32_t multiply = CDP_CYCLES(1);
  printf("cdp cycles: add %lu multiply %lu\n", (unsigned long)add, (unsigned long)multiply);

  RUN("cx1 p4 r0 0x123", 0xEE02, 0x0423);
  show_out();
  RUN("cx1a p4 r0 1", 0xFE00, 0x0401);
  show_out();
  RUN("cx2 p4 r1 r0 3", 0xEE40, 0x1403);
  show_out();
  RUN("cx3 p4 r2 r0 r1 5", 0xEE80, 0x1492);
  show_out();
  RUN("cx3a p4 r2 r0 r1 5", 0xFE80, 0x1492);
  show_out();
  RUN("cx1d p4 r0 r1 7", 0xEE00, 0x0447);
  show_out();
  RUN_WITH("cx3d p4 r0 r1 r2 r3 0", 0xEE82, 0x3440, 0, 0, 0xFFFFFFFF, 0x10);
  show_out();
  RUN_WITH("cx2 p4 apsr_nzcv r0 1", 0xEE40, 0xF401, 0x60000000, 0, 0, 0);
  show_out();
  run_flags = 0xA0000000;
  RUN("cx2 p4 r1 apsr_nzcv 1", 0xEE4F, 0x1401);
  run_flags = 0;
  show_out();
  RUN("cx1d p4 r1 r2 (odd)", 0xEE00, 0x1447);
  VRUN("vcx1 p4 s2 5", 0xEC20, 0x1405, 0x40000000, 0x40400000, 0, 0);
  show_out();
  VRUN("vcx2 p4 s2 s1 2", 0xEC30, 0x14A0, 0x40000000, 0x40400000, 0, 0);
  show_out();
  VRUN("vcx2a p4 s2 s1 2", 0xFC30, 0x14A0, 0x40000000, 0x40400000, 0x3F800000, 0);
  show_out();
  VRUN("vcx3 p4 s2 s0 s1 1", 0xEC80, 0x1430, 0x40000000, 0x40400000, 0, 0);
  show_out();
  VRUN("vcx3 p4 d1 d0 d0 0", 0xED80, 0x1400, 0x40000000, 0x40400000, 0, 0);
  show_out();
  VRUN("vcx3 p4 q form", 0xED80, 0x1440, 0x40000000, 0x40400000, 0, 0);
  printf("count %lu\n", (unsigned long)COUNT);

  // CPACR allowing coprocessor 3 to privileged code only, which this is, and not 4.
  CPACR = 0x00F00000 | 1u << 6;
  RUN("mcr p3 privileged only", 0xEE01, 0x0310);
  RUN("cx1 p4 off", 0xEE02, 0x0423);
}
#endif

int main(void) {
  memcpy(table, __vectors, sizeof table);
  for (unsigned i = 3; i <= 6; ++i) table[i] = (uint32_t)handler_entry;
  REG(0xE000ED08) = (uint32_t)table;
  SHCSR |= 7u << 16;  // MemManage, BusFault and UsageFault have handlers.
  __asm volatile("dsb\n isb" ::: "memory");
  absent();
#ifdef SAMPLE
  sample();
#endif
  SHCSR &= ~(7u << 16);
  printf("done\n");
  return 0;
}
