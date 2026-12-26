/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Runs an RV32 hart through Fluffy's C interface only.
 * Usage: c_api_riscv_test <esp32c6.toml>
 */
#include <fluffy/fluffy.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(condition)                                                      \
  do {                                                                        \
    if (!(condition)) {                                                       \
      fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #condition); \
      ++failures;                                                             \
    }                                                                         \
  } while (0)

#define OK(call) CHECK((call) == FLUFFY_OK)
#define X(n) (FLUFFY_REG_X0 + (uint32_t)(n))
#define CSR(n) FLUFFY_REG_CSR(n)

enum { kMstatus = 0x300, kMie = 0x304, kMepc = 0x341, kMcause = 0x342, kMinstret = 0xB02 };

#define kRam 0x80000000u
#define kHandler 0x80001000u
#define kResult 0x80001100u
#define kDevice 0x40000000u

static const uint32_t kProgram[] = {
    0x400002B7u, /* 00: lui t0, 0x40000 */
    0x80001337u, /* 04: lui t1, 0x80001 */
    0x30531073u, /* 08: csrw mtvec, t1 */
    0x0002A383u, /* 0c: lw t2, 0(t0) */
    0x10732023u, /* 10: sw t2, 0x100(t1) */
    0x00140413u, /* 14: addi s0, s0, 1 */
    0x00000073u, /* 18: ecall */
    0x000014B7u, /* 1c: lui s1, 1 */
    0x80048493u, /* 20: addi s1, s1, -2048 */
    0x30449073u, /* 24: csrw mie, s1: line 11 */
    0x30046073u, /* 28: csrsi mstatus, 8 */
    0x10500073u, /* 2c: wfi */
    0x0000006Fu, /* 30: j 30 */
};
static const uint32_t kHandlerCode[] = {
    0x34202573u, /* 00: csrr a0, mcause */
    0x00054A63u, /* 04: bltz a0, 18 */
    0x341025F3u, /* 08: csrr a1, mepc */
    0x00458593u, /* 0c: addi a1, a1, 4 */
    0x34159073u, /* 10: csrw mepc, a1 */
    0x30200073u, /* 14: mret */
    0x00160613u, /* 18: addi a2, a2, 1 */
    0x30401073u, /* 1c: csrw mie, zero */
    0x30200073u, /* 20: mret */
};

static uint32_t device_pc;

static uint32_t device_read(fluffy_system* f, uint32_t offset, uint32_t bytes, void* user) {
  (void)user;
  CHECK(offset == 0 && bytes == 4);
  OK(fluffy_reg_read(f, 0, FLUFFY_REG_PC, &device_pc));
  CHECK(fluffy_reg_write(f, 0, X(1), 1) == FLUFFY_ERROR_STATE);
  return 0xCAFE;
}

static fluffy_trap traps[4];
static unsigned trap_count;

static void on_trap(fluffy_system* f, const fluffy_trap* trap, void* user) {
  (void)user;
  uint32_t pc = 0;
  OK(fluffy_reg_read(f, 0, FLUFFY_REG_PC, &pc));
  CHECK(pc == trap->pc);
  CHECK(fluffy_reg_write(f, 0, X(1), 1) == FLUFFY_ERROR_STATE);
  if (trap_count < 4) traps[trap_count] = *trap;
  ++trap_count;
}

static void on_code(fluffy_system* f, uint32_t core, uint32_t address, void* user) {
  (void)core;
  CHECK(address == kRam + 0x14);
  ++*(unsigned*)user;
  OK(fluffy_reg_write(f, 0, X(8), 40)); /* s0, just before it is incremented. */
}

static void on_code_stop(fluffy_system* f, uint32_t core, uint32_t address, void* user) {
  (void)core;
  (void)address;
  (void)user;
  OK(fluffy_stop(f));
}

static void on_access(fluffy_system* f, const fluffy_access* access, void* user) {
  (void)f;
  *(fluffy_access*)user = *access;
}

static uint32_t reg(fluffy_system* f, uint32_t number) {
  uint32_t value = 0;
  OK(fluffy_reg_read(f, 0, number, &value));
  return value;
}

static uint32_t run(fluffy_system* f, uint64_t cycles, uint64_t instructions, uint32_t until) {
  fluffy_run_options options;
  memset(&options, 0, sizeof options);
  options.size = sizeof options;
  options.max_cycles = cycles;
  options.max_instructions = instructions;
  options.flags = until != 0 ? FLUFFY_RUN_UNTIL : 0;
  options.until = until;
  uint32_t reason = 99;
  OK(fluffy_run(f, &options, &reason));
  return reason;
}

static fluffy_options options_for(const fluffy_riscv_options* riscv) {
  fluffy_options options;
  memset(&options, 0, sizeof options);
  options.size = sizeof options;
  options.core_type = FLUFFY_RISCV32;
  options.riscv = riscv;
  return options;
}

static fluffy_riscv_options generic(uint32_t reset_pc) {
  fluffy_riscv_options riscv;
  memset(&riscv, 0, sizeof riscv);
  riscv.size = sizeof riscv;
  riscv.reset_pc = reset_pc;
  return riscv;
}

static int open_error(const fluffy_options* options) {
  fluffy_system* f = NULL;
  const int error = fluffy_open(options, &f);
  CHECK((error == FLUFFY_OK) == (f != NULL));
  fluffy_close(f);
  return error;
}

static void check_options(const char* board_file) {
  fluffy_riscv_options riscv = generic(kRam);
  fluffy_options options = options_for(&riscv);
  OK(open_error(&options));
  options.riscv = NULL;
  CHECK(open_error(&options) == FLUFFY_ERROR_ARGUMENT);
  options.riscv = &riscv;
  options.core_type = FLUFFY_CORTEX_M4;
  CHECK(open_error(&options) == FLUFFY_ERROR_ARGUMENT);
  options.core_type = FLUFFY_RISCV32;
  options.features = FLUFFY_FEATURE_FPU;
  CHECK(open_error(&options) == FLUFFY_ERROR_ARGUMENT);
  options.features = 0;
  options.cores = 2;
  CHECK(open_error(&options) == FLUFFY_ERROR_UNSUPPORTED);
  options.cores = 1;
  options.board_file = board_file;
  CHECK(open_error(&options) == FLUFFY_ERROR_ARGUMENT);
  options.board_file = NULL;

  static const char* const names[] = {"m", "zicsr", "m", "q"};
  riscv.extensions = names;
  riscv.extension_count = 2;
  riscv.reset_pc = 2; /* Only with C. */
  CHECK(open_error(&options) == FLUFFY_ERROR_ARGUMENT);
  riscv.reset_pc = 4;
  OK(open_error(&options));
  riscv.extension_count = 0;
  OK(open_error(&options));
  riscv.extension_count = 3;
  CHECK(open_error(&options) == FLUFFY_ERROR_ARGUMENT);
  riscv.extensions = names + 3;
  riscv.extension_count = 1;
  CHECK(open_error(&options) == FLUFFY_ERROR_ARGUMENT);
  riscv.profile = "esp32-c6-hp";
  riscv.extensions = names;
  CHECK(open_error(&options) == FLUFFY_ERROR_ARGUMENT);
  riscv.extensions = NULL;
  CHECK(open_error(&options) == FLUFFY_ERROR_ARGUMENT); /* A count, but no names. */
  riscv.extension_count = 0;
  OK(open_error(&options));
  riscv.profile = "vax";
  CHECK(open_error(&options) == FLUFFY_ERROR_ARGUMENT);
  riscv.profile = NULL;
  riscv.size = 2;
  CHECK(open_error(&options) == FLUFFY_ERROR_ARGUMENT);

  /* One of several cores. */
  fluffy_core_options core;
  memset(&core, 0, sizeof core);
  core.size = sizeof core;
  core.core_type = FLUFFY_RISCV32;
  memset(&options, 0, sizeof options);
  options.size = sizeof options;
  options.core_options = &core;
  options.core_options_count = 1;
  CHECK(open_error(&options) == FLUFFY_ERROR_UNSUPPORTED);

  /* A caller from before there was a `riscv` field. What follows its structure is not read. */
  memset(&options, 0xFF, sizeof options);
  memset(&options, 0, offsetof(fluffy_options, riscv));
  options.size = offsetof(fluffy_options, riscv);
  OK(open_error(&options));
}

static void check_hart(void) {
  const fluffy_riscv_options riscv = generic(kRam);
  const fluffy_options options = options_for(&riscv);
  fluffy_system* f = NULL;
  OK(fluffy_open(&options, &f));
  if (f == NULL) return;
  OK(fluffy_mem_map(f, kRam, 0x10000, FLUFFY_PERM_ALL));
  OK(fluffy_mmio_map(f, kDevice, 0x1000, device_read, NULL, NULL, NULL));
  OK(fluffy_mem_write(f, kRam, kProgram, sizeof kProgram));
  OK(fluffy_mem_write(f, kHandler, kHandlerCode, sizeof kHandlerCode));

  fluffy_hook trap_hook = 0, code_hook = 0, access_hook = 0, stop_hook = 0, none = 0;
  unsigned code_calls = 0;
  fluffy_access access;
  memset(&access, 0, sizeof access);
  OK(fluffy_hook_trap(f, on_trap, NULL, &trap_hook));
  OK(fluffy_hook_code(f, kRam + 0x14, (uint64_t)kRam + 0x18, on_code, &code_calls, &code_hook));
  OK(fluffy_hook_access(f, FLUFFY_ACCESS_WRITE, kResult, (uint64_t)kResult + 4, on_access, &access,
                        &access_hook));

  CHECK(reg(f, FLUFFY_REG_PC) == kRam);
  CHECK(run(f, 0, 3, 0) == FLUFFY_STOP_INSTRUCTIONS);
  CHECK(reg(f, FLUFFY_REG_PC) == kRam + 0xC);
  CHECK(run(f, 0, 0, kRam + 0x18) == FLUFFY_STOP_UNTIL);
  CHECK(device_pc == kRam + 0xC);
  CHECK(reg(f, X(7)) == 0xCAFE);
  CHECK(access.value == 0xCAFE && access.pc == kRam + 0x10 && access.core == 0);
  CHECK(code_calls == 1 && reg(f, X(8)) == 41);
  CHECK(trap_count == 0);

  /* The ECALL and its handler, then asleep until the interrupt. */
  CHECK(run(f, 0, 0, 0) == FLUFFY_STOP_ASLEEP);
  CHECK(trap_count == 1);
  CHECK(traps[0].cause == 11 && traps[0].interrupt == 0 && traps[0].pc == kRam + 0x18);
  CHECK(reg(f, FLUFFY_REG_PC) == kRam + 0x30);
  CHECK(fluffy_irq_set(f, 0, 32, 1) == FLUFFY_ERROR_ARGUMENT);
  CHECK(fluffy_irq_set(f, 1, 11, 1) == FLUFFY_ERROR_ARGUMENT);
  OK(fluffy_irq_set(f, 0, 11, 1));
  CHECK(run(f, 200, 0, 0) == FLUFFY_STOP_CYCLES);
  CHECK(trap_count == 2);
  CHECK(traps[1].cause == 11 && traps[1].interrupt != 0 && traps[1].pc == kRam + 0x30);
  CHECK(traps[1].cycle > traps[0].cycle);
  CHECK(reg(f, X(12)) == 1);
  CHECK(reg(f, CSR(kMcause)) == 0x8000000Bu);
  CHECK(reg(f, CSR(kMepc)) == kRam + 0x30);

  /* Registers. */
  uint32_t value = 0;
  OK(fluffy_reg_write(f, 0, X(0), 5));
  CHECK(reg(f, X(0)) == 0);
  OK(fluffy_reg_write(f, 0, X(31), 5));
  CHECK(reg(f, X(31)) == 5);
  OK(fluffy_reg_write(f, 0, CSR(kMinstret), 1000));
  CHECK(reg(f, CSR(kMinstret)) == 1000);
  CHECK(fluffy_reg_read(f, 0, FLUFFY_REG_R0, &value) == FLUFFY_ERROR_ARGUMENT);
  CHECK(fluffy_reg_read(f, 0, X(32), &value) == FLUFFY_ERROR_ARGUMENT);
  CHECK(fluffy_reg_read(f, 0, CSR(0x7FF), &value) == FLUFFY_ERROR_ARGUMENT);
  CHECK(fluffy_reg_read(f, 0, CSR(0x1300), &value) == FLUFFY_ERROR_ARGUMENT);
  CHECK(fluffy_reg_read(f, 0, UINT32_MAX, &value) == FLUFFY_ERROR_ARGUMENT);
  CHECK(fluffy_reg_read(f, 1, X(1), &value) == FLUFFY_ERROR_ARGUMENT);
  CHECK(fluffy_reg_write(f, 0, CSR(0xF11), 1) == FLUFFY_ERROR_ARGUMENT);
  CHECK(fluffy_reg_write(f, 0, FLUFFY_REG_PC, kRam + 1) == FLUFFY_ERROR_ARGUMENT);

  /* What only Arm cores have. */
  CHECK(fluffy_sysreg_read(f, 0, 0xE000ED00u, &value) == FLUFFY_ERROR_UNSUPPORTED);
  CHECK(fluffy_sysreg_write(f, 0, 0xE000ED08u, 0) == FLUFFY_ERROR_UNSUPPORTED);
  CHECK(fluffy_coprocessor_attach(f, 0, 0, NULL, NULL) == FLUFFY_ERROR_UNSUPPORTED);
  CHECK(fluffy_on_unmodelled_system_register(f, NULL, NULL) == FLUFFY_ERROR_UNSUPPORTED);
  CHECK(fluffy_hook_access(f, FLUFFY_ACCESS_READ | FLUFFY_ACCESS_SYSTEM, 0, 4, on_access, &access,
                           &none) == FLUFFY_ERROR_UNSUPPORTED);
  CHECK(fluffy_hook_exception(f, (fluffy_exception_fn)on_code_stop, NULL, &none) ==
        FLUFFY_ERROR_UNSUPPORTED);

  /* Reset starts again, at a new address if there is one. A hook ends the run after its
   * instruction. */
  OK(fluffy_hook_remove(f, code_hook));
  OK(fluffy_hook_remove(f, trap_hook));
  CHECK(fluffy_hook_remove(f, trap_hook) == FLUFFY_ERROR_NOT_FOUND);
  OK(fluffy_irq_set(f, 0, 11, 0));
  CHECK(fluffy_set_reset_pc(f, 0, kRam + 3) == FLUFFY_ERROR_ARGUMENT);
  CHECK(fluffy_set_reset_pc(f, 1, kRam) == FLUFFY_ERROR_ARGUMENT);
  OK(fluffy_set_reset_pc(f, 0, kRam + 4));
  OK(fluffy_reset(f));
  CHECK(reg(f, FLUFFY_REG_PC) == kRam + 4 && reg(f, X(8)) == 0);
  OK(fluffy_hook_code(f, kRam + 8, (uint64_t)kRam + 12, on_code_stop, NULL, &stop_hook));
  CHECK(run(f, 0, 0, 0) == FLUFFY_STOP_REQUESTED);
  CHECK(reg(f, FLUFFY_REG_PC) == kRam + 0xC);
  CHECK(trap_count == 2);

  /* A handler that cannot be fetched traps for ever, which counts as instructions. */
  OK(fluffy_reg_write(f, 0, CSR(0x305), 0));
  OK(fluffy_reg_write(f, 0, FLUFFY_REG_PC, kRam + 0x18));
  CHECK(run(f, 1000000, 100, 0) == FLUFFY_STOP_INSTRUCTIONS);
  fluffy_stats stats;
  memset(&stats, 0, sizeof stats);
  stats.size = sizeof stats;
  OK(fluffy_get_stats(f, &stats));
  CHECK(stats.instructions == 2 && stats.cycles > 100);
  fluffy_close(f);
}

/* Interrupts are sources of the ESP32-C6's matrix, and the hart boots where it is told. */
static void check_board(const char* board_file) {
  fluffy_options options;
  memset(&options, 0, sizeof options);
  options.size = sizeof options;
  options.board_file = board_file;
  fluffy_system* f = NULL;
  OK(fluffy_open(&options, &f));
  if (f == NULL) return;
  static const uint32_t code[] = {
      0x600C57B7u, /* lui a5, 0x600C5: INTPRI */
      0x60010737u, /* lui a4, 0x60010: the matrix */
      0x00200693u, /* li a3, 2 */
      0x12D72823u, /* sw a3, 0x130(a4): source 76 to line 2 */
      0x00400693u, /* li a3, 4 */
      0x00D7A023u, /* sw a3, 0(a5): ENABLE */
      0x30469073u, /* csrw mie, a3 */
      0x10500073u, /* wfi */
      0x00450513u, /* addi a0, a0, 4 */
      0x0000006Fu, /* j . */
  };
  OK(fluffy_mem_write(f, 0x40800000u, code, sizeof code));
  OK(fluffy_set_reset_pc(f, 0, 0x40800000u));
  OK(fluffy_reset(f));
  CHECK(run(f, 0, 0, 0) == FLUFFY_STOP_ASLEEP);
  CHECK(fluffy_irq_set(f, 0, 77, 1) == FLUFFY_ERROR_ARGUMENT);
  OK(fluffy_irq_set(f, 0, 76, 1));
  CHECK(run(f, 0, 0, 0x40800024u) == FLUFFY_STOP_UNTIL);
  CHECK(reg(f, X(10)) == 4);

  /* A loop that can be translated: addi a0, a0, 1; add a1, a1, a0; j to the start. */
  static const uint32_t loop[] = {0x00150513u, 0x00A585B3u, 0xFF9FF06Fu};
  OK(fluffy_mem_write(f, 0x40800000u, loop, sizeof loop));
  OK(fluffy_reset(f));
  CHECK(run(f, 3000, 0, 0) == FLUFFY_STOP_CYCLES);
  fluffy_stats stats;
  memset(&stats, 0, sizeof stats);
  stats.size = sizeof stats;
  OK(fluffy_get_stats(f, &stats));
  CHECK(stats.instructions > 2900 && reg(f, X(10)) > 900);
/* Not defined outside of Fluffy's own build, which does not know how the library was made. */
#if defined FLUFFY_DBT && FLUFFY_DBT
  CHECK(stats.translated_instructions > 2500 && stats.translated_instructions < stats.instructions);
#elif defined FLUFFY_DBT
  CHECK(stats.translated_instructions == 0);
#endif
  fluffy_close(f);
}

typedef struct waiting {
  uint32_t wait;
  uint64_t timer_at, timer_called;
  uint64_t trapped;
} waiting;

static uint32_t waiting_read(fluffy_system* f, uint32_t offset, uint32_t bytes, void* user) {
  (void)offset;
  (void)bytes;
  OK(fluffy_mmio_wait(f, ((waiting*)user)->wait));
  return 0xCAFE;
}

static void waiting_write(fluffy_system* f, uint32_t offset, uint32_t bytes, uint32_t value,
                          void* user) {
  (void)offset;
  (void)bytes;
  (void)value;
  OK(fluffy_mmio_wait(f, ((waiting*)user)->wait));
}

static void waiting_timer(fluffy_system* f, void* user) {
  waiting* w = user;
  w->timer_called = fluffy_cycles(f);
  OK(fluffy_irq_set(f, 0, 11, 1));
}

static void waiting_trap(fluffy_system* f, const fluffy_trap* trap, void* user) {
  (void)f;
  ((waiting*)user)->trapped = trap->cycle;
}

/* The cycles of a load from a device and a store to it, with an interrupt while the load waits
 * if there is a time for it. A run may end in the wait. */
static uint64_t waiting_cycles(waiting* w, uint64_t slice) {
  static const uint32_t code[] = {
      0x400002B7u, /* 00: lui t0, 0x40000 */
      0x0002A383u, /* 04: lw t2, 0(t0) */
      0x0072A023u, /* 08: sw t2, 0(t0) */
      0x0002A383u, /* 0c: lw t2, 0(t0) */
      0x0000006Fu, /* 10: j . */
      0x00160613u, /* 14: addi a2, a2, 1: the interrupt's */
      0x30401073u, /* 18: csrw mie, zero */
      0x30200073u, /* 1c: mret */
  };
  const fluffy_riscv_options riscv = generic(kRam);
  const fluffy_options options = options_for(&riscv);
  fluffy_system* f = NULL;
  OK(fluffy_open(&options, &f));
  if (f == NULL) return 0;
  OK(fluffy_mem_map(f, kRam, 0x1000, FLUFFY_PERM_ALL));
  OK(fluffy_mmio_map(f, kDevice, 0x1000, waiting_read, w, waiting_write, w));
  OK(fluffy_mem_write(f, kRam, code, sizeof code));
  CHECK(fluffy_mmio_wait(f, 1) == FLUFFY_ERROR_STATE);
  OK(fluffy_reg_write(f, 0, CSR(0x305), kRam + 0x14));
  OK(fluffy_reg_write(f, 0, CSR(kMie), 1u << 11));
  OK(fluffy_reg_write(f, 0, CSR(kMstatus), 8));
  fluffy_hook hook = 0;
  OK(fluffy_hook_trap(f, waiting_trap, w, &hook));
  if (w->timer_at != 0) OK(fluffy_set_timer(f, w->timer_at, waiting_timer, w));
  while (run(f, slice, 0, kRam + 0x10) == FLUFFY_STOP_CYCLES) {
  }
  CHECK(reg(f, FLUFFY_REG_PC) == kRam + 0x10 && reg(f, X(7)) == 0xCAFE);
  CHECK(reg(f, X(12)) == (w->timer_at != 0));
  const uint64_t cycles = fluffy_cycles(f);
  if (w->timer_at != 0) CHECK(reg(f, CSR(kMepc)) == kRam + 8); /* Only after the load. */
  fluffy_close(f);
  return cycles;
}

static void check_wait(void) {
  waiting none = {0}, some = {.wait = 1000};
  const uint64_t expected = waiting_cycles(&none, 0) + 3 * 1000;
  CHECK(waiting_cycles(&some, 0) == expected);
  CHECK(waiting_cycles(&some, 7) == expected); /* In runs that end while it waits. */
  waiting timed = {.wait = 1000, .timer_at = 500};
  waiting_cycles(&timed, 0);
  CHECK(timed.timer_called == 500 && timed.trapped > 1000 && timed.trapped < 1050);
}

static uint32_t left_at[4];
static unsigned left_count;

static void on_stack(fluffy_system* f, uint32_t core, uint32_t pc, void* user) {
  CHECK(core == 0 && user == &left_count);
  if (left_count < 4) left_at[left_count] = pc;
  if (++left_count == 1) OK(fluffy_stack_bounds(f, 0, kRam + 0x700, kRam + 0x7F0));
}

/* The bounds of sp: below them, then above others that the hook sets, and then none. */
static void check_stack(void) {
  static const uint32_t code[] = {
      0xFE010113, /* addi sp,sp,-32 */
      0xFE010113, /* addi sp,sp,-32 */
      0x02010113, /* addi sp,sp,32 */
      0x02010113, /* addi sp,sp,32 */
      0x02010113, /* addi sp,sp,32 */
      0x0000006F, /* j . */
  };
  fluffy_riscv_options riscv = {.size = sizeof riscv, .reset_pc = kRam};
  const fluffy_options options = options_for(&riscv);
  fluffy_system* f = NULL;
  OK(fluffy_open(&options, &f));
  if (f == NULL) return;
  OK(fluffy_mem_map(f, kRam, 0x1000, FLUFFY_PERM_ALL));
  OK(fluffy_mem_write(f, kRam, code, sizeof code));
  OK(fluffy_reg_write(f, 0, X(2), kRam + 0x7E0));
  fluffy_hook hook = 0;
  CHECK(fluffy_hook_stack(f, NULL, NULL, &hook) == FLUFFY_ERROR_ARGUMENT);
  OK(fluffy_hook_stack(f, on_stack, &left_count, &hook));
  CHECK(fluffy_stack_bounds(f, 1, 0, 1) == FLUFFY_ERROR_ARGUMENT);
  CHECK(fluffy_stack_bounds(f, 0, 2, 1) == FLUFFY_ERROR_ARGUMENT);
  OK(fluffy_stack_bounds(f, 0, kRam + 0x7C0, kRam + 0x7E0));
  run(f, 100, 0, kRam + 0x14);
  CHECK(left_count == 2 && left_at[0] == kRam + 4 && left_at[1] == kRam + 0x10);
  OK(fluffy_hook_remove(f, hook));
  fluffy_close(f);
}

/* RV32 functions refuse Arm cores. */
static void check_arm(void) {
  fluffy_options options;
  memset(&options, 0, sizeof options);
  options.size = sizeof options;
  fluffy_system* f = NULL;
  OK(fluffy_open(&options, &f));
  if (f == NULL) return;
  fluffy_hook hook = 0;
  uint32_t value = 0;
  CHECK(fluffy_hook_trap(f, on_trap, NULL, &hook) == FLUFFY_ERROR_UNSUPPORTED);
  CHECK(fluffy_hook_stack(f, on_stack, NULL, &hook) == FLUFFY_ERROR_UNSUPPORTED);
  CHECK(fluffy_stack_bounds(f, 0, 0, 1) == FLUFFY_ERROR_UNSUPPORTED);
  CHECK(fluffy_set_reset_pc(f, 0, 0) == FLUFFY_ERROR_UNSUPPORTED);
  CHECK(fluffy_reg_read(f, 0, X(1), &value) == FLUFFY_ERROR_ARGUMENT);
  CHECK(fluffy_reg_read(f, 0, CSR(kMstatus), &value) == FLUFFY_ERROR_ARGUMENT);
  fluffy_close(f);
}

static void count_trap(fluffy_system* f, const fluffy_trap* trap, void* user) {
  (void)f;
  *(fluffy_trap*)user = *trap;
}

/* A board with two harts, of which the second has a slower clock and is held until released. */
static void check_harts(const char* board_file) {
  fluffy_options options;
  memset(&options, 0, sizeof options);
  options.size = sizeof options;
  options.board_file = board_file;
  fluffy_system* f = NULL;
  OK(fluffy_open(&options, &f));
  if (f == NULL) return;
  static const uint32_t first[] = {0x10500073u, 0xFFDFF06Fu}; /* 1: wfi; j 1b */
  static const uint32_t second[] = {
      0xF1402573u, /* csrr a0, mhartid */
      0x00000073u, /* ecall */
  };
  OK(fluffy_mem_write(f, 0x80000000u, first, sizeof first));
  OK(fluffy_mem_write(f, 0x50000000u, second, sizeof second));
  OK(fluffy_set_reset_pc(f, 0, 0x80000000u));
  CHECK(fluffy_set_reset_pc(f, 2, 0) == FLUFFY_ERROR_ARGUMENT);
  OK(fluffy_reset(f));
  CHECK(run(f, 1000, 0, 0) == FLUFFY_STOP_ASLEEP);

  fluffy_trap trap;
  memset(&trap, 0, sizeof trap);
  fluffy_hook hook = 0;
  OK(fluffy_hook_trap(f, count_trap, &trap, &hook));
  const uint64_t from = fluffy_cycles(f);
  OK(fluffy_core_set_reset(f, 1, 0));
  static const uint32_t handler[] = {0xB0002673u, 0x10500073u}; /* csrr a2, mcycle; wfi */
  OK(fluffy_reg_write(f, 1, FLUFFY_REG_CSR(0x305), 0x50000100u));
  OK(fluffy_mem_write(f, 0x50000100u, handler, sizeof handler));
  CHECK(run(f, 1000, 0, 0) == FLUFFY_STOP_ASLEEP);
  CHECK(trap.core == 1 && trap.cause == 11 && trap.pc == 0x50000004u);
  /* The cycle is one of the system's. Its own counter runs at a quarter of that. */
  CHECK(trap.cycle > from && trap.cycle <= fluffy_cycles(f) && trap.cycle - from <= 32);
  uint32_t value = 0;
  OK(fluffy_reg_read(f, 1, X(10), &value));
  CHECK(value == 1);
  OK(fluffy_reg_read(f, 1, X(12), &value));
  CHECK(value >= 2 && value <= 8);
  OK(fluffy_reg_read(f, 0, X(10), &value));
  CHECK(value == 0);
  OK(fluffy_irq_set(f, 1, 11, 1));
  CHECK(fluffy_irq_set(f, 2, 11, 1) == FLUFFY_ERROR_ARGUMENT);
  OK(fluffy_reg_read(f, 1, FLUFFY_REG_CSR(0x344), &value));
  CHECK(value == 1u << 11);
  OK(fluffy_reg_read(f, 0, FLUFFY_REG_CSR(0x344), &value));
  CHECK(value == 0);
  fluffy_close(f);
}

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  check_options(argv[1]);
  check_hart();
  check_board(argv[1]);
  check_harts(argv[2]);
  check_wait();
  check_stack();
  check_arm();
  if (failures != 0) fprintf(stderr, "%d checks failed\n", failures);
  return failures == 0 ? 0 : 1;
}
