// SPDX-License-Identifier: Apache-2.0
//
// Checks the FPU's system side on a Cortex-M4F: its ID registers, FPDSCR's defaults for a
// new floating-point context, exception frames with floating-point state saved at once or
// late (lazy stacking), what FPCCR and FPCAR record, EXC_RETURN, CPACR and a fault while
// saving late. Built with the FPU, for the generic board. Prints the line of the first
// failure and exits with 1, or exits with 0.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define REG(address) (*(volatile uint32_t*)(address))
#define VTOR REG(0xE000ED08)
#define SHCSR REG(0xE000ED24)
#define CFSR REG(0xE000ED28)
#define HFSR REG(0xE000ED2C)
#define CPACR REG(0xE000ED88)
#define FPCCR REG(0xE000EF34)
#define FPCAR REG(0xE000EF38)
#define FPDSCR REG(0xE000EF3C)
#define MVFR0 REG(0xE000EF40)
#define MVFR1 REG(0xE000EF44)

#define LSPACT (1u << 0)
#define USER (1u << 1)
#define THREAD (1u << 3)
#define HFRDY (1u << 4)
#define MMRDY (1u << 5)
#define BFRDY (1u << 6)
#define LSPEN (1u << 30)
#define ASPEN (1u << 31)

#define CHECK(condition)                       \
  do {                                         \
    if (!(condition)) {                        \
      printf("failed at line %d\n", __LINE__); \
      exit(1);                                 \
    }                                          \
  } while (0)

#define BARRIER() __asm volatile("dsb; isb" ::: "memory")
#define NAKED __attribute__((naked, noinline))

__attribute__((aligned(512))) static void (*vectors[128])(void);

static uint32_t control(void) {
  uint32_t value;
  __asm volatile("mrs %0, control" : "=r"(value));
  return value;
}
static void set_control(uint32_t value) {
  __asm volatile("msr control, %0; isb" : : "r"(value) : "memory");
}

// What the SVC handler saw.
static volatile uint32_t entry_fpccr, entry_fpcar, entry_return, entry_frame, after_fpccr;
static volatile uint32_t frame_copy[26];
static volatile uint32_t lazy_target;  // Moves FPCAR before saving late, when not zero.

__attribute__((used)) static void svc_main(uint32_t* frame, uint32_t exc_return) {
  entry_fpccr = FPCCR;
  entry_fpcar = FPCAR;
  entry_return = exc_return;
  entry_frame = (uint32_t)frame;
  if (lazy_target != 0) FPCAR = lazy_target;
  // The first floating-point instruction here saves the thread's state, if that was left
  // till later. Then S0 and FPSCR change, to be put back by the return.
  __asm volatile(
      "mov r0, #0x3F800000\n vmov s0, r0\n"
      "mov r0, #0x00C00000\n vmsr fpscr, r0" ::
          : "r0", "s0", "memory");
  after_fpccr = FPCCR;
  const uint32_t words = (exc_return & 0x10) != 0 ? 8 : 26;  // A basic frame or not.
  for (uint32_t i = 0; i < 26; ++i) frame_copy[i] = i < words ? frame[i] : 0;
}
NAKED static void svc_entry(void) {
  __asm volatile("mrs r0, msp\n mov r1, lr\n push {r4, lr}\n bl svc_main\n pop {r4, pc}");
}

// Loads S0-S15 and FPSCR from in, calls SVC, and stores them back into out.
NAKED static void call_svc(const uint32_t* in, uint32_t* out) {
  __asm volatile(
      "vldmia r0, {s0-s15}\n ldr r2, [r0, #64]\n vmsr fpscr, r2\n"
      "svc #0\n"
      "vstmia r1, {s0-s15}\n vmrs r2, fpscr\n str r2, [r1, #64]\n bx lr");
}

static volatile uint32_t fault_count, fault_cfsr, fault_hfsr;
static uint32_t rescue[18] __attribute__((aligned(8)));  // Where the fault handler moves FPCAR.
static void fault(void) {
  ++fault_count;
  fault_cfsr = CFSR;
  fault_hfsr = HFSR;
  CFSR = fault_cfsr;
  HFSR = fault_hfsr;
  if ((fault_cfsr & 1u << 13) != 0) FPCAR = (uint32_t)rescue;
}

static uint32_t in[17], out[17];
static void prepare(void) {
  for (uint32_t i = 0; i < 16; ++i) in[i] = 0x40000000 + i * 0x10101;
  in[16] = 0xF000009F;  // NZCV and every cumulative flag, round to nearest.
  for (uint32_t i = 0; i < 17; ++i) out[i] = 0;
  lazy_target = 0;
  fault_count = 0;
}
static int same_state(void) {
  for (uint32_t i = 0; i < 17; ++i)
    if (out[i] != in[i]) return 0;
  return 1;
}
static int frame_holds_state(void) {
  for (uint32_t i = 0; i < 16; ++i)
    if (frame_copy[8 + i] != in[i]) return 0;
  return frame_copy[24] == in[16];
}

static void id_test(void) {
  CHECK(MVFR0 == 0x10110021);
  CHECK(MVFR1 == 0x11000011);
  CHECK(CPACR == 0x00F00000);  // As the startup code leaves it.
  CHECK((FPCCR & (ASPEN | LSPEN)) == (ASPEN | LSPEN));
  CHECK(FPDSCR == 0);
  // Only the mode bits of FPDSCR, and the address bits of FPCAR, are kept.
  FPDSCR = 0xFFFFFFFF;
  CHECK(FPDSCR == 0x07C00000);
  FPDSCR = 0;
  const uint32_t fpcar = FPCAR;
  FPCAR = 0x2000123F;
  CHECK(FPCAR == 0x20001238);
  FPCAR = fpcar;
}

// A floating-point instruction with CONTROL.FPCA clear starts a new context: FPSCR is
// FPDSCR's, and FPCA is set.
static void default_test(void) {
  FPDSCR = 1u << 25 | 3u << 22;  // DN, round towards zero
  uint32_t fpscr, after;
  __asm volatile(
      "vmsr fpscr, %2\n"
      "msr control, %3\n isb\n"
      "vmrs %0, fpscr\n"
      "mrs %1, control"
      : "=&r"(fpscr), "=&r"(after)
      : "r"(0x0000001F), "r"(0)
      : "memory");
  CHECK(fpscr == (1u << 25 | 3u << 22));
  CHECK(after == 4);
  // With FPCA set, nothing changes.
  __asm volatile("vmsr fpscr, %1\n vmrs %0, fpscr" : "=r"(fpscr) : "r"(0x0000001F));
  CHECK(fpscr == 0x1F);
  FPDSCR = 0;
  __asm volatile("vmsr fpscr, %0" : : "r"(0));
}

static void lazy_test(void) {
  prepare();
  call_svc(in, out);
  CHECK(same_state());
  CHECK(entry_return == 0xFFFFFFE9);
  CHECK(entry_fpccr == (ASPEN | LSPEN | THREAD | HFRDY | LSPACT));
  CHECK(entry_fpcar == entry_frame + 0x20);
  CHECK(after_fpccr == (ASPEN | LSPEN | THREAD | HFRDY));
  CHECK(frame_holds_state());
  // The fields stay as the exception left them, but for LSPACT.
  CHECK(FPCCR == (ASPEN | LSPEN | THREAD | HFRDY));
  CHECK(fault_count == 0);
  // With MemManage and BusFault enabled, they too could take place.
  SHCSR = 3u << 16;
  call_svc(in, out);
  CHECK(entry_fpccr == (ASPEN | LSPEN | THREAD | HFRDY | MMRDY | BFRDY | LSPACT));
  SHCSR = 0;
}

// Without LSPEN, the state is saved as the exception starts.
static void immediate_test(void) {
  prepare();
  FPCCR = ASPEN;
  call_svc(in, out);
  CHECK(same_state());
  CHECK(entry_return == 0xFFFFFFE9);
  CHECK((entry_fpccr & LSPACT) == 0);
  CHECK(frame_holds_state());
  FPCCR = ASPEN | LSPEN;
}

// Without ASPEN, FPCA is not set, so frames are basic.
static void no_aspen_test(void) {
  prepare();
  FPCCR = LSPEN;
  set_control(0);
  __asm volatile("vmov s1, %0" : : "r"(0) : "s1");
  CHECK(control() == 0);
  __asm volatile("svc #0" ::: "memory");
  CHECK(entry_return == 0xFFFFFFF9);
  CHECK((entry_fpccr & LSPACT) == 0);
  // Set by hand, FPCA gives a floating-point frame again. A real Cortex-M4 saves the state at
  // once, as LSPEN alone does not put it off; QEMU puts it off. Either way, the frame holds
  // it once the handler has used the FPU.
  set_control(4);
  call_svc(in, out);
  CHECK(entry_return == 0xFFFFFFE9);
  CHECK(frame_holds_state());
  CHECK(same_state());
  FPCCR = ASPEN | LSPEN;
}

// A fault while saving late is a BusFault, escalated here to HardFault. LSPACT stays set, so
// the instruction that started the save starts it again. The fault handler here moves FPCAR
// somewhere that works.
static void lazy_fault_test(void) {
  prepare();
  for (uint32_t i = 0; i < 16; ++i) in[i] ^= 0x00FF0000;  // Unlike what earlier frames held.
  lazy_target = 0x60000000;                               // Nothing is there.
  call_svc(in, out);
  CHECK(fault_count == 1);
  CHECK(fault_cfsr == 1u << 13);  // LSPERR
  CHECK(fault_hfsr == 1u << 30);  // FORCED
  CHECK((after_fpccr & LSPACT) == 0);
  for (uint32_t i = 0; i < 17; ++i) CHECK(rescue[i] == in[i]);
  // The return restores what the frame holds, which is not what was saved.
  CHECK(!frame_holds_state());
  CHECK(!same_state());
}

// CPACR 1 allows privileged code only; 0 allows nothing.
static void cpacr_test(void) {
  CPACR = 0x00500000;
  BARRIER();
  CHECK(CPACR == 0x00500000);
  uint32_t value;
  __asm volatile("vmov s2, %1\n vmov %0, s2" : "=r"(value) : "r"(0x12345678) : "s2");
  CHECK(value == 0x12345678);
  // Only CP10 and CP11 are kept.
  CPACR = 0xFFFFFFFF;
  BARRIER();
  CHECK(CPACR == 0x00F00000);
}

int main(void) {
  for (uint32_t i = 3; i < 7; ++i) vectors[i] = fault;
  vectors[0] = (void (*)(void))0x20400000;
  vectors[11] = svc_entry;
  VTOR = (uint32_t)vectors;
  BARRIER();
  id_test();
  default_test();
  lazy_test();
  immediate_test();
  no_aspen_test();
  lazy_fault_test();
  cpacr_test();
  return 0;
}
