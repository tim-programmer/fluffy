// SPDX-License-Identifier: Apache-2.0
//
// Armv8-M system behaviour of a Cortex-M33 in Secure state: the PMSAv8 MPU and the stack
// limits. It prints what it sees rather than checking it, so that the output of an MCXN947
// (hw/mcxn947) and of QEMU's mps2-an505 can be kept, and Fluffy's boards for each must print
// the same. Addresses are printed relative to the program, which differs between the two.
//
// It uses the 32 KB at 0x30000000, which both layouts leave for tests. Built with REAL_HW, it
// also does what QEMU models differently (see the comments below).
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define REG(address) (*(volatile uint32_t*)(address))
#define CFSR REG(0xE000ED28)
#define HFSR REG(0xE000ED2C)
#define MMFAR REG(0xE000ED34)
#define SHCSR REG(0xE000ED24)
#define CCR REG(0xE000ED14)
#define MPU_TYPE REG(0xE000ED90)
#define MPU_CTRL REG(0xE000ED94)
#define MPU_RNR REG(0xE000ED98)
#define MPU_RBAR REG(0xE000ED9C)
#define MPU_RLAR REG(0xE000EDA0)
#define MPU_RBAR_A(n) REG(0xE000EDA4 + 8 * ((n) - 1))
#define MPU_RLAR_A(n) REG(0xE000EDA8 + 8 * ((n) - 1))
#define MAIR0 REG(0xE000EDC0)
#define MAIR1 REG(0xE000EDC4)

#define AREA 0x30000000u  // Memory for the tests.

extern uint32_t __vectors[];
static uint32_t table[64] __attribute__((aligned(256)));

// What the handlers saw: exception number, CFSR, HFSR and MMFAR (only if valid).
static volatile uint32_t seen[8][4];
static volatile unsigned seen_count;
// Where an instruction fault returns to, and where a test resumes if its frame is lost.
static volatile uint32_t resume;
static volatile uint32_t fresh_frame[16] __attribute__((aligned(8)));

static void report(const char* name) {
  printf("%s:", name);
  if (seen_count == 0) printf(" ok");
  for (unsigned i = 0; i < seen_count; ++i) {
    printf(" [exc %lu cfsr %08lx hfsr %08lx mmfar %+ld]", (unsigned long)seen[i][0],
           (unsigned long)seen[i][1], (unsigned long)seen[i][2],
           seen[i][3] == 0 ? 0L : (long)(seen[i][3] - AREA));
  }
  printf("\n");
  seen_count = 0;
}

static int in_program(uint32_t pc) {
  return pc >= (uint32_t)__vectors && pc < (uint32_t)__vectors + 0x40000;
}

// Every fault and SVC comes here. A fault is noted and the faulting instruction skipped; for
// a fault on an instruction fetch, it returns to `resume`. SVC 1 makes Thread mode
// privileged again.
void handler_c(uint32_t exc_return, uint32_t ipsr, uint32_t* msp) {
  uint32_t* frame = msp;
  if (exc_return & 4) __asm volatile("mrs %0, psp" : "=r"(frame));
  if (ipsr == 11) {
    const uint16_t svc = *(uint16_t*)(frame[6] - 2);
    if ((svc & 0xFF) == 1) __asm volatile("msr control, %0\n isb" ::"r"(0));
    return;
  }
  const uint32_t cfsr = CFSR;
  if (seen_count < 8) {
    seen[seen_count][0] = ipsr;
    seen[seen_count][1] = cfsr;
    seen[seen_count][2] = HFSR;
    seen[seen_count][3] = (cfsr & 0x80) ? MMFAR : 0;
    ++seen_count;
  }
  CFSR = cfsr;
  HFSR = HFSR;
  if (!in_program(frame[6]) || (cfsr & 1) != 0) {
    // The instruction cannot be skipped: an instruction fetch, or no frame at all, which
    // only the stack limit tests on PSP can lose. Go on from `resume`, on a frame of our own
    // if need be.
    if ((exc_return & 4) != 0 && !in_program(frame[6])) {
      frame = (uint32_t*)&fresh_frame[8];
      memset(frame, 0, 32);
      frame[7] = 0x01000000;
      __asm volatile("msr psplim, %0\n msr psp, %1" ::"r"(0), "r"(frame));
    }
    frame[6] = resume & ~1u;
    return;
  }
  const uint16_t first = *(uint16_t*)frame[6];
  frame[6] += (first & 0xF800) >= 0xE800 ? 4 : 2;
}
__attribute__((naked)) void handler_entry(void) {
  __asm volatile(
      "mov r0, lr\n"
      "mrs r1, ipsr\n"
      "mrs r2, msp\n"
      "push {r0, lr}\n"
      "bl handler_c\n"
      "pop {r0, pc}\n");
}

// --- The MPU ---

__attribute__((naked, noinline)) static uint32_t load(uint32_t address) {
  __asm volatile("mov r1, r0\n movs r0, #0\n ldr r0, [r1]\n bx lr");
}
__attribute__((naked, noinline)) static void store(uint32_t address) {
  __asm volatile("str r0, [r0]\n bx lr");
}
// Runs fn unprivileged in Thread mode, then comes back with SVC 1.
static void unprivileged(void (*fn)(void)) {
  __asm volatile("msr control, %0\n isb" ::"r"(1));
  fn();
  __asm volatile("svc 1" ::: "memory");
}

static uint32_t target;
static void user_load(void) { load(target); }
static void user_store(void) { store(target); }

static void region(unsigned number, uint32_t base, uint32_t limit, uint32_t ap, uint32_t xn,
                   uint32_t attr) {
  MPU_RNR = number;
  MPU_RBAR = base | ap << 1 | xn;
  MPU_RLAR = ((limit - 1) & ~31u) | attr << 1 | 1;
}

// Calls code at `address`, which returns at once unless it faults.
__attribute__((noinline)) static void call(uint32_t address) {
  extern char after_call[];
  resume = (uint32_t)after_call;
  __asm volatile(
      "blx %0\n"
      ".global after_call\n"
      "after_call:" ::"r"(address | 1)
      : "r0", "r1", "r2", "r3", "r12", "lr", "memory");
}

static void accesses(const char* name, uint32_t address) {
  char line[64];
  target = address;
  load(address);
  snprintf(line, sizeof line, "%s privileged load", name);
  report(line);
  store(address);
  snprintf(line, sizeof line, "%s privileged store", name);
  report(line);
  unprivileged(user_load);
  snprintf(line, sizeof line, "%s unprivileged load", name);
  report(line);
  unprivileged(user_store);
  snprintf(line, sizeof line, "%s unprivileged store", name);
  report(line);
}

static void mpu_test(void) {
  printf("MPU_TYPE %08lx\n", (unsigned long)MPU_TYPE);
  // What each register keeps, and the aliases of RBAR and RLAR. QEMU ignores a region number
  // too large, where an MCXN947 keeps its low bits, and keeps RLAR's bit 4, which it clears.
#ifdef REAL_HW
  MPU_RNR = 0xFF;
  printf("RNR %08lx\n", (unsigned long)MPU_RNR);
#endif
  MPU_RNR = 2;
  MPU_RBAR = 0xFFFFFFFF;
  MPU_RLAR = 0xFFFFFFEF;
#ifdef REAL_HW
  MPU_RLAR = 0xFFFFFFFF;
#endif
  printf("RBAR %08lx RLAR %08lx\n", (unsigned long)MPU_RBAR, (unsigned long)MPU_RLAR);
  MPU_RBAR_A(1) = 0x12345678;
  MPU_RLAR_A(2) = 0x87654321;
  MPU_RNR = 3;
  printf("region 3 RBAR %08lx", (unsigned long)MPU_RBAR);
  MPU_RNR = 4;
  printf(" region 4 RLAR %08lx\n", (unsigned long)MPU_RLAR);
  MPU_RNR = 2;
  printf("A1 %08lx A3 %08lx\n", (unsigned long)MPU_RBAR_A(1), (unsigned long)MPU_RLAR_A(3));
  MAIR0 = 0xFFFFFFFF;
  MAIR1 = 0x12345678;
  printf("MAIR0 %08lx MAIR1 %08lx\n", (unsigned long)MAIR0, (unsigned long)MAIR1);
  MPU_CTRL = 0xFFFFFFFF;
  printf("CTRL %08lx\n", (unsigned long)MPU_CTRL);
  MPU_CTRL = 0;
  for (unsigned i = 0; i < 8; ++i) {
    MPU_RNR = i;
    MPU_RBAR = 0;
    MPU_RLAR = 0;
  }

  // Attribute 0 is normal memory, 1 is Device-nGnRnE.
  MAIR0 = 0x000000FF;
  MAIR1 = 0;
  // The program: anything, from anywhere.
  const uint32_t code = (uint32_t)__vectors;
  if (code >> 28 == 1) {  // mps2-an505: code at 0x10000000, data at 0x38000000.
    region(0, 0x10000000, 0x10400000, 1, 0, 0);
    region(1, 0x38000000, 0x38200000, 1, 0, 0);
  } else {  // MCXN947: both from 0x30008000.
    region(0, 0x30008000, 0x30040000, 1, 0, 0);
  }
  region(2, AREA + 0x000, AREA + 0x100, 0, 0, 0);  // Privileged only.
  region(3, AREA + 0x100, AREA + 0x200, 1, 0, 0);  // Anyone.
  region(4, AREA + 0x200, AREA + 0x300, 2, 0, 0);  // Read only, privileged.
  region(5, AREA + 0x300, AREA + 0x400, 3, 1, 0);  // Read only, anyone; execute never.
  region(6, AREA + 0x400, AREA + 0x500, 1, 0, 1);  // Device, which may be executable.
  region(7, AREA + 0x480, AREA + 0x580, 1, 0, 0);  // Overlaps the one before.
  // Code that returns at once, in each.
  for (uint32_t at = AREA; at <= AREA + 0x600; at += 0x80) *(volatile uint16_t*)at = 0x4770;
  __asm volatile("dsb\n isb" ::: "memory");
  MPU_CTRL = 1;  // Without PRIVDEFENA.
  __asm volatile("dsb\n isb" ::: "memory");
  accesses("privileged only", AREA + 0x10);
  accesses("anyone", AREA + 0x110);
  accesses("read only privileged", AREA + 0x210);
  accesses("read only", AREA + 0x310);
  accesses("device", AREA + 0x410);
  accesses("overlap", AREA + 0x490);
  accesses("no region", AREA + 0x610);
  call(AREA + 0x100);
  report("execute anyone");
  call(AREA + 0x300);
  report("execute never");
  call(AREA + 0x400);
  report("execute device");
  call(AREA + 0x480);
  report("execute overlap");
  MPU_CTRL = 5;  // PRIVDEFENA: privileged code may use the default map.
  __asm volatile("dsb\n isb" ::: "memory");
  accesses("default map", AREA + 0x610);
  call(AREA + 0x600);
  report("execute default map");
  // Regions apply to HardFault handlers only with HFNMIENA: a load from a privileged-only
  // region with FAULTMASK set.
  target = AREA + 0x10;
  MPU_RNR = 2;
  MPU_RBAR = (AREA + 0x000) | 2 << 1;  // Read only.
  __asm volatile("cpsid f");
  store(AREA + 0x10);
  __asm volatile("cpsie f");
  report("store with FAULTMASK");
  MPU_CTRL = 0;
  __asm volatile("dsb\n isb" ::: "memory");
}

// --- Stack limits ---

static uint32_t pstack[128] __attribute__((aligned(8)));
static volatile uint32_t flags_after;

// Runs one instruction with PSP at `psp`, and returns PSP afterwards.
#define CASE(name, insn)                                                          \
  extern char name##_resume[];                                                  \
  __attribute__((naked)) static uint32_t name(uint32_t psp, uint32_t r2) {     \
    __asm volatile("push {r4-r11, lr}\n msr psp, r0\n mov r2, r1\n"             \
                   "movs r3, #0\n msr apsr_nzcvq, r3\n"                         \
                   "mrs r3, control\n bic r3, r3, #4\n orr r3, r3, #2\n"        \
                   "msr control, r3\n isb\n" insn                                \
                   "\n .global " #name "_resume\n" #name "_resume:\n"            \
                   "mrs r0, apsr\n ldr r1, =flags_after\n str r0, [r1]\n"       \
                   "mrs r3, control\n bic r3, r3, #2\n msr control, r3\n isb\n" \
                   "mrs r0, psp\n pop {r4-r11, pc}\n .ltorg\n");                \
  }
CASE(push16, "push {r0-r7, lr}")
CASE(push32, "push {r0-r8}")
CASE(sub16, "sub sp, #40")
CASE(sub32, "sub.w sp, sp, #40")
CASE(subs32, "subs.w sp, sp, #40")
CASE(str_writeback, "str r0, [sp, #-36]!")
CASE(strd_writeback, "strd r0, r1, [sp, #-40]!")
CASE(msr_psp, "msr psp, r2")
CASE(mov_sp, "mov sp, r2")
CASE(vpush, "vpush {s0-s15}")
CASE(ldr_post, "ldr r3, [sp], #-36")
CASE(stmdb, "stmdb sp!, {r0-r9}")
CASE(push_fits, "push {r0-r7}")
CASE(push_faultmask, "cpsid f\n push {r0-r7, lr}\n cpsie f")
CASE(svc_entry, "svc 0")

static void limit_case(const char* name, uint32_t (*fn)(uint32_t, uint32_t), char* resume_at,
                       uint32_t room) {
  for (unsigned i = 0; i < 128; ++i) pstack[i] = 0xAAAAAAAA;
  const uint32_t limit = (uint32_t)&pstack[64];
  __asm volatile("msr psplim, %0" ::"r"(limit));
  resume = (uint32_t)resume_at;
  const uint32_t after = fn(limit + room, limit - 64);
  __asm volatile("msr psplim, %0" ::"r"(0));
  printf("%-16s psp %+4ld apsr %08lx written", name, (long)(after - limit),
         (unsigned long)flags_after);
  for (unsigned i = 0; i < 128; ++i) {
    if (pstack[i] != 0xAAAAAAAA) printf(" %+d", (int)(i - 64) * 4);
  }
  printf(" |");
  report("");
}

static void limit_test(void) {
  uint32_t value;
  __asm volatile("msr psplim, %1\n mrs %0, psplim" : "=r"(value) : "r"(0x30001237u));
  printf("PSPLIM 30001237 reads %08lx\n", (unsigned long)value);
  __asm volatile("msr psplim, %0" ::"r"(0));
  // The frame of the fault fits, but what the instruction would push does not.
  limit_case("push16", push16, push16_resume, 32);
  limit_case("push32", push32, push32_resume, 32);
  limit_case("sub16", sub16, sub16_resume, 32);
  limit_case("sub32", sub32, sub32_resume, 32);
#ifdef REAL_HW
  // QEMU sets the flags, though the instruction does not complete.
  limit_case("subs32", subs32, subs32_resume, 32);
#else
  (void)subs32;
#endif
  limit_case("str writeback", str_writeback, str_writeback_resume, 32);
  limit_case("strd writeback", strd_writeback, strd_writeback_resume, 32);
  limit_case("msr psp", msr_psp, msr_psp_resume, 32);
  limit_case("mov sp", mov_sp, mov_sp_resume, 32);
  limit_case("ldr post", ldr_post, ldr_post_resume, 32);
  limit_case("stmdb", stmdb, stmdb_resume, 32);
  limit_case("push fits", push_fits, push_fits_resume, 32);
#ifdef REAL_HW
  // QEMU locks up, ignoring STKOFHFNMIGN.
  CCR |= 1u << 10;  // STKOFHFNMIGN
  limit_case("push faultmask", push_faultmask, push_faultmask_resume, 32);
  CCR &= ~(1u << 10);
  // VPUSH sets FPCA first, so its fault's frame has room for floating-point state, and no
  // longer fits. QEMU stacks nothing then; an MCXN947 stacks the words above the limit.
  limit_case("vpush", vpush, vpush_resume, 32);
  // The frame of an SVC does not fit.
  limit_case("svc entry", svc_entry, svc_entry_resume, 16);
#else
  (void)push_faultmask;
  (void)vpush;
  (void)svc_entry;
#endif
}

int main(void) {
  memcpy(table, __vectors, sizeof table);
  for (unsigned i = 3; i <= 6; ++i) table[i] = (uint32_t)handler_entry;
  table[11] = (uint32_t)handler_entry;
  REG(0xE000ED08) = (uint32_t)table;
  SHCSR |= 7u << 16;  // MemManage, BusFault and UsageFault have handlers.
  __asm volatile("dsb\n isb" ::: "memory");
  mpu_test();
  limit_test();
  SHCSR &= ~(7u << 16);
  return 0;
}
