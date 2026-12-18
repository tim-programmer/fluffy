// SPDX-License-Identifier: Apache-2.0
//
// The Armv8-M Security extension on a Cortex-M33: Secure and Non-secure code calling each
// other, exceptions taken and returned across the two states, the banked registers, and
// what an illegal access or branch does. Like system_v8m.c it prints what it sees, so that
// the MCXN947's output (hw/mcxn947) can be kept and Fluffy's board for it must print the same.
//
// Secure code runs from the Secure alias of RAM (0x3xxxxxxx). Non-secure code and data are in
// the sections .ns_text and .ns_data, which security_v8m.ld links at 0x20048000, the Non-secure
// alias, and loads through the Secure one. The MCXN947's IDAU makes 0x1xxxxxxx Secure and
// Non-secure-callable, and 0x3xxxxxxx only Secure, so the entry veneers are built at run time
// in RAMX through its Secure alias, 0x14000000.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define REG(address) (*(volatile uint32_t*)(address))
#define NS(address) ((address) + 0x20000)  // The Non-secure view of a system register.
#define ICSR 0xE000ED04
#define VTOR 0xE000ED08
#define AIRCR 0xE000ED0C
#define SCR 0xE000ED10
#define CCR 0xE000ED14
#define SHPR1 0xE000ED18
#define SHPR2 0xE000ED1C
#define SHPR3 0xE000ED20
#define SHCSR 0xE000ED24
#define CFSR 0xE000ED28
#define HFSR 0xE000ED2C
#define MMFAR 0xE000ED34
#define BFAR 0xE000ED38
#define CPACR 0xE000ED88
#define NSACR 0xE000ED8C
#define MPU_TYPE 0xE000ED90
#define MPU_CTRL 0xE000ED94
#define SAU_CTRL 0xE000EDD0
#define SAU_TYPE 0xE000EDD4
#define SAU_RNR 0xE000EDD8
#define SAU_RBAR 0xE000EDDC
#define SAU_RLAR 0xE000EDE0
#define SFSR 0xE000EDE4
#define SFAR 0xE000EDE8
#define FPCCR 0xE000EF34
#define SYST_CSR 0xE000E010
#define SYST_RVR 0xE000E014
#define SYST_CVR 0xE000E018
#define ISER(n) (0xE000E100 + 4 * (n))
#define ISPR(n) (0xE000E200 + 4 * (n))
#define ICPR(n) (0xE000E280 + 4 * (n))
#define ITNS(n) (0xE000E380 + 4 * (n))
#define IPR(n) (0xE000E400 + (n))

#define NS_IRQ 40      // An interrupt that targets Non-secure state.
#define SECURE_IRQ 41  // And one that stays Secure.
#define VENEERS 0x14000000u
#define NS_STACK 0x20060000u

#define NS_TEXT __attribute__((section(".ns_text"), noinline))
#define NS_DATA __attribute__((section(".ns_data")))

extern uint32_t __vectors[];
static uint32_t table[16 + 64] __attribute__((aligned(512)));

// ---------------------------------------------------------------------------------------------
// Non-secure side. Nothing here may reach Secure code except through the veneers.

NS_DATA uint32_t ns_vectors[16 + 64] __attribute__((aligned(512))) = {NS_STACK};
NS_DATA volatile uint32_t ns_seen[24] = {1};  // What the Non-secure code saw.
NS_DATA volatile uint32_t ns_flag = 1;
NS_DATA volatile uint32_t ns_veneer[4] = {1};  // Addresses of the Secure entry points.
NS_DATA volatile uint32_t ns_read_fp = 2;  // The interrupt handler reads S0 if this is 1.
NS_DATA volatile uint32_t ns_irq_count = 1;

// Notes what it can see of the processor state, then returns 0x5000 + its argument.
NS_TEXT __attribute__((naked)) uint32_t ns_observe(uint32_t x) {
  __asm volatile(
      "ldr r1, =ns_seen\n"
      "str lr, [r1, #0]\n"
      "mrs r2, ipsr\n str r2, [r1, #4]\n"
      "mrs r2, control\n str r2, [r1, #8]\n"
      "mrs r2, msp\n str r2, [r1, #12]\n"
      "mrs r2, msp_ns\n str r2, [r1, #16]\n"  // MSP_NS is not visible from Non-secure state.
      "mrs r2, primask\n str r2, [r1, #20]\n"
      "add r0, r0, #0x5000\n"
      "bx lr\n"
      ".ltorg\n");
}

// Calls Secure entry point number `n` (through its veneer) with argument 7, and returns what
// it returns plus 0x10000.
NS_TEXT uint32_t ns_call_secure(uint32_t n) {
  uint32_t (*entry)(uint32_t) = (uint32_t(*)(uint32_t))ns_veneer[n];
  return entry(7) + 0x10000;
}

// A load, store or branch for the fault tests. Each faulting instruction is 16 bits wide, and
// the Secure fault handler skips it, leaving r0 = 0xBAD.
NS_TEXT __attribute__((naked)) uint32_t ns_load(uint32_t address) {
  __asm volatile("ldr r0, [r0]\n bx lr\n");
}
NS_TEXT __attribute__((naked)) uint32_t ns_store(uint32_t address) {
  __asm volatile("movs r1, #0\n str r1, [r0]\n bx lr\n");
}
NS_TEXT __attribute__((naked)) uint32_t ns_branch(uint32_t address) {
  __asm volatile("push {r4, lr}\n blx r0\n pop {r4, pc}\n");
}
NS_TEXT __attribute__((naked)) uint32_t ns_svc(uint32_t x) {
  __asm volatile("svc #5\n bx lr\n");
}
NS_TEXT __attribute__((naked)) uint32_t ns_udf(uint32_t x) {
  __asm volatile("udf #3\n bx lr\n");
}
NS_TEXT __attribute__((naked)) uint32_t ns_fp(uint32_t x) {
  __asm volatile("vmov s0, r0\n vmov r0, s0\n bx lr\n");
}
// Waits for a Secure interrupt to set ns_flag.
NS_TEXT uint32_t ns_wait(uint32_t x) {
  ns_flag = 0;
  for (uint32_t i = 0; i < 1000000 && !ns_flag; ++i) {
  }
  return ns_flag;
}
NS_TEXT __attribute__((naked)) uint32_t ns_special(uint32_t which) {
  __asm volatile(
      "cmp r0, #0\n bne 1f\n mrs r0, psp_ns\n bx lr\n"
      "1: cmp r0, #1\n bne 2f\n mrs r0, control_ns\n bx lr\n"
      "2: mov r1, #0x1234\n msr basepri_ns, r1\n mrs r0, basepri\n bx lr\n");
}

// Non-secure handlers. Each notes its EXC_RETURN and the registers it was entered with.
NS_TEXT __attribute__((naked)) void ns_irq_handler(void) {
  __asm volatile(
      "ldr r12, =ns_seen\n"  // r12 was stacked, so is free to use.
      "stm r12, {r0-r11}\n"
      "str lr, [r12, #48]\n"
      "mrs r0, control\n str r0, [r12, #52]\n"
      "mrs r0, ipsr\n str r0, [r12, #56]\n"
      "mrs r0, msp\n str r0, [r12, #60]\n"
      "ldr r1, =ns_irq_count\n ldr r0, [r1]\n adds r0, r0, #1\n str r0, [r1]\n"
      "ldr r1, =ns_read_fp\n ldr r0, [r1]\n cmp r0, #1\n bne 1f\n"
      "vmov r0, s0\n str r0, [r12, #64]\n"
      "1: bx lr\n"
      ".ltorg\n");
}
NS_TEXT __attribute__((naked)) void ns_fault_handler(void) {
  __asm volatile(
      "ldr r1, =ns_seen\n"
      "str lr, [r1, #0]\n"
      "mrs r0, ipsr\n str r0, [r1, #4]\n"
      "ldr r2, =0xE000ED28\n ldr r0, [r2]\n str r0, [r1, #8]\n str r0, [r2]\n"
      "ldr r2, =0xE000ED2C\n ldr r0, [r2]\n str r0, [r1, #12]\n str r0, [r2]\n"
      "mrs r2, msp\n ldr r0, [r2, #24]\n adds r0, r0, #2\n str r0, [r2, #24]\n"  // Skip it.
      "bx lr\n"
      ".ltorg\n");
}

// ---------------------------------------------------------------------------------------------
// Secure side.

// Calls Non-secure `fn(arg)` and returns what it returns. The registers that could leak
// Secure values are cleared first.
__attribute__((naked, noinline)) uint32_t call_ns(uint32_t (*fn)(uint32_t), uint32_t arg) {
  __asm volatile(
      "push {r4-r11, lr}\n"
      "mov r2, r0\n mov r0, r1\n"
      "bic r2, r2, #1\n"
      "movs r1, #0\n movs r3, #0\n mov r12, r3\n"
      "blxns r2\n"
      // Keeps the two words BLXNS stacked, just below the stack pointer.
      "ldr r1, =blxns_frame\n ldr r2, [sp, #-8]\n str r2, [r1]\n ldr r2, [sp, #-4]\n"
      "str r2, [r1, #4]\n"
      "pop {r4-r11, pc}\n"
      ".ltorg\n");
}
volatile uint32_t blxns_frame[2];

// The same, with CONTROL.FPCA cleared first, so that no floating-point context is active.
__attribute__((naked, noinline)) uint32_t call_ns_without_fp(uint32_t (*fn)(uint32_t),
                                                             uint32_t arg) {
  __asm volatile(
      "mrs r2, control\n bic r2, r2, #4\n msr control, r2\n isb\n"
      "b call_ns\n");
}

// Secure entry points, reached from Non-secure code through the veneers.
static volatile uint32_t secure_seen[8];
__attribute__((naked)) uint32_t entry_add(uint32_t x) {  // Returns x + 100.
  __asm volatile(
      "ldr r1, =secure_seen\n"
      "str lr, [r1, #0]\n"
      "mrs r2, control\n str r2, [r1, #4]\n"
      "mrs r2, ipsr\n str r2, [r1, #8]\n"
      "mov r2, sp\n str r2, [r1, #12]\n"
      "add r0, r0, #100\n"
      "bxns lr\n"
      ".ltorg\n");
}
// Calls back into Non-secure state from a Secure entry point: ns_observe(x).
__attribute__((naked)) uint32_t entry_nested(uint32_t x) {
  __asm volatile(
      "push {r4, lr}\n"
      "mov r1, r0\n ldr r0, =ns_observe\n bl call_ns\n"
      "pop {r4, lr}\n"
      "bxns lr\n"
      ".ltorg\n");
}
// Returns with BX, not BXNS: to a Non-secure address that is a transition the hardware
// refuses.
__attribute__((naked)) uint32_t entry_plain_return(uint32_t x) {
  __asm volatile("bx lr\n");
}
__attribute__((naked)) void return_ns(void) { __asm volatile("bxns lr\n"); }
static void* const entries[] = {entry_add, entry_nested, entry_plain_return};

// Makes a veneer for each entry point: SG, then LDR PC from the word after.
static void build_veneers(void) {
  for (unsigned i = 0; i < sizeof entries / sizeof entries[0]; ++i) {
    volatile uint32_t* v = (volatile uint32_t*)(VENEERS + 12 * i);
    v[0] = 0xE97FE97F;  // SG
    v[1] = 0xF000F8DF;  // LDR.W PC, [PC]
    v[2] = (uint32_t)entries[i];
    ns_veneer[i] = (VENEERS + 12 * i) | 1;
  }
  __asm volatile("dsb\n isb");
}

// Faults and Secure interrupts. A fault is noted; a faulting instruction in Non-secure code is
// skipped, and an instruction that cannot be fetched returns to the code that branched to it.
static volatile uint32_t fault_seen[12];
static volatile unsigned faults;
static int in_ns_text(uint32_t address) { return address - 0x20048000u < 0x18000u; }
void fault_c(uint32_t exc_return, uint32_t ipsr, uint32_t* msp) {
  uint32_t* frame = msp;
  if ((exc_return & 0x40) == 0) {  // The frame is on a Non-secure stack.
    if (exc_return & 4) {
      __asm volatile("mrs %0, psp_ns" : "=r"(frame));
    } else {
      __asm volatile("mrs %0, msp_ns" : "=r"(frame));
    }
  } else if (exc_return & 4) {
    __asm volatile("mrs %0, psp" : "=r"(frame));
  } else if ((exc_return & 0x20) == 0) {
    frame += 10;  // Past the additional state context.
  }
  fault_seen[0] = ipsr;
  fault_seen[1] = exc_return;
  fault_seen[2] = REG(SFSR);
  fault_seen[3] = (fault_seen[2] & 0x40) ? REG(SFAR) : 0;
  fault_seen[4] = REG(CFSR);
  fault_seen[5] = REG(HFSR);
  fault_seen[6] = frame[6];
  fault_seen[7] = frame[7];
  fault_seen[8] = (fault_seen[4] & 0x8000) ? REG(BFAR) : 0;
  REG(SFSR) = REG(SFSR);
  REG(CFSR) = REG(CFSR);
  REG(HFSR) = REG(HFSR);
  if (++faults > 6) {
    printf("too many faults: exc %lu ret %08lx sfsr %08lx cfsr %08lx pc %08lx\n",
           (unsigned long)ipsr, (unsigned long)exc_return, (unsigned long)fault_seen[2],
           (unsigned long)fault_seen[4], (unsigned long)frame[6]);
    __asm volatile("mov r0, #0x18\n ldr r1, =0x20026\n bkpt 0xab");
  }
  frame[0] = 0xBAD;
  if (fault_seen[4] & 0x80000) {
    REG(NSACR) = 0xC00;  // NOCP, from NSACR: allow it, and run the instruction again.
  } else if (fault_seen[2] & 0x10) {
    // INVTRAN: return to the Non-secure code properly. The branch has cleared the Thumb bit.
    frame[6] = (uint32_t)return_ns & ~1u;
    frame[7] |= 1u << 24;
  } else if (in_ns_text(frame[6])) {
    frame[6] += 2;
  } else {
    frame[6] = frame[5] & ~1u;
  }
}
__attribute__((naked)) void fault_entry(void) {
  __asm volatile(
      "mov r0, lr\n mrs r1, ipsr\n mrs r2, msp\n"
      "push {r0, lr}\n bl fault_c\n pop {r0, pc}\n");
}

static volatile uint32_t irq_seen[4];
void secure_irq_c(uint32_t exc_return, uint32_t ipsr) {
  irq_seen[0] = ipsr;
  irq_seen[1] = exc_return;
  REG(SYST_CSR) = 0;
  ns_flag = 1;
}
__attribute__((naked)) void secure_irq_entry(void) {
  __asm volatile("mov r0, lr\n mrs r1, ipsr\n push {r0, lr}\n bl secure_irq_c\n pop {r0, pc}\n");
}
// SVC from Secure code: calls Non-secure code from Handler mode.
static volatile uint32_t svc_result;
void svc_c(void) { svc_result = call_ns(ns_observe, 9); }
__attribute__((naked)) void svc_entry(void) {
  __asm volatile("push {r0, lr}\n bl svc_c\n pop {r0, pc}\n");
}

static void show(const char* what, uint32_t result) {
  printf("%s: %08lx", what, (unsigned long)result);
  if (faults != 0) {
    printf(" | exc %lu ret %08lx sfsr %08lx sfar %08lx cfsr %08lx hfsr %08lx bfar %08lx pc %08lx",
           (unsigned long)fault_seen[0], (unsigned long)fault_seen[1],
           (unsigned long)fault_seen[2], (unsigned long)fault_seen[3],
           (unsigned long)fault_seen[4], (unsigned long)fault_seen[5],
           (unsigned long)fault_seen[8], (unsigned long)fault_seen[6]);
  }
  printf("\n");
  faults = 0;
  memset((void*)fault_seen, 0, sizeof fault_seen);
}

static void show_words(const char* what, const volatile uint32_t* words, unsigned count) {
  printf("%s:", what);
  for (unsigned i = 0; i < count; ++i) printf(" %08lx", (unsigned long)words[i]);
  printf("\n");
}

static uint32_t tt(uint32_t address) {
  uint32_t r;
  __asm volatile("tt %0, %1" : "=r"(r) : "r"(address));
  return r;
}
static uint32_t tta(uint32_t address) {
  uint32_t r;
  __asm volatile("tta %0, %1" : "=r"(r) : "r"(address));
  return r;
}

static void set_sau(unsigned n, uint32_t base, uint32_t limit, int nsc) {
  REG(SAU_RNR) = n;
  REG(SAU_RBAR) = base;
  REG(SAU_RLAR) = (limit & ~0x1Fu) | (nsc ? 2 : 0) | 1;
}

// Pends interrupts from Secure Thread mode, by writing `pending` to ISPR1, with known values in
// R0 to R12. With `fp`, S0 holds 1.5 and the floating-point context is Secure state's; without,
// there is none. Keeps what is left in the 40 words below the stack pointer, where the frames
// go, the stack pointer, R4 + R5 + R11 (0x154 if they survived) and S0 afterwards.
volatile uint32_t secure_after[3];
volatile uint32_t secure_frame[40];
__attribute__((naked, noinline)) void secure_thread_interrupted(uint32_t pending, uint32_t fp) {
  __asm volatile(
      "push {r4-r11, lr}\n"
      "mov r11, r0\n"
      "mrs r0, control\n bic r0, r0, #4\n msr control, r0\n isb\n"
      "cbz r1, 2f\n"
      "ldr r0, =0x3FC00000\n vmov s0, r0\n"  // A new Secure context: FPCA and SFPA.
      "2: mov r1, sp\n sub r1, r1, #0xA0\n ldr r0, =0x5A5A5A5A\n"
      "mov r2, sp\n"
      "1: str r0, [r1], #4\n cmp r1, r2\n bne 1b\n"
      "ldr r0, =0xE000E204\n"  // ISPR1: interrupt 40 is bit 8.
      "mov r1, r11\n"
      "movs r2, #0x22\n movs r3, #0x33\n movs r4, #0x44\n movs r5, #0x55\n movs r6, #0x66\n"
      "movs r7, #0x77\n mov r8, r7\n add r8, r8, #0x11\n mov r9, r8\n add r9, r9, #0x11\n"
      "mov r10, r9\n add r10, r10, #0x11\n mov r11, r10\n add r11, r11, #0x11\n"
      "mov r12, #0xCC\n"
      "str r1, [r0]\n"
      "dsb\n isb\n nop\n nop\n nop\n nop\n"
      "add r0, r4, r5\n add r0, r0, r11\n"
      "mov r1, sp\n"
      "ldr r2, =secure_after\n stm r2, {r0, r1}\n"
      "sub r1, r1, #0xA0\n ldr r2, =secure_frame\n"
      "ldm r1!, {r3-r10}\n stm r2!, {r3-r10}\n"
      "ldm r1!, {r3-r10}\n stm r2!, {r3-r10}\n"
      "ldm r1!, {r3-r10}\n stm r2!, {r3-r10}\n"
      "ldm r1!, {r3-r10}\n stm r2!, {r3-r10}\n"
      "ldm r1!, {r3-r10}\n stm r2!, {r3-r10}\n"
      "vmov r3, s0\n ldr r2, =secure_after\n str r3, [r2, #8]\n"
      "pop {r4-r11, pc}\n"
      ".ltorg\n");
}

// Shows what an interrupt from secure_thread_interrupted left. Return addresses in that
// function are timing: on the MCXN947, the DSB after the store that pends the interrupt.
// They show as 0.
static void show_interrupted(const char* what) {
  printf("%s: sp %08lx result %08lx s0 %08lx\n", what, (unsigned long)secure_after[1],
         (unsigned long)secure_after[0], (unsigned long)secure_after[2]);
  for (unsigned i = 0; i < 40; ++i) {
    if (secure_frame[i] - (uint32_t)secure_thread_interrupted < 0x100) secure_frame[i] = 0;
  }
  show_words("  secure stack", secure_frame, 40);
}

int main(void) {
  memcpy(table, __vectors, 16 * 4);
  for (unsigned i = 3; i <= 7; ++i) table[i] = (uint32_t)fault_entry;
  table[11] = (uint32_t)svc_entry;
  table[15] = (uint32_t)secure_irq_entry;
  table[16 + SECURE_IRQ] = (uint32_t)secure_irq_entry;
  REG(VTOR) = (uint32_t)table;
  REG(SHCSR) |= 0xF << 16;  // MemManage, BusFault, UsageFault and SecureFault.

  printf("reset: sau_type %08lx sau_ctrl %08lx aircr %08lx nsacr %08lx\n",
         (unsigned long)REG(SAU_TYPE), (unsigned long)REG(SAU_CTRL), (unsigned long)REG(AIRCR),
         (unsigned long)REG(NSACR));

  // The IDAU's view, with an SAU region making everything else Non-secure.
  set_sau(7, 0, 0xFFFFFFE0, 0);
  REG(SAU_CTRL) = 1;
  __asm volatile("dsb\n isb");
  printf("idau:");
  for (uint32_t a = 0; a < 16; ++a) printf(" %08lx", (unsigned long)tt(a << 28));
  printf("\n");
  REG(SAU_RNR) = 7;
  REG(SAU_RLAR) = 0;
  REG(SAU_CTRL) = 0;
  __asm volatile("dsb\n isb");
  printf("sau off: %08lx allns: ", (unsigned long)tt(0x20048000));
  REG(SAU_CTRL) = 2;
  __asm volatile("dsb\n isb");
  printf("%08lx\n", (unsigned long)tt(0x20048000));

  set_sau(0, 0x20048000, 0x2005FFFF, 0);
  set_sau(1, VENEERS, VENEERS + 0xFF, 1);
  REG(SAU_CTRL) = 1;
  REG(SAU_RNR) = 1;
  printf("sau: rnr %08lx rbar %08lx rlar %08lx ctrl %08lx\n", (unsigned long)REG(SAU_RNR),
         (unsigned long)REG(SAU_RBAR), (unsigned long)REG(SAU_RLAR), (unsigned long)REG(SAU_CTRL));
  build_veneers();
  printf("tt: ns %08lx nsc %08lx s %08lx tta %08lx\n", (unsigned long)tt(0x20048000),
         (unsigned long)tt(VENEERS), (unsigned long)tt((uint32_t)table),
         (unsigned long)tta(0x20048000));

  // Non-secure code may use the FPU. Without that, an exception taken from it while CONTROL.FPCA
  // is set (it is shared with Secure state) is a NOCP UsageFault: see the end.
  REG(NSACR) = 0xC00;
  REG(NS(CPACR)) = 0xF << 20;
  REG(NS(VTOR)) = (uint32_t)ns_vectors;
  for (unsigned i = 2; i < 16 + 64; ++i) ns_vectors[i] = (uint32_t)ns_fault_handler;
  ns_vectors[16 + NS_IRQ] = (uint32_t)ns_irq_handler;
  __asm volatile("msr msp_ns, %0" ::"r"(NS_STACK));
  __asm volatile("dsb\n isb");

  // Calls in each direction.
  show("observe", call_ns(ns_observe, 1));
  show_words("blxns frame", blxns_frame, 2);
  show_words("observe seen", ns_seen, 6);
  show("call secure", call_ns(ns_call_secure, 0));
  show_words("secure seen", secure_seen, 4);
  show("nested", call_ns(ns_call_secure, 1));
  show_words("nested seen", ns_seen, 6);
  __asm volatile("svc #0");
  show("from handler", svc_result);
  show_words("blxns frame", blxns_frame, 2);
  show_words("handler seen", ns_seen, 6);
  show("plain return", call_ns(ns_call_secure, 2));

  // Illegal accesses and branches.
  show("ns load secure", call_ns(ns_load, (uint32_t)table));
  show("ns store secure", call_ns(ns_store, (uint32_t)table));
  show("ns load ns", call_ns(ns_load, 0x20048000));
  show("ns branch secure", call_ns(ns_branch, (uint32_t)entry_add | 1));
  show("ns branch nsc not sg", call_ns(ns_branch, (VENEERS + 4) | 1));
  show("ns fp", call_ns(ns_fp, 3));
  show("ns udf", call_ns(ns_udf, 0));
  REG(NS(SHCSR)) = 0x7 << 16;
  show("ns udf, usagefault_ns on", call_ns(ns_udf, 0));
  show_words("ns fault seen", ns_seen, 4);

  // System registers as Non-secure code sees them, and through the Non-secure alias.
  static const uint32_t regs[] = {VTOR, AIRCR, SCR, CCR, SHPR1, SHPR2, SHPR3, SHCSR, CPACR,
                                  NSACR, MPU_TYPE, SAU_CTRL, SAU_TYPE, SFSR, FPCCR, SYST_RVR,
                                  ITNS(1), ISER(1)};
  REG(ITNS(1)) = 1u << (NS_IRQ - 32);
  REG(SYST_RVR) = 0x5678;
  REG(SHPR3) = 0x40400000;
  REG(NS(SHPR3)) = 0x80800000;
  for (unsigned i = 0; i < sizeof regs / sizeof regs[0]; ++i) {
    printf("reg %08lx: s %08lx alias %08lx", (unsigned long)regs[i], (unsigned long)REG(regs[i]),
           (unsigned long)REG(NS(regs[i])));
    printf(" ns %08lx", (unsigned long)call_ns(ns_load, regs[i]));
    printf(" ns-alias %08lx\n", (unsigned long)call_ns(ns_load, NS(regs[i])));
    if (faults) show("  fault", 0);
  }
  show("ns psp_ns", call_ns(ns_special, 0));
  show("ns control_ns", call_ns(ns_special, 1));
  show("ns basepri_ns", call_ns(ns_special, 2));
  uint32_t v;
  __asm volatile("mrs %0, control_ns" : "=r"(v));
  printf("control_ns %08lx", (unsigned long)v);
  __asm volatile("mrs %0, msp_ns" : "=r"(v));
  printf(" msp_ns %08lx", (unsigned long)v);
  __asm volatile("mrs %0, basepri_ns" : "=r"(v));
  printf(" basepri_ns %08lx\n", (unsigned long)v);

  // A Non-secure interrupt taken from Secure Thread mode.
  REG(IPR(NS_IRQ)) = 0x40;
  REG(ISER(1)) = 1u << (NS_IRQ - 32);
  secure_thread_interrupted(1u << (NS_IRQ - 32), 0);
  show_interrupted("ns irq");
  show_words("  ns seen", ns_seen, 17);
  // The same with a Secure floating-point context, which the Non-secure handler reads S0 of.
  ns_read_fp = 1;
  secure_thread_interrupted(1u << (NS_IRQ - 32), 1);
  ns_read_fp = 0;
  show_interrupted("ns irq, fp");
  show_words("  ns seen", ns_seen, 17);
  // A Secure interrupt that tail-chains to the Non-secure one.
  *(volatile uint8_t*)IPR(SECURE_IRQ) = 0x20;
  REG(ISER(1)) = 1u << (SECURE_IRQ - 32);
  irq_seen[0] = irq_seen[1] = 0;
  secure_thread_interrupted(3u << (NS_IRQ - 32), 0);
  show_interrupted("secure then ns irq");
  show_words("  ns seen", ns_seen, 17);
  show_words("  secure seen", irq_seen, 2);
  // AIRCR.PRIS puts Non-secure priorities below 0x80, which Secure BASEPRI 0x80 masks.
  REG(AIRCR) = 0x05FA0000 | 1u << 14;
  REG(IPR(NS_IRQ)) = 0;
  __asm volatile("msr basepri, %0" ::"r"(0x80));
  ns_irq_count = 0;
  REG(ISPR(1)) = 1u << (NS_IRQ - 32);
  __asm volatile("dsb\n isb\n nop\n nop");
  const uint32_t masked = ns_irq_count;
  __asm volatile("msr basepri, %0\n isb" ::"r"(0));
  __asm volatile("nop\n nop");
  printf("pris: aircr %08lx taken under basepri 0x80 %lu, then %lu\n", (unsigned long)REG(AIRCR),
         (unsigned long)masked, (unsigned long)ns_irq_count);
  REG(AIRCR) = 0x05FA0000;
  REG(IPR(NS_IRQ)) = 0x40;

  // Whether there is a Non-secure SysTick.
  REG(NS(SYST_RVR)) = 0x1234;
  printf("systick_ns rvr %08lx ns %08lx calib %08lx %08lx\n", (unsigned long)REG(NS(SYST_RVR)),
         (unsigned long)call_ns(ns_load, SYST_RVR), (unsigned long)REG(0xE000E01C),
         (unsigned long)REG(NS(0xE000E01C)));
  // A Secure interrupt taken from Non-secure Thread mode: SysTick, Secure.
  REG(SYST_RVR) = 2000;
  REG(SYST_CVR) = 0;
  REG(SYST_CSR) = 7;
  show("secure irq", call_ns(ns_wait, 0));
  show_words("secure irq seen", irq_seen, 2);

  REG(NSACR) = 0;
  show("ns fp, nsacr 0", call_ns_without_fp(ns_fp, 3));
  // Last, in case it works.
  show("ns write sau_ctrl", call_ns(ns_store, SAU_CTRL));
  printf("sau_ctrl %08lx\n", (unsigned long)REG(SAU_CTRL));
  printf("done\n");
  return 0;
}
