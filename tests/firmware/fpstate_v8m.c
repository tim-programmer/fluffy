// SPDX-License-Identifier: Apache-2.0
//
// The Armv8-M floating-point state around the Security extension, on a Cortex-M33: FPCCR.TS
// (S16 to S31 are saved too, and cleared, when a Non-secure exception interrupts Secure code),
// CLRONRET (the registers are cleared when an exception returns with the state never saved),
// VLSTM and VLLDM saving late or at once, and LDC and STC for a coprocessor that is present and
// enabled. Like security_v8m.c it prints what it sees, so that the MCXN947's output
// (hw/mcxn947) can be kept and Fluffy's board for it must print the same. It uses the same
// layout, mcxn947_security.ld.

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define REG(address) (*(volatile uint32_t*)(address))
#define NS(address) ((address) + 0x20000)  // The Non-secure view of a system register.
#define VTOR 0xE000ED08
#define SHCSR 0xE000ED24
#define CFSR 0xE000ED28
#define HFSR 0xE000ED2C
#define CPACR 0xE000ED88
#define NSACR 0xE000ED8C
#define SAU_CTRL 0xE000EDD0
#define SAU_RNR 0xE000EDD8
#define SAU_RBAR 0xE000EDDC
#define SAU_RLAR 0xE000EDE0
#define SFSR 0xE000EDE4
#define FPCCR 0xE000EF34
#define FPCAR 0xE000EF38
#define ISER(n) (0xE000E100 + 4 * (n))
#define ITNS(n) (0xE000E380 + 4 * (n))
#define IPR(n) (0xE000E400 + (n))

#define NS_IRQ 40      // An interrupt that targets Non-secure state.
#define SECURE_IRQ 41  // And one that stays Secure.
#define NS_STACK 0x20060000u
#define ASPEN (1u << 31)
#define LSPEN (1u << 30)
#define LSPENS (1u << 29)
#define CLRONRET (1u << 28)
#define CLRONRETS (1u << 27)
#define TS (1u << 26)

#define NS_TEXT __attribute__((section(".ns_text"), noinline))
#define NS_DATA __attribute__((section(".ns_data")))

extern uint32_t __vectors[];
static uint32_t table[16 + 64] __attribute__((aligned(512)));

// ---------------------------------------------------------------------------------------------
// Non-secure side.

NS_DATA uint32_t ns_vectors[16 + 64] __attribute__((aligned(512))) = {NS_STACK};
NS_DATA volatile uint32_t ns_seen[8] = {1};
NS_DATA volatile uint32_t ns_touch = 1;  // 1: the handler reads S0, S16 and S31. 2: it also
                                          // writes S0 and S16 first.

// Notes its EXC_RETURN and, if asked, S0, S16, S31 and FPCCR as it sees them.
NS_TEXT __attribute__((naked)) void ns_irq_handler(void) {
  __asm volatile(
      "ldr r1, =ns_seen\n"
      "str lr, [r1, #0]\n"
      "ldr r2, =ns_touch\n ldr r2, [r2]\n cbz r2, 1f\n"
      "cmp r2, #2\n bne 2f\n"
      "ldr r0, =0x33333333\n vmov s0, r0\n ldr r0, =0x44444444\n vmov s16, r0\n"
      "2:\n"
      "vmov r0, s0\n str r0, [r1, #4]\n"
      "vmov r0, s16\n str r0, [r1, #8]\n"
      "vmov r0, s31\n str r0, [r1, #12]\n"
      "1: ldr r2, =0xE000EF34\n ldr r0, [r2]\n str r0, [r1, #16]\n"
      "bx lr\n"
      ".ltorg\n");
}
// Called from Secure code between VLSTM and VLLDM: reads S0 and S16, and so uses the FPU.
NS_TEXT __attribute__((naked)) uint32_t ns_fp(uint32_t x) {
  __asm volatile(
      "ldr r1, =ns_seen\n"
      "vmov r0, s0\n str r0, [r1, #4]\n"
      "vmov r0, s16\n str r0, [r1, #8]\n"
      "ldr r2, =0xE000EF34\n ldr r0, [r2]\n str r0, [r1, #16]\n"
      "movs r0, #0\n"
      "bx lr\n"
      ".ltorg\n");
}
NS_TEXT __attribute__((naked)) uint32_t ns_nothing(uint32_t x) { __asm volatile("bx lr\n"); }

// ---------------------------------------------------------------------------------------------
// Secure side.

// A fault in Secure code is noted, and the probe that was running returns 0xBAD from where it
// saved the stack pointer. One in Non-secure code is not expected, and ends the program.
static volatile uint32_t fault_seen[6];
static volatile unsigned faults;
volatile uint32_t saved_sp;
__attribute__((naked)) void recover(void) {
  __asm volatile(
      "ldr r0, =saved_sp\n ldr sp, [r0]\n"
      "mrs r0, control\n bic r0, r0, #12\n msr control, r0\n isb\n"
      "ldr r0, =0xBAD\n pop {r4-r11, pc}\n"
      ".ltorg\n");
}
void fault_c(uint32_t exc_return, uint32_t ipsr, uint32_t* msp) {
  uint32_t* frame = msp;
  if ((exc_return & 0x20) == 0) {
    frame += 10;  // Past the additional state context.
  }
  fault_seen[0] = ipsr;
  fault_seen[1] = exc_return;
  fault_seen[2] = REG(SFSR);
  fault_seen[3] = REG(CFSR);
  fault_seen[4] = REG(HFSR);
  fault_seen[5] = REG(FPCCR);
  REG(SFSR) = REG(SFSR);
  REG(CFSR) = REG(CFSR);
  REG(HFSR) = REG(HFSR);
  if (++faults > 4 || (exc_return & 0x40) == 0) {
    printf("too many faults: exc %lu ret %08lx sfsr %08lx cfsr %08lx pc %08lx\n",
           (unsigned long)ipsr, (unsigned long)exc_return, (unsigned long)fault_seen[2],
           (unsigned long)fault_seen[3], (unsigned long)frame[6]);
    __asm volatile("mov r0, #0x18\n ldr r1, =0x20026\n bkpt 0xab");
  }
  frame[6] = (uint32_t)recover & ~1u;
  frame[7] = 1u << 24;
  REG(FPCCR) &= ~1u;  // Nothing more to save late.
}
__attribute__((naked)) void fault_entry(void) {
  __asm volatile(
      "mov r0, lr\n mrs r1, ipsr\n mrs r2, msp\n"
      "push {r0, lr}\n bl fault_c\n pop {r0, pc}\n");
}

// The Secure interrupt's handler notes its EXC_RETURN and FPCCR, and with secure_touch reads
// S0, which saves the interrupted state if that was left to do late.
volatile uint32_t secure_seen[5];  // EXC_RETURN, FPCCR, S0, FPCCR again, S16
volatile uint32_t secure_touch;  // 1: read S0. 2: write S0 and S16.
__attribute__((naked)) void secure_irq_entry(void) {
  __asm volatile(
      "ldr r12, =secure_seen\n"
      "str lr, [r12]\n"
      "ldr r1, =0xE000EF34\n ldr r0, [r1]\n str r0, [r12, #4]\n"
      "ldr r2, =secure_touch\n ldr r2, [r2]\n cbz r2, 1f\n"
      "cmp r2, #2\n bne 2f\n"
      "ldr r0, =0x11111111\n vmov s0, r0\n ldr r0, =0x22222222\n vmov s16, r0\n"
      "2: vmov r0, s0\n str r0, [r12, #8]\n"
      "ldr r0, [r1]\n str r0, [r12, #12]\n"
      "vmov r0, s16\n str r0, [r12, #16]\n"
      "1: bx lr\n"
      ".ltorg\n");
}

// Pends interrupts (a word for ISPR1) from Secure Thread mode with a Secure floating-point
// context: S0 1.5, S16 2.5, S31 8.0, and FPSCR with N, Z and IXC set. Keeps the 56 words below
// the stack pointer, where the frames go, and the registers afterwards.
volatile uint32_t after[6];  // S0, S16, S31, FPSCR, FPCCR; or S0, S16, S15, CONTROL, FPCCR, FPSCR
volatile uint32_t frame_words[56];
__attribute__((naked, noinline)) uint32_t interrupted(uint32_t pending) {
  __asm volatile(
      "push {r4-r11, lr}\n"
      "ldr r1, =saved_sp\n str sp, [r1]\n"
      "mov r11, r0\n"
      "mov r1, sp\n sub r1, r1, #0xE0\n ldr r0, =0x5A5A5A5A\n mov r2, sp\n"
      "1: str r0, [r1], #4\n cmp r1, r2\n bne 1b\n"
      "ldr r0, =0x3FC00000\n vmov s0, r0\n"
      "ldr r0, =0x40200000\n vmov s16, r0\n"
      "ldr r0, =0x41000000\n vmov s31, r0\n"
      "ldr r0, =0xC0000010\n vmsr fpscr, r0\n"
      "ldr r0, =0xE000E204\n"  // ISPR1
      "str r11, [r0]\n"
      "dsb\n isb\n nop\n nop\n nop\n nop\n"
      "ldr r2, =after\n"
      "vmov r0, s0\n str r0, [r2]\n"
      "vmov r0, s16\n str r0, [r2, #4]\n"
      "vmov r0, s31\n str r0, [r2, #8]\n"
      "vmrs r0, fpscr\n str r0, [r2, #12]\n"
      "ldr r1, =0xE000EF34\n ldr r0, [r1]\n str r0, [r2, #16]\n"
      "mov r1, sp\n sub r1, r1, #0xE0\n ldr r2, =frame_words\n"
      "ldm r1!, {r3-r10}\n stm r2!, {r3-r10}\n"
      "ldm r1!, {r3-r10}\n stm r2!, {r3-r10}\n"
      "ldm r1!, {r3-r10}\n stm r2!, {r3-r10}\n"
      "ldm r1!, {r3-r10}\n stm r2!, {r3-r10}\n"
      "ldm r1!, {r3-r10}\n stm r2!, {r3-r10}\n"
      "ldm r1!, {r3-r10}\n stm r2!, {r3-r10}\n"
      "ldm r1!, {r3-r10}\n stm r2!, {r3-r10}\n"
      "movs r0, #0\n"
      "pop {r4-r11, pc}\n"
      ".ltorg\n");
}

// Pends interrupts as interrupted() does, but with no floating-point context: CONTROL.FPCA and
// SFPA are clear, though S0 holds 1.5 and S16 2.5. Then reads S0 and S16.
__attribute__((naked, noinline)) uint32_t interrupted_without_fp(uint32_t pending) {
  __asm volatile(
      "push {r4-r11, lr}\n"
      "ldr r1, =saved_sp\n str sp, [r1]\n"
      "ldr r1, =0x3FC00000\n vmov s0, r1\n vmov s15, r1\n"
      "ldr r1, =0x40200000\n vmov s16, r1\n"
      "ldr r1, =0xC0000010\n vmsr fpscr, r1\n"
      "mrs r1, control\n bic r1, r1, #12\n msr control, r1\n isb\n"
      "ldr r1, =0xE000E204\n"
      "str r0, [r1]\n"
      "dsb\n isb\n nop\n nop\n nop\n nop\n"
      "ldr r2, =after\n"
      "mrs r0, control\n str r0, [r2, #12]\n"
      "vmov r0, s0\n str r0, [r2]\n"
      "vmov r0, s16\n str r0, [r2, #4]\n"
      "vmov r0, s15\n str r0, [r2, #8]\n"
      "ldr r1, =0xE000EF34\n ldr r0, [r1]\n str r0, [r2, #16]\n"
      "vmrs r0, fpscr\n str r0, [r2, #20]\n"
      "movs r0, #0\n"
      "pop {r4-r11, pc}\n"
      ".ltorg\n");
}

// VLSTM, then something, then VLLDM, with a Secure floating-point context as interrupted()
// makes. `what` is 0 for nothing, 1 for a Secure VMOV from S0, 2 for a call to Non-secure
// ns_fp, 3 for a call to Non-secure code that does not use the FPU. Keeps the area VLSTM
// saved to, just after VLSTM and before VLLDM, and FPCCR and CONTROL at both points.
volatile uint32_t area[34] __attribute__((aligned(8)));
volatile uint32_t area_early[34];
// FPCCR and CONTROL after VLSTM; S0 read; FPCCR and CONTROL later; CONTROL after VLLDM.
volatile uint32_t vlstm_seen[6];
__attribute__((naked, noinline)) uint32_t vlstm_probe(uint32_t what) {
  __asm volatile(
      "push {r4-r11, lr}\n"
      "ldr r1, =saved_sp\n str sp, [r1]\n"
      "mov r11, r0\n"
      "ldr r1, =area\n ldr r0, =0xA5A5A5A5\n add r2, r1, #136\n"
      "1: str r0, [r1], #4\n cmp r1, r2\n bne 1b\n"
      "ldr r0, =0x3FC00000\n vmov s0, r0\n"
      "ldr r0, =0x40200000\n vmov s16, r0\n"
      "ldr r0, =0x41000000\n vmov s31, r0\n"
      "ldr r0, =0xC0000010\n vmsr fpscr, r0\n"
      "ldr r4, =area\n ldr r5, =vlstm_seen\n ldr r6, =0xE000EF34\n"
      "vlstm r4\n"
      "ldr r0, [r6]\n str r0, [r5]\n"
      "mrs r0, control\n str r0, [r5, #4]\n"
      "ldr r1, =area_early\n mov r2, r4\n"
      "ldm r2!, {r3, r7-r10}\n stm r1!, {r3, r7-r10}\n"
      "ldm r2!, {r3, r7-r10}\n stm r1!, {r3, r7-r10}\n"
      "ldm r2!, {r3, r7-r10}\n stm r1!, {r3, r7-r10}\n"
      "ldm r2!, {r3, r7-r10}\n stm r1!, {r3, r7-r10}\n"
      "ldm r2!, {r3, r7-r10}\n stm r1!, {r3, r7-r10}\n"
      "ldm r2!, {r3, r7-r10}\n stm r1!, {r3, r7-r10}\n"
      "ldm r2!, {r3, r7-r10}\n stm r1!, {r3, r7-r10}\n"
      "cmp r11, #1\n bne 2f\n"
      "vmov r0, s0\n str r0, [r5, #8]\n b 4f\n"
      "2: cmp r11, #2\n bne 3f\n"
      "ldr r2, =ns_fp\n bic r2, r2, #1\n movs r0, #0\n movs r1, #0\n movs r3, #0\n"
      "mov r12, r3\n blxns r2\n b 4f\n"
      "3: cmp r11, #3\n bne 4f\n"
      "ldr r2, =ns_nothing\n bic r2, r2, #1\n movs r0, #0\n movs r1, #0\n movs r3, #0\n"
      "mov r12, r3\n blxns r2\n"
      "4: ldr r0, [r6]\n str r0, [r5, #12]\n"
      "mrs r0, control\n str r0, [r5, #16]\n"
      "vlldm r4\n"
      "mrs r0, control\n str r0, [r5, #20]\n"
      "ldr r2, =after\n"
      "vmov r0, s0\n str r0, [r2]\n"
      "vmov r0, s16\n str r0, [r2, #4]\n"
      "vmov r0, s31\n str r0, [r2, #8]\n"
      "vmrs r0, fpscr\n str r0, [r2, #12]\n"
      "ldr r0, [r6]\n str r0, [r2, #16]\n"
      "movs r0, #0\n"
      "pop {r4-r11, pc}\n"
      ".ltorg\n");
}

// LDC and STC for coprocessor 0, present (PowerQuad) and enabled by CPACR.
volatile uint32_t cp_word[4];
__attribute__((naked, noinline)) uint32_t ldc_probe(uint32_t store) {
  __asm volatile(
      "push {r4-r11, lr}\n"
      "ldr r1, =saved_sp\n str sp, [r1]\n"
      "ldr r1, =cp_word\n"
      "cbnz r0, 1f\n"
      "ldc p0, c1, [r1]\n b 2f\n"
      "1: stc p0, c1, [r1]\n"
      "2: movs r0, #0\n"
      "pop {r4-r11, pc}\n"
      ".ltorg\n");
}

static void show_fault(void) {
  if (faults != 0) {
    printf("  fault: exc %lu ret %08lx sfsr %08lx cfsr %08lx hfsr %08lx fpccr %08lx\n",
           (unsigned long)fault_seen[0], (unsigned long)fault_seen[1],
           (unsigned long)fault_seen[2], (unsigned long)fault_seen[3],
           (unsigned long)fault_seen[4], (unsigned long)fault_seen[5]);
  }
  faults = 0;
  memset((void*)fault_seen, 0, sizeof fault_seen);
}

static void show_words(const char* what, const volatile uint32_t* words, unsigned count) {
  printf("%s:", what);
  for (unsigned i = 0; i < count; ++i) printf(" %08lx", (unsigned long)words[i]);
  printf("\n");
}

// Return addresses in interrupted() depend on timing, so show as 0; FPCAR and the stack
// pointer depend on where the stack is, so show relative to it.
static void show_interrupted(const char* what, uint32_t result) {
  printf("%s: %08lx s0 %08lx s16 %08lx s31 %08lx fpscr %08lx fpccr %08lx\n", what,
         (unsigned long)result, (unsigned long)after[0], (unsigned long)after[1],
         (unsigned long)after[2], (unsigned long)after[3], (unsigned long)after[4]);
  for (unsigned i = 0; i < 56; ++i) {
    if (frame_words[i] - (uint32_t)interrupted < 0x100) frame_words[i] = 0;
  }
  show_words("  stack", frame_words, 56);
  show_fault();
}

static void set_fpccr(uint32_t bits) {
  REG(FPCCR) = ASPEN | bits;
  __asm volatile("dsb\n isb");
}

int main(void) {
  memcpy(table, __vectors, 16 * 4);
  for (unsigned i = 3; i <= 7; ++i) table[i] = (uint32_t)fault_entry;
  table[16 + SECURE_IRQ] = (uint32_t)secure_irq_entry;
  REG(VTOR) = (uint32_t)table;
  REG(SHCSR) |= 0xF << 16;  // MemManage, BusFault, UsageFault and SecureFault.

  REG(SAU_RNR) = 0;
  REG(SAU_RBAR) = 0x20048000;
  REG(SAU_RLAR) = (0x2005FFFF & ~0x1Fu) | 1;
  REG(SAU_CTRL) = 1;
  REG(NSACR) = 0xC00;
  REG(NS(CPACR)) = 0xF << 20;
  REG(NS(VTOR)) = (uint32_t)ns_vectors;
  for (unsigned i = 2; i < 16 + 64; ++i) ns_vectors[i] = (uint32_t)fault_entry;
  ns_vectors[16 + NS_IRQ] = (uint32_t)ns_irq_handler;
  __asm volatile("msr msp_ns, %0" ::"r"(NS_STACK));
  REG(ITNS(1)) = 1u << (NS_IRQ - 32);
  *(volatile uint8_t*)IPR(NS_IRQ) = 0x40;
  *(volatile uint8_t*)IPR(SECURE_IRQ) = 0x40;
  REG(ISER(1)) = 3u << (NS_IRQ - 32);
  __asm volatile("dsb\n isb");
  printf("fpccr at reset %08lx\n", (unsigned long)REG(FPCCR));

  // Which FPCCR bits each state can write.
  REG(FPCCR) = 0xFFFFFFFE;
  printf("fpccr all ones: %08lx ns view %08lx\n", (unsigned long)REG(FPCCR),
         (unsigned long)REG(NS(FPCCR)));
  REG(NS(FPCCR)) = 0;
  printf("ns alias wrote 0: %08lx ns view %08lx\n", (unsigned long)REG(FPCCR),
         (unsigned long)REG(NS(FPCCR)));
  set_fpccr(0);
  REG(NS(FPCCR)) = ASPEN | LSPEN;
  printf("ns alias wrote aspen and lspen: %08lx ns view %08lx\n", (unsigned long)REG(FPCCR),
         (unsigned long)REG(NS(FPCCR)));

  // A Non-secure interrupt from Secure code with a floating-point context: TS, LSPEN, and
  // whether the Non-secure handler uses the FPU.
  for (unsigned ts = 0; ts < 2; ++ts) {
    for (unsigned lspen = 0; lspen < 2; ++lspen) {
      for (unsigned touch = 0; touch < 2; ++touch) {
        set_fpccr((ts ? TS : 0) | (lspen ? LSPEN : 0));
        memset((void*)ns_seen, 0, sizeof ns_seen);
        ns_touch = touch;
        char what[40];
        snprintf(what, sizeof what, "ns irq ts %u lspen %u touch %u", ts, lspen, touch);
        show_interrupted(what, interrupted(1u << (NS_IRQ - 32)));
        show_words("  ns seen", ns_seen, 5);
      }
    }
  }

  // CLRONRET, with the state left to save late, from a Secure handler and a Non-secure one.
  for (unsigned clr = 0; clr < 2; ++clr) {
    for (unsigned touch = 0; touch < 2; ++touch) {
      char what[40];
      set_fpccr(LSPEN | (clr ? CLRONRET : 0));
      memset((void*)secure_seen, 0, sizeof secure_seen);
      secure_touch = touch;
      snprintf(what, sizeof what, "secure irq clronret %u touch %u", clr, touch);
      show_interrupted(what, interrupted(1u << (SECURE_IRQ - 32)));
      show_words("  secure seen", secure_seen, 5);
      set_fpccr(LSPEN | (clr ? CLRONRET : 0));
      memset((void*)ns_seen, 0, sizeof ns_seen);
      ns_touch = touch;
      snprintf(what, sizeof what, "ns irq clronret %u touch %u", clr, touch);
      show_interrupted(what, interrupted(1u << (NS_IRQ - 32)));
      show_words("  ns seen", ns_seen, 5);
    }
  }
  // CLRONRET when a handler leaves values in the registers for code with no floating-point
  // context.
  for (unsigned clr = 0; clr < 2; ++clr) {
    for (unsigned touch = 0; touch < 3; touch += 2) {
      set_fpccr(LSPEN | (clr ? CLRONRET : 0));
      memset((void*)secure_seen, 0, sizeof secure_seen);
      secure_touch = touch;
      uint32_t result = interrupted_without_fp(1u << (SECURE_IRQ - 32));
      printf("no fp, secure irq touch %u, clronret %u: %08lx s0 %08lx s15 %08lx s16 %08lx "
             "fpscr %08lx control %08lx fpccr %08lx\n",
             touch, clr, (unsigned long)result, (unsigned long)after[0],
             (unsigned long)after[2], (unsigned long)after[1], (unsigned long)after[5],
             (unsigned long)after[3], (unsigned long)after[4]);
      show_words("  secure seen", secure_seen, 5);
      show_fault();
      set_fpccr(LSPEN | (clr ? CLRONRET : 0));
      memset((void*)ns_seen, 0, sizeof ns_seen);
      ns_touch = touch;
      result = interrupted_without_fp(1u << (NS_IRQ - 32));
      printf("no fp, ns irq touch %u, clronret %u: %08lx s0 %08lx s15 %08lx s16 %08lx "
             "fpscr %08lx control %08lx fpccr %08lx\n",
             touch, clr, (unsigned long)result, (unsigned long)after[0],
             (unsigned long)after[2], (unsigned long)after[1], (unsigned long)after[5],
             (unsigned long)after[3], (unsigned long)after[4]);
      show_words("  ns seen", ns_seen, 5);
      show_fault();
    }
  }
  // And when the handler writes them over a context it saved.
  for (unsigned clr = 0; clr < 2; ++clr) {
    char what[48];
    set_fpccr(LSPEN | (clr ? CLRONRET : 0));
    memset((void*)secure_seen, 0, sizeof secure_seen);
    secure_touch = 2;
    snprintf(what, sizeof what, "secure irq writes, clronret %u", clr);
    show_interrupted(what, interrupted(1u << (SECURE_IRQ - 32)));
    show_words("  secure seen", secure_seen, 5);
    set_fpccr(LSPEN | (clr ? CLRONRET : 0));
    memset((void*)ns_seen, 0, sizeof ns_seen);
    ns_touch = 2;
    snprintf(what, sizeof what, "ns irq writes, clronret %u", clr);
    show_interrupted(what, interrupted(1u << (NS_IRQ - 32)));
    show_words("  ns seen", ns_seen, 5);
  }
  // TS with a Secure handler.
  for (unsigned lspen = 0; lspen < 2; ++lspen) {
    char what[48];
    set_fpccr(TS | (lspen ? LSPEN : 0));
    memset((void*)secure_seen, 0, sizeof secure_seen);
    secure_touch = 1;
    snprintf(what, sizeof what, "secure irq ts 1 lspen %u", lspen);
    show_interrupted(what, interrupted(1u << (SECURE_IRQ - 32)));
    show_words("  secure seen", secure_seen, 5);
  }
  // CLRONRETS: whether Non-secure code may then write CLRONRET.
  set_fpccr(CLRONRETS);
  REG(NS(FPCCR)) = REG(NS(FPCCR)) | CLRONRET;
  printf("clronrets, ns set clronret: %08lx\n", (unsigned long)REG(FPCCR));
  set_fpccr(0);
  REG(NS(FPCCR)) = REG(NS(FPCCR)) | CLRONRET;
  printf("ns set clronret: %08lx\n", (unsigned long)REG(FPCCR));

  // VLSTM and VLLDM.
  static const char* const actions[] = {"nothing", "secure vmov", "ns fp", "ns no fp"};
  for (unsigned lspen = 0; lspen < 2; ++lspen) {
    for (unsigned ts = 0; ts < 2; ++ts) {
      for (unsigned what = 0; what < 4; ++what) {
        set_fpccr((lspen ? LSPEN : 0) | (ts ? TS : 0));
        memset((void*)ns_seen, 0, sizeof ns_seen);
        memset((void*)vlstm_seen, 0, sizeof vlstm_seen);
        const uint32_t result = vlstm_probe(what);
        printf("vlstm lspen %u ts %u then %s: %08lx s0 %08lx s16 %08lx s31 %08lx fpscr %08lx "
               "fpccr %08lx\n",
               lspen, ts, actions[what], (unsigned long)result, (unsigned long)after[0],
               (unsigned long)after[1], (unsigned long)after[2], (unsigned long)after[3],
               (unsigned long)after[4]);
        show_words("  seen", vlstm_seen, 6);
        if (REG(FPCAR) - (uint32_t)area < 0x100) {
          printf("  fpcar area+%lx\n", (unsigned long)(REG(FPCAR) - (uint32_t)area));
        }
        show_words("  area at once", area_early, 34);
        show_words("  area later", area, 34);
        show_words("  ns seen", ns_seen, 5);
        show_fault();
      }
    }
  }
  set_fpccr(LSPEN);

  // LDC and STC for coprocessor 0, enabled, and then disabled again.
  REG(CPACR) |= 3;
  __asm volatile("dsb\n isb");
  printf("ldc p0: %08lx\n", (unsigned long)ldc_probe(0));
  show_fault();
  printf("stc p0: %08lx\n", (unsigned long)ldc_probe(1));
  show_fault();
  REG(CPACR) &= ~3u;
  __asm volatile("dsb\n isb");
  printf("done\n");
  return 0;
}
