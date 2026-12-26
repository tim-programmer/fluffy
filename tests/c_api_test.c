/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Uses Fluffy through its C interface only: maps memory and callbacks, adds hooks, changes
 * the map during a run, and checks that hooks slow down only what they cover.
 * Usage: c_api_test <board.toml>
 */
#include <fluffy/fluffy.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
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

enum {
  kFlash = 0x00000000u,
  kRam = 0x20000000u,
  kDevice = 0x40000000u,
  kLoop = 0x44u,  /* Reads the device, writes it back, counts in r1 and RAM, ten times. */
  kStore = 0x4Cu, /* str r1, [r3]: the write to RAM. */
  kDone = 0x52u,  /* b . */
  kFault = 0x60u, /* b . */
};

static const uint16_t kProgram[] = {
    0x4808, 0x2100,                                 /* 40: ldr r0, =kDevice; movs r1, #0 */
    0x6802, 0x6042, 0x3101, 0x4B07, 0x6019, 0x290A, /* 44: ldr; str; adds; ldr; str; cmp */
    0xD1F8, 0xE7FE,                                 /* 50: bne 44; b . */
    0,      0,      0,      0,      0,      0,      /* 54 */
    0xE7FE, 0x0000,                                 /* 60: b . */
    0x0000, 0x4000, 0x0000, 0x2000,                 /* 64: the literals */
};

static uint8_t ram[0x1000]; /* Owned here, and mapped into the system. */

typedef struct device {
  uint32_t reads;
  uint32_t last_written;
  int stop_after; /* Reads; 0 for never. */
  int fault_read;
  int fault_write;
  uint32_t wait;
  uint32_t last_read_pc;
  uint32_t last_write_pc;
} device;

static uint32_t device_read(fluffy_system* f, uint32_t offset, uint32_t bytes, void* user) {
  device* d = user;
  CHECK(offset == 0 && bytes == 4);
  OK(fluffy_reg_read(f, 0, FLUFFY_REG_PC, &d->last_read_pc));
  ++d->reads;
  if (d->fault_read) {
    OK(fluffy_mmio_fault(f));
    return 0;
  }
  if (d->wait != 0) OK(fluffy_mmio_wait(f, d->wait));
  if (d->stop_after != 0 && d->reads == (uint32_t)d->stop_after) OK(fluffy_stop(f));
  return 100 + d->reads;
}

static void device_write(fluffy_system* f, uint32_t offset, uint32_t bytes, uint32_t value,
                         void* user) {
  device* d = user;
  CHECK(offset == 4 && bytes == 4);
  OK(fluffy_reg_read(f, 0, FLUFFY_REG_PC, &d->last_write_pc));
  if (d->fault_write) {
    OK(fluffy_mmio_fault(f));
    return;
  }
  d->last_written = value;
}

static fluffy_system* open_system(device* d) {
  fluffy_options options;
  memset(&options, 0, sizeof options);
  options.size = sizeof options;
  options.core_type = FLUFFY_CORTEX_M0PLUS;
  fluffy_system* f = NULL;
  OK(fluffy_open(&options, &f));
  if (f == NULL) exit(1);
  OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
  memset(ram, 0, sizeof ram);
  OK(fluffy_mem_map_ptr(f, kRam, sizeof ram, FLUFFY_PERM_READ | FLUFFY_PERM_WRITE, ram));
  OK(fluffy_mmio_map(f, kDevice, 0x1000, device_read, d, device_write, d));
  OK(fluffy_mem_write(f, kFlash + 0x40, kProgram, sizeof kProgram));
  const uint32_t vectors[4] = {kRam + sizeof ram, 0x41, kFault | 1, kFault | 1};
  OK(fluffy_mem_write(f, kFlash, vectors, sizeof vectors));
  return f;
}

static uint32_t reg(fluffy_system* f, uint32_t number) {
  uint32_t value = 0;
  OK(fluffy_reg_read(f, 0, number, &value));
  return value;
}

static uint32_t run(fluffy_system* f, uint64_t max_cycles, uint64_t max_instructions,
                    int until_done) {
  fluffy_run_options options;
  memset(&options, 0, sizeof options);
  options.size = sizeof options;
  options.max_cycles = max_cycles;
  options.max_instructions = max_instructions;
  if (until_done) {
    options.flags = FLUFFY_RUN_UNTIL;
    options.until = kDone;
  }
  uint32_t reason = 99;
  OK(fluffy_run(f, &options, &reason));
  return reason;
}

static fluffy_stats stats(fluffy_system* f) {
  fluffy_stats s;
  memset(&s, 0, sizeof s);
  s.size = sizeof s;
  OK(fluffy_get_stats(f, &s));
  CHECK(fluffy_cycles(f) == s.cycles);
  return s;
}

static void record_irq_write(fluffy_system* f, uint32_t offset, uint32_t bytes, uint32_t value,
                             void* user) {
  CHECK(offset == 0 && bytes == 4 && value == 1);
  *(uint64_t*)user = stats(f).cycles;
  OK(fluffy_stop(f));
}

/* Enable IRQ0, run a variable number of NOPs and sleep. The elapsed time
 * from a host interrupt to the handler's MMIO write must be independent
 * of the work performed before WFI. */
static void check_sleep_clock(void) {
  const unsigned nop_counts[] = {0, 100, 1000};
  uint64_t first_sleep = 0;
  uint64_t first_latency = 0;
  for (unsigned i = 0; i < sizeof nop_counts / sizeof nop_counts[0]; ++i) {
    fluffy_options options = {0};
    options.size = sizeof options;
    options.core_type = FLUFFY_CORTEX_M0PLUS;
    fluffy_system* f = NULL;
    OK(fluffy_open(&options, &f));
    if (!f) exit(1);
    OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
    OK(fluffy_mem_map(f, kRam, 0x1000, FLUFFY_PERM_ALL));
    uint64_t irq_write = 0;
    OK(fluffy_mmio_map(f, kDevice, 4, NULL, NULL, record_irq_write, &irq_write));
    const uint32_t vectors[17] = {[0] = kRam + 0x1000, [1] = 0x101, [16] = 0x901};
    uint16_t program[1003];
    program[0] = 0x6001; /* str r1, [r0] (NVIC ISER) */
    for (unsigned n = 0; n < nop_counts[i]; ++n) program[1 + n] = 0xBF00;
    program[1 + nop_counts[i]] = 0xBF30; /* wfi */
    program[2 + nop_counts[i]] = 0xE7FE; /* b . */
    const uint16_t handler[] = {0x6011, 0xE7FE}; /* str r1, [r2]; b . */
    OK(fluffy_mem_write(f, kFlash, vectors, sizeof vectors));
    OK(fluffy_mem_write(f, 0x100, program, (nop_counts[i] + 3) * sizeof program[0]));
    OK(fluffy_mem_write(f, 0x900, handler, sizeof handler));
    OK(fluffy_reset(f));
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_R0, 0xE000E100u));
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_R0 + 1, 1));
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_R0 + 2, kDevice));
    CHECK(run(f, 10000, 0, 0) == FLUFFY_STOP_ASLEEP);
    const uint64_t slept = stats(f).cycles;
    CHECK(run(f, 10000, 0, 0) == FLUFFY_STOP_ASLEEP);
    CHECK(stats(f).cycles == slept);
    OK(fluffy_irq_set(f, 0, 0, 1));
    CHECK(run(f, 10000, 0, 0) == FLUFFY_STOP_REQUESTED);
    CHECK(irq_write > slept);
    if (i == 0) {
      first_sleep = slept;
      first_latency = irq_write - slept;
    }
    CHECK(slept == first_sleep + nop_counts[i]);
    CHECK(irq_write - slept == first_latency);
    fluffy_close(f);
  }
}

/* The host's timer: an interrupt raised by it, set in a register's callback `delay` cycles
 * after the access, reaches the handler at the same cycle as one raised between two runs,
 * the first stopped at that access and the second given `delay` cycles. */
typedef struct timed {
  uint32_t reads;
  uint64_t delay; /* From the 20th read. */
  int use_timer;
  int moves; /* The timer is set for later and then cancelled, before it is set for `due`. */
  uint64_t due, called, written;
  uint32_t calls;
} timed;

static void on_timer(fluffy_system* f, void* user) {
  timed* t = user;
  ++t->calls;
  t->called = stats(f).cycles;
  OK(fluffy_irq_set(f, 0, 0, 1));
}

static uint32_t timed_read(fluffy_system* f, uint32_t offset, uint32_t bytes, void* user) {
  timed* t = user;
  (void)offset;
  (void)bytes;
  if (++t->reads != 20) return 0;
  t->due = stats(f).cycles + t->delay;
  if (!t->use_timer) {
    OK(fluffy_stop(f));
    return 0;
  }
  if (t->moves) {
    OK(fluffy_set_timer(f, t->due + 100, on_timer, t));
    OK(fluffy_set_timer(f, 0, NULL, NULL));
  }
  OK(fluffy_set_timer(f, t->due, on_timer, t));
  return 0;
}

static void timed_write(fluffy_system* f, uint32_t offset, uint32_t bytes, uint32_t value,
                        void* user) {
  (void)offset;
  (void)bytes;
  (void)value;
  ((timed*)user)->written = stats(f).cycles;
  OK(fluffy_stop(f));
}

static void set_timer_in_code_hook(fluffy_system* f, uint32_t core, uint32_t address, void* user) {
  (void)core;
  (void)address;
  *(int*)user = fluffy_set_timer(f, 0, on_timer, NULL);
}

static fluffy_stats run_timed(timed* t) {
  fluffy_options options = {0};
  options.size = sizeof options;
  options.core_type = FLUFFY_CORTEX_M0PLUS;
  fluffy_system* f = NULL;
  OK(fluffy_open(&options, &f));
  if (!f) exit(1);
  OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
  OK(fluffy_mem_map(f, kRam, 0x1000, FLUFFY_PERM_ALL));
  OK(fluffy_mmio_map(f, kDevice, 0x1000, timed_read, t, timed_write, t));
  const uint32_t vectors[17] = {[0] = kRam + 0x1000, [1] = 0x101, [16] = 0x901};
  /* str r1,[r0] (NVIC ISER); loop: ldr r3,[r2]; adds r4,#1; push {r3-r6}; adds r4,#1;
   * pop {r3-r6}; adds r4,#1; b loop */
  const uint16_t program[] = {0x6001, 0x6813, 0x3401, 0xB478, 0x3401, 0xBC78, 0x3401, 0xE7F8};
  const uint16_t handler[] = {0x6011, 0xE7FE}; /* str r1,[r2]; b . */
  OK(fluffy_mem_write(f, kFlash, vectors, sizeof vectors));
  OK(fluffy_mem_write(f, 0x100, program, sizeof program));
  OK(fluffy_mem_write(f, 0x900, handler, sizeof handler));
  OK(fluffy_reset(f));
  OK(fluffy_reg_write(f, 0, FLUFFY_REG_R0, 0xE000E100u));
  OK(fluffy_reg_write(f, 0, FLUFFY_REG_R0 + 1, 1));
  OK(fluffy_reg_write(f, 0, FLUFFY_REG_R0 + 2, kDevice));
  CHECK(run(f, 10000, 0, 0) == FLUFFY_STOP_REQUESTED);
  if (!t->use_timer) {
    if (t->delay != 0) CHECK(run(f, t->delay, 0, 0) == FLUFFY_STOP_CYCLES);
    CHECK(stats(f).cycles == t->due);
    OK(fluffy_irq_set(f, 0, 0, 1));
    CHECK(run(f, 10000, 0, 0) == FLUFFY_STOP_REQUESTED);
  }
  const fluffy_stats s = stats(f);
  fluffy_close(f);
  return s;
}

static void check_timer(void) {
  for (uint64_t delay = 0; delay < 60; ++delay) {
    timed between = {.delay = delay};
    const fluffy_stats expected = run_timed(&between);
    for (int moves = 0; moves < 2; ++moves) {
      timed t = {.delay = delay, .use_timer = 1, .moves = moves};
      const fluffy_stats s = run_timed(&t);
      CHECK(t.calls == 1 && t.called == t.due && t.due == between.due);
      CHECK(t.written == between.written && t.reads == between.reads);
      CHECK(s.cycles == expected.cycles && s.instructions == expected.instructions);
    }
  }

  /* Between runs, and past a reset. */
  device d = {0};
  fluffy_system* f = open_system(&d);
  timed t = {0};
  OK(fluffy_mem_write(f, kFlash + 0x40, (const uint16_t[]){0xE7FE, 0xBF30}, 4)); /* b .; wfi */
  OK(fluffy_reset(f));
  const uint64_t due = stats(f).cycles + 500;
  OK(fluffy_set_timer(f, due, on_timer, &t));
  CHECK(run(f, 100, 0, 0) == FLUFFY_STOP_CYCLES && t.calls == 0);
  OK(fluffy_reset(f));
  CHECK(run(f, 10000, 0, 0) == FLUFFY_STOP_CYCLES);
  CHECK(t.calls == 1 && t.called == due);
  /* Set for a cycle that has passed, it is called at once; cancelled, never. */
  const uint64_t now = stats(f).cycles;
  OK(fluffy_set_timer(f, 1, on_timer, &t));
  CHECK(run(f, 100, 0, 0) == FLUFFY_STOP_CYCLES && t.calls == 2 && t.called == now);
  OK(fluffy_set_timer(f, now + 150, on_timer, &t));
  OK(fluffy_set_timer(f, 0, NULL, NULL));
  CHECK(run(f, 1000, 0, 0) == FLUFFY_STOP_CYCLES && t.calls == 2);
  /* It does not keep a run going when the core is asleep, and stays set. */
  OK(fluffy_reg_write(f, 0, FLUFFY_REG_PC, kFlash + 0x42));
  const uint64_t later = stats(f).cycles + 500;
  OK(fluffy_set_timer(f, later, on_timer, &t));
  CHECK(run(f, 10000, 0, 0) == FLUFFY_STOP_ASLEEP);
  CHECK(t.calls == 2 && stats(f).cycles < later);
  OK(fluffy_reset(f)); /* Which wakes it, to run again. */
  CHECK(run(f, 10000, 0, 0) == FLUFFY_STOP_CYCLES && t.calls == 3 && t.called == later);
  /* Not where a core may be past the cycle. */
  int in_hook = FLUFFY_OK;
  fluffy_hook hook = 0;
  OK(fluffy_hook_code(f, kFlash + 0x40, kFlash + 0x42, set_timer_in_code_hook, &in_hook, &hook));
  OK(fluffy_reset(f));
  run(f, 100, 0, 0);
  CHECK(in_hook == FLUFFY_ERROR_STATE && t.calls == 3);
  fluffy_close(f);
}

/* Registers in the private space that Fluffy has no model of are the host's, and one that it
 * has can be written from outside. */
typedef struct private_log {
  uint32_t kept, reads, writes, last_address, last_bytes, last_value;
} private_log;

static void on_private(fluffy_system* f, fluffy_access* access, void* user) {
  private_log* log = user;
  (void)f;
  CHECK(access->core == 0 && access->fault == 0 && access->pc != 0);
  if (access->kind == FLUFFY_ACCESS_READ) {
    ++log->reads;
    CHECK(access->bytes == 4 && access->value == 0);
    access->value = log->kept;
  } else {
    ++log->writes;
    log->last_address = access->address;
    log->last_bytes = access->bytes;
    log->last_value = access->value;
    if (access->bytes == 4) log->kept = access->value;
  }
}

/* Secure state's view of the Non-secure registers, from outside. */
static void check_non_secure_alias(void) {
  fluffy_options options = {0};
  options.size = sizeof options;
  options.core_type = FLUFFY_CORTEX_M33;
  options.features = FLUFFY_FEATURE_TRUSTZONE;
  fluffy_system* f = NULL;
  OK(fluffy_open(&options, &f));
  if (!f) exit(1);
  private_log log = {0};
  OK(fluffy_on_unmodelled_system_register(f, on_private, &log));
  uint32_t value = 1;
  OK(fluffy_sysreg_write(f, 0, 0xE002E014u, 1234)); /* SysTick's reload value */
  OK(fluffy_sysreg_read(f, 0, 0xE002E014u, &value));
  CHECK(value == 1234);
  OK(fluffy_sysreg_read(f, 0, 0xE000E014u, &value));
  CHECK(value == 0);
  OK(fluffy_sysreg_read(f, 0, 0xE002E0F0u, &value)); /* Nothing's. */
  CHECK(value == 0 && log.reads == 0 && log.writes == 0);
  fluffy_close(f);
}

static void check_private_registers(uint32_t core) {
  fluffy_options options = {0};
  options.size = sizeof options;
  options.core_type = core;
  if (core == FLUFFY_CORTEX_M4) options.features = FLUFFY_FEATURE_DSP;
  fluffy_system* f = NULL;
  OK(fluffy_open(&options, &f));
  if (!f) exit(1);
  OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
  OK(fluffy_mem_map(f, kRam, 0x1000, FLUFFY_PERM_ALL));
  const uint32_t vectors[2] = {kRam + 0x1000, 0x101};
  /* str r1,[r0]; ldr r2,[r0]; ldr r3,[r0,#4]; strb r1,[r0,#1] or nop; ldr r4,[r5]; str r1,[r5];
   * b . : r0 the TPIU's ACPR, r5 CPUID, which is Fluffy's. */
  const uint16_t program[] = {0x6001, 0x6802, 0x6843, core == FLUFFY_CORTEX_M4 ? 0x7041 : 0xBF00,
                              0x682C, 0x6029, 0xE7FE};
  OK(fluffy_mem_write(f, kFlash, vectors, sizeof vectors));
  OK(fluffy_mem_write(f, 0x100, program, sizeof program));
  for (int with = 0; with < 2; ++with) {
    private_log log = {0};
    OK(fluffy_on_unmodelled_system_register(f, with ? on_private : NULL, &log));
    OK(fluffy_reset(f));
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_R0, 0xE0040010u));
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_R0 + 1, 0x12345678u));
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_R0 + 5, 0xE000ED00u));
    CHECK(run(f, 200, 0, 0) == FLUFFY_STOP_CYCLES);
    CHECK(reg(f, FLUFFY_REG_R0 + 2) == (with ? 0x12345678u : 0));
    CHECK(reg(f, FLUFFY_REG_R0 + 3) == (with ? 0x12345678u : 0));
    CHECK(reg(f, FLUFFY_REG_R0 + 4) != 0);
    CHECK(log.reads == (with ? 2u : 0u));
    CHECK(log.writes == (with ? (core == FLUFFY_CORTEX_M4 ? 2u : 1u) : 0u));
    if (with && core == FLUFFY_CORTEX_M4)
      CHECK(log.last_address == 0xE0040011u && log.last_bytes == 1 && log.last_value == 0x78);
    uint32_t value = 1;
    OK(fluffy_sysreg_read(f, 0, 0xE0040010u, &value));
    CHECK(value == 0 && log.reads == (with ? 2u : 0u));
  }
  /* SysTick, from outside: it counts to zero, which its flag tells. */
  uint32_t value = 0;
  OK(fluffy_sysreg_write(f, 0, 0xE000E014u, 999));
  OK(fluffy_sysreg_write(f, 0, 0xE000E018u, 0));
  OK(fluffy_sysreg_write(f, 0, 0xE000E010u, 5));
  run(f, 900, 0, 0);
  OK(fluffy_sysreg_read(f, 0, 0xE000E010u, &value));
  CHECK(value == 5);
  run(f, 200, 0, 0);
  OK(fluffy_sysreg_read(f, 0, 0xE000E010u, &value));
  CHECK(value == 0x10005u);
  CHECK(fluffy_sysreg_write(f, 0, 0xE000E011u, 0) == FLUFFY_ERROR_ARGUMENT);
  CHECK(fluffy_sysreg_write(f, 0, 0x20000000u, 0) == FLUFFY_ERROR_ARGUMENT);
  CHECK(fluffy_sysreg_write(f, 1, 0xE000E010u, 0) == FLUFFY_ERROR_ARGUMENT);
  fluffy_close(f);
}

/* --- Hooks --- */

typedef struct counts {
  unsigned code;
  unsigned reads;
  unsigned writes;
  unsigned exceptions;
  uint32_t last_exception;
  unsigned problems;
  fluffy_hook self;
} counts;

static void count_code(fluffy_system* f, uint32_t core, uint32_t address, void* user) {
  counts* c = user;
  (void)f;
  CHECK(core == 0 && address == kLoop);
  ++c->code;
}

static void remove_after_three(fluffy_system* f, uint32_t core, uint32_t address, void* user) {
  counts* c = user;
  (void)core;
  (void)address;
  if (++c->code == 3) OK(fluffy_hook_remove(f, c->self));
}

static void count_access(fluffy_system* f, const fluffy_access* access, void* user) {
  counts* c = user;
  (void)f;
  CHECK(access->size >= sizeof(fluffy_access));
  if (access->kind == FLUFFY_ACCESS_WRITE) {
    ++c->writes;
    CHECK(access->address == kRam && access->value == c->writes);
    CHECK(access->pc == kStore);
  } else {
    ++c->reads;
  }
}

static void count_exception(fluffy_system* f, uint32_t core, uint32_t number, void* user) {
  counts* c = user;
  (void)f;
  (void)core;
  ++c->exceptions;
  c->last_exception = number;
}

/* Maps the RAM back in, and asks for the access to be tried again. */
static int map_on_demand(fluffy_system* f, const fluffy_problem* problem, void* user) {
  counts* c = user;
  ++c->problems;
  CHECK(problem->kind == FLUFFY_PROBLEM_UNMAPPED);
  CHECK(problem->access == FLUFFY_ACCESS_WRITE && problem->address == kRam);
  CHECK(problem->value == 1);
  CHECK(problem->pc == kStore);
  OK(fluffy_mem_map_ptr(f, kRam, sizeof ram, FLUFFY_PERM_READ | FLUFFY_PERM_WRITE, ram));
  return FLUFFY_RESOLVE_RETRY;
}

static int ignore(fluffy_system* f, const fluffy_problem* problem, void* user) {
  counts* c = user;
  (void)f;
  ++c->problems;
  CHECK(problem->kind == FLUFFY_PROBLEM_FORBIDDEN);
  return FLUFFY_RESOLVE_IGNORE;
}

/* Coprocessor 1: MRC reads 0x1234 and MCR keeps what it writes. Coprocessor 2's custom
 * instruction CX2 gives n + imm, holding the core 3 cycles more. */
typedef struct coprocessor_seen {
  uint32_t calls;
  uint32_t written;
  uint32_t flags;
} coprocessor_seen;

static int coprocessor_one(void* user, fluffy_coprocessor_call* call) {
  coprocessor_seen* seen = user;
  ++seen->calls;
  seen->flags = call->flags;
  CHECK(call->size >= sizeof(fluffy_coprocessor_call) && call->coprocessor == 1);
  if (call->kind == FLUFFY_CP_MCR) {
    CHECK(call->opc1 == 2 && call->crn == 3 && call->crm == 4 && call->opc2 == 1);
    seen->written = (uint32_t)call->n;
    return FLUFFY_OK;
  }
  if (call->kind == FLUFFY_CP_MRC) {
    call->d = 0x1234;
    return FLUFFY_OK;
  }
  return 1; /* Anything else is undefined. */
}

static int coprocessor_two(void* user, fluffy_coprocessor_call* call) {
  coprocessor_seen* seen = user;
  ++seen->calls;
  CHECK(call->kind == FLUFFY_CP_CX2 && call->coprocessor == 2);
  call->d = call->n + call->imm;
  call->stall = 3;
  return FLUFFY_OK;
}

static int leave(fluffy_system* f, const fluffy_problem* problem, void* user) {
  (void)f;
  (void)problem;
  ++((counts*)user)->problems;
  return FLUFFY_RESOLVE_DEFAULT;
}

typedef struct reset_log {
  unsigned count;
  uint32_t core;
  uint32_t cause;
  uint32_t pc;
  uint32_t reg_pc;
  uint32_t reg_r4;
  uint64_t cycle;
} reset_log;

static void record_reset(fluffy_system* f, const fluffy_reset_request* req, void* user) {
  reset_log* log = user;
  CHECK(req->size >= sizeof(fluffy_reset_request));
  ++log->count;
  log->core = req->core;
  log->cause = req->cause;
  log->pc = req->pc;
  log->cycle = req->cycle;
  OK(fluffy_reg_read(f, req->core, FLUFFY_REG_PC, &log->reg_pc));
  OK(fluffy_reg_read(f, req->core, 4, &log->reg_r4));
}

typedef struct fault_log {
  unsigned count;
  uint32_t core;
  uint32_t cause;
  uint32_t address;
  uint32_t pc;
  uint32_t reg_pc;
  uint32_t reg_xpsr;
  uint64_t cycle;
  int stop_on_fault;
} fault_log;

static void record_fault(fluffy_system* f, const fluffy_fault* fault, void* user) {
  fault_log* log = user;
  CHECK(fault->size >= sizeof(fluffy_fault));
  ++log->count;
  log->core = fault->core;
  log->cause = fault->cause;
  log->address = fault->address;
  log->pc = fault->pc;
  log->cycle = fault->cycle;
  OK(fluffy_reg_read(f, fault->core, FLUFFY_REG_PC, &log->reg_pc));
  OK(fluffy_reg_read(f, fault->core, FLUFFY_REG_XPSR, &log->reg_xpsr));
  if (log->stop_on_fault) OK(fluffy_stop(f));
}

typedef struct sys_access_log {
  unsigned count;
  uint32_t kind;
  uint32_t address;
  uint32_t bytes;
  uint32_t value;
  uint32_t pc;
  uint64_t cycle;
} sys_access_log;

static void record_sys_access(fluffy_system* f, const fluffy_access* access, void* user) {
  sys_access_log* log = user;
  (void)f;
  ++log->count;
  log->kind = access->kind;
  log->address = access->address;
  log->bytes = access->bytes;
  log->value = access->value;
  log->pc = access->pc;
  log->cycle = access->cycle;
}

typedef struct stale_log {
  unsigned count;
  uint32_t kind[4];
  uint32_t address[4];
  uint32_t pc[4];
  int named;
  int ours;
} stale_log;

static void record_stale(fluffy_system* f, const fluffy_stale_data* stale, void* user) {
  stale_log* log = user;
  (void)f;
  if (log->count < 4) {
    log->kind[log->count] = stale->kind;
    log->address[log->count] = stale->address;
    log->pc[log->count] = stale->pc;
  }
  ++log->count;
  log->named += strcmp(stale->other, "dma1 stream 0") == 0 && stale->cycle != 0;
  log->ours += strcmp(stale->other, "ours") == 0;
}

int main(int argc, char** argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: c_api_test <board.toml> <dma-board.toml>\n");
    return 2;
  }
  CHECK(fluffy_version() >= FLUFFY_API_VERSION);
  check_sleep_clock();
  check_timer();
  check_private_registers(FLUFFY_CORTEX_M0PLUS);
  check_private_registers(FLUFFY_CORTEX_M4);
  check_non_secure_alias();

  /* A caller built with a shorter options record cannot set later fields. */
  {
    fluffy_system* f = NULL;
    fluffy_options options = {0};
    options.size = offsetof(fluffy_options, features);
    options.core_type = FLUFFY_CORTEX_M0PLUS;
    options.features = FLUFFY_FEATURE_FPU;
    OK(fluffy_open(&options, &f));
    if (f) fluffy_close(f);
  }

  {
    fluffy_system* f = NULL;
    fluffy_options options = {0};
    options.size = sizeof options;
    options.core_type = FLUFFY_CORTEX_M7;
    OK(fluffy_open(&options, &f));
    if (f) fluffy_close(f);
  }

  /* Errors are codes, with a message. */
  {
    fluffy_system* f = (fluffy_system*)1;
    CHECK(fluffy_open(NULL, &f) == FLUFFY_ERROR_ARGUMENT && f == NULL);
    char message[128] = "";
    fluffy_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.core_type = FLUFFY_CORTEX_M0PLUS;
    options.features = FLUFFY_FEATURE_FPU;
    options.message = message;
    options.message_size = sizeof message;
    CHECK(fluffy_open(&options, &f) == FLUFFY_ERROR_UNSUPPORTED);
    CHECK(strstr(message, "Cortex-M0+") != NULL);
    options.features = 0;
    options.board_file = "/nonexistent/board.toml";
    CHECK(fluffy_open(&options, &f) == FLUFFY_ERROR_BOARD);
    CHECK(strstr(message, "cannot read") != NULL);
    CHECK(strcmp(fluffy_error_string(FLUFFY_ERROR_STATE), "not allowed now") == 0);
  }

  /* A Cortex-M4, running Thumb-2. */
  {
    fluffy_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.core_type = FLUFFY_CORTEX_M4;
    options.features = FLUFFY_FEATURE_MPU | FLUFFY_FEATURE_FPU;
    fluffy_system* f = NULL;
    OK(fluffy_open(&options, &f));
    OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
    /* movw r0, #0x1234; movt r0, #0x5678; rbit r1, r0; b . */
    const uint16_t program[] = {0xF241, 0x2034, 0xF2C5, 0x6078, 0xFA90, 0xF1A0, 0xE7FE};
    OK(fluffy_mem_write(f, kFlash + 0x40, program, sizeof program));
    const uint32_t vectors[2] = {kRam, 0x41};
    OK(fluffy_mem_write(f, kFlash, vectors, sizeof vectors));
    OK(fluffy_reset(f));
    run(f, 0, 3, 0);
    CHECK(reg(f, 0) == 0x56781234u);
    CHECK(reg(f, 1) == 0x2C481E6Au);
    /* The floating-point registers, as raw bits. FPSCR keeps only what it has. */
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_S0 + 31, 0x3F800000u));
    CHECK(reg(f, FLUFFY_REG_S0 + 31) == 0x3F800000u);
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_FPSCR, 0xFFFFFFFFu));
    CHECK(reg(f, FLUFFY_REG_FPSCR) == 0xF7C0009Fu);
    CHECK(fluffy_reg_write(f, 0, FLUFFY_REG_FPSCR + 1, 0) == FLUFFY_ERROR_ARGUMENT);
    fluffy_close(f);
  }

  /* The count of instructions run as translated blocks, in a loop that can be translated. */
  {
    fluffy_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.core_type = FLUFFY_CORTEX_M0PLUS;
    fluffy_system* f = NULL;
    OK(fluffy_open(&options, &f));
    OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
    /* movs r0, #0; loop: adds r0, #1; adds r1, r0; b loop */
    const uint16_t program[] = {0x2000, 0x3001, 0x1809, 0xE7FC};
    OK(fluffy_mem_write(f, kFlash + 0x40, program, sizeof program));
    const uint32_t vectors[2] = {kRam, 0x41};
    OK(fluffy_mem_write(f, kFlash, vectors, sizeof vectors));
    OK(fluffy_reset(f));
    CHECK(run(f, 1000, 0, 0) == FLUFFY_STOP_CYCLES);
    const fluffy_stats all = stats(f);
    CHECK(all.instructions > 600);
/* Not defined outside of Fluffy's own build, which does not know how the library was made. */
#if defined FLUFFY_DBT && FLUFFY_DBT
    CHECK(all.translated_instructions > 500 && all.translated_instructions < all.instructions);
#elif defined FLUFFY_DBT
    CHECK(all.translated_instructions == 0);
#endif
    /* A caller built before the count was added gets the fields it has. */
    fluffy_stats old;
    memset(&old, 0xAA, sizeof old);
    old.size = (uint32_t)offsetof(fluffy_stats, translated_instructions);
    OK(fluffy_get_stats(f, &old));
    CHECK(old.instructions == all.instructions && old.bus_accesses == all.bus_accesses);
    CHECK(old.translated_instructions == 0xAAAAAAAAAAAAAAAAu);
    fluffy_close(f);
  }

  /* Memory, callbacks, and starting from the vector table. */
  {
    device d = {0};
    fluffy_system* f = open_system(&d);
    CHECK(fluffy_mem_map(f, kRam + 0x800, 0x100, FLUFFY_PERM_ALL) == FLUFFY_ERROR_ARGUMENT);
    CHECK(strstr(fluffy_message(f), "overlaps") != NULL);
    CHECK(fluffy_mem_map(f, 0x30000002u, 0x100, FLUFFY_PERM_ALL) == FLUFFY_ERROR_ARGUMENT);
    uint32_t word = 0;
    CHECK(fluffy_mem_read(f, kDevice, &word, 4) == FLUFFY_ERROR_UNMAPPED);
    CHECK(fluffy_mem_read(f, 0x50000000u, &word, 4) == FLUFFY_ERROR_UNMAPPED);

    CHECK(run(f, 0, 0, 1) == FLUFFY_STOP_UNTIL);
    CHECK(reg(f, FLUFFY_REG_PC) == kDone);
    CHECK(reg(f, 1) == 10);
    CHECK(reg(f, FLUFFY_REG_SP) == kRam + sizeof ram);
    CHECK(d.reads == 10 && d.last_written == 110);
    CHECK(d.last_read_pc == kLoop && d.last_write_pc == kLoop + 2);
    CHECK(fluffy_mmio_fault(f) == FLUFFY_ERROR_STATE);
    uint32_t stored = 0;
    memcpy(&stored, ram, 4);
    CHECK(stored == 10); /* Host memory is shared. */
    OK(fluffy_mem_read(f, kRam, &word, 4));
    CHECK(word == 10);

    /* Limits. */
    CHECK(run(f, 1000, 0, 0) == FLUFFY_STOP_CYCLES);
    const fluffy_stats before = stats(f);
    CHECK(run(f, 0, 5, 0) == FLUFFY_STOP_INSTRUCTIONS);
    CHECK(stats(f).instructions == before.instructions + 5);
    fluffy_run_options timed;
    memset(&timed, 0, sizeof timed);
    timed.size = sizeof timed;
    timed.max_host_ns = 20 * 1000 * 1000;
    uint32_t reason = 0;
    OK(fluffy_run(f, &timed, &reason));
    CHECK(reason == FLUFFY_STOP_HOST_TIME);

    /* A callback can stop the run. */
    OK(fluffy_reset(f));
    d.reads = 0;
    d.stop_after = 4;
    CHECK(run(f, 0, 0, 1) == FLUFFY_STOP_REQUESTED);
    CHECK(d.reads == 4);
    fluffy_close(f);
  }

  /* Unicorn-style: start where the host says, not where the vector table says. */
  {
    device d = {0};
    fluffy_system* f = open_system(&d);
    CHECK(fluffy_reg_write(f, 0, FLUFFY_REG_S0, 0) == FLUFFY_ERROR_ARGUMENT); /* No FPU. */
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_SP, kRam + 0x800));
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_PC, 0x48)); /* Skips the setup: r0 is still 0. */
    OK(fluffy_reg_write(f, 0, 0, kDevice));
    OK(fluffy_reg_write(f, 0, 1, 7));
    CHECK(run(f, 0, 0, 1) == FLUFFY_STOP_UNTIL);
    CHECK(reg(f, 1) == 10 && reg(f, FLUFFY_REG_SP) == kRam + 0x800);
    CHECK(d.reads == 2); /* The first read was skipped. */
    fluffy_close(f);
  }

  /* Hooks see what they cover, without changing timing or the speed of anything else. */
  {
    device d = {0};
    fluffy_system* f = open_system(&d);
    CHECK(run(f, 0, 0, 1) == FLUFFY_STOP_UNTIL);
    const fluffy_stats plain = stats(f);
    fluffy_close(f);

    counts c = {0};
    fluffy_hook code, access, elsewhere, exception;
    f = open_system(&d);
    OK(fluffy_hook_code(f, kLoop, kLoop + 2, count_code, &c, &code));
    OK(fluffy_hook_access(f, FLUFFY_ACCESS_READ | FLUFFY_ACCESS_WRITE, kRam, kRam + 4, count_access,
                          &c, &access));
    OK(fluffy_hook_exception(f, count_exception, &c, &exception));
    CHECK(run(f, 0, 0, 1) == FLUFFY_STOP_UNTIL);
    const fluffy_stats hooked = stats(f);
    CHECK(c.code == 10 && c.writes == 10 && c.reads == 0 && c.exceptions == 0);
    CHECK(hooked.cycles == plain.cycles && hooked.instructions == plain.instructions);
    /* Each hooked RAM write goes over the bus; nothing else does. */
    CHECK(hooked.bus_accesses == plain.bus_accesses + 10);
    OK(fluffy_hook_remove(f, code));
    OK(fluffy_hook_remove(f, access));
    CHECK(fluffy_hook_remove(f, access) == FLUFFY_ERROR_NOT_FOUND);
    fluffy_close(f);

    /* A hook on addresses that are not used costs nothing. */
    f = open_system(&d);
    OK(fluffy_hook_access(f, FLUFFY_ACCESS_READ | FLUFFY_ACCESS_WRITE, kRam + 0x800, kRam + 0x900,
                          count_access, &c, &elsewhere));
    OK(fluffy_hook_code(f, kFault, kFault + 2, count_code, &c, &code));
    CHECK(run(f, 0, 0, 1) == FLUFFY_STOP_UNTIL);
    const fluffy_stats unused = stats(f);
    CHECK(unused.bus_accesses == plain.bus_accesses && unused.cycles == plain.cycles);
    fluffy_close(f);

    /* A hook can remove itself. */
    memset(&c, 0, sizeof c);
    f = open_system(&d);
    OK(fluffy_hook_code(f, kLoop, kLoop + 2, remove_after_three, &c, &c.self));
    CHECK(run(f, 0, 0, 1) == FLUFFY_STOP_UNTIL);
    CHECK(c.code == 3);
    fluffy_close(f);
  }

  /* Problems, and changes to the map during a run. */
  {
    device d = {0};
    counts c = {0};
    fluffy_hook hook, exception;
    fluffy_system* f = open_system(&d);
    OK(fluffy_mem_unmap(f, kRam, sizeof ram));
    OK(fluffy_hook_problem(f, map_on_demand, &c, &hook));
    CHECK(run(f, 0, 0, 1) == FLUFFY_STOP_UNTIL);
    CHECK(c.problems == 1 && reg(f, 1) == 10 && ram[0] == 10);
    OK(fluffy_hook_remove(f, hook));
    fluffy_close(f);

    /* Writes that the permissions forbid can be ignored... */
    memset(&c, 0, sizeof c);
    f = open_system(&d);
    OK(fluffy_mem_protect(f, kRam, sizeof ram, FLUFFY_PERM_READ));
    OK(fluffy_hook_problem(f, ignore, &c, &hook));
    CHECK(run(f, 0, 0, 1) == FLUFFY_STOP_UNTIL);
    CHECK(c.problems == 10 && ram[0] == 0);
    fluffy_close(f);

    /* ...or left to fault. Only the first word is protected, so that the stack is not. */
    memset(&c, 0, sizeof c);
    f = open_system(&d);
    OK(fluffy_mem_protect(f, kRam, 4, FLUFFY_PERM_READ));
    OK(fluffy_hook_problem(f, leave, &c, &hook));
    OK(fluffy_hook_exception(f, count_exception, &c, &exception));
    CHECK(run(f, 100000, 0, 0) == FLUFFY_STOP_CYCLES);
    CHECK(c.problems == 1 && c.exceptions == 1 && c.last_exception == 3);
    CHECK(reg(f, FLUFFY_REG_PC) == kFault);
    fluffy_close(f);
  }

  /* A Cortex-M33 with TrustZone, a coprocessor, custom instructions and an IDAU region. */
  {
    static const uint16_t program[] = {
        0xF64E, 0x5088, 0xF2CE, 0x0000, /* movw r0, #0xED88; movt r0, #0xE000: CPACR */
        0x213C, 0x6001,                 /* movs r1, #0x3C; str r1, [r0]: coprocessors 1, 2 */
        0xF3BF, 0x8F4F, 0xF3BF, 0x8F6F, /* dsb; isb */
        0x2205,                         /* movs r2, #5 */
        0xEE43, 0x2134,                 /* mcr p1, 2, r2, c3, c4, 1 */
        0xEE10, 0x3110,                 /* mrc p1, 0, r3, c0, c0, 0 */
        0xEE42, 0x4209,                 /* cx2 p2, r4, r2, #9 */
        0xF240, 0x0600, 0xF2C1, 0x0600, /* movw r6, #0; movt r6, #0x1000 */
        0xE846, 0xF500,                 /* tt r5, r6 */
        0xE7FE,                         /* b . */
    };
    const uint32_t end = 0x40 + sizeof program - 2;
    const fluffy_idau_region idau = {.base = 0x10000000u,
                                     .size = 0x10000000u,
                                     .security = FLUFFY_SECURE,
                                     .region = 5};
    fluffy_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.core_type = FLUFFY_CORTEX_M33;
    options.coprocessors = 1u << 1;
    options.custom_instructions = 1u << 2;
    options.idau = &idau;
    options.idau_count = 1;
    fluffy_system* f = NULL;
    /* An IDAU needs TrustZone. */
    CHECK(fluffy_open(&options, &f) == FLUFFY_ERROR_ARGUMENT && f == NULL);
    options.features = FLUFFY_FEATURE_TRUSTZONE;
    OK(fluffy_open(&options, &f));
    if (f == NULL) exit(1);
    OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
    memset(ram, 0, sizeof ram);
    OK(fluffy_mem_map_ptr(f, kRam, sizeof ram, FLUFFY_PERM_READ | FLUFFY_PERM_WRITE, ram));
    OK(fluffy_mem_write(f, kFlash + 0x40, program, sizeof program));
    const uint32_t vectors[2] = {kRam + sizeof ram, 0x41};
    OK(fluffy_mem_write(f, kFlash, vectors, sizeof vectors));
    coprocessor_seen one, two;
    memset(&one, 0, sizeof one);
    memset(&two, 0, sizeof two);
    /* Coprocessor 3 is not the core's, and there is no core 1. */
    CHECK(fluffy_coprocessor_attach(f, 0, 3, coprocessor_one, &one) == FLUFFY_ERROR_ARGUMENT);
    CHECK(fluffy_coprocessor_attach(f, 1, 1, coprocessor_one, &one) == FLUFFY_ERROR_ARGUMENT);
    OK(fluffy_coprocessor_attach(f, 0, 1, coprocessor_one, &one));
    OK(fluffy_coprocessor_attach(f, 0, 2, coprocessor_two, &two));
    OK(fluffy_reset(f));
    fluffy_run_options run_options;
    memset(&run_options, 0, sizeof run_options);
    run_options.size = sizeof run_options;
    run_options.max_cycles = 10000;
    run_options.flags = FLUFFY_RUN_UNTIL;
    run_options.until = end;
    uint32_t reason = 99;
    OK(fluffy_run(f, &run_options, &reason));
    CHECK(reason == FLUFFY_STOP_UNTIL);
    CHECK(one.calls == 2 && one.written == 5);
    CHECK((one.flags & (FLUFFY_CP_SECURE | FLUFFY_CP_PRIVILEGED)) ==
          (FLUFFY_CP_SECURE | FLUFFY_CP_PRIVILEGED));
    CHECK(reg(f, 3) == 0x1234 && two.calls == 1 && reg(f, 4) == 14);
    /* TT: IREGION 5, IRVALID and S. */
    CHECK((reg(f, 5) >> 24) == 5 && (reg(f, 5) & (3u << 22)) == (3u << 22));
    fluffy_close(f);
  }

  /* A board file. */
  {
    fluffy_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.board_file = argv[1];
    fluffy_system* f = NULL;
    OK(fluffy_open(&options, &f));
    if (f != NULL) {
      uint32_t word = 0;
      OK(fluffy_mem_read(f, 0x100, &word, 4));
      CHECK(word == 0xFFFFFFFFu); /* Erased flash. */
      OK(fluffy_note_dma(f, 0, 4, 1, "ours")); /* No caches. */
      CHECK(fluffy_dma_request(f, 9, 1) == FLUFFY_ERROR_ARGUMENT);
      fluffy_close(f);
    }
  }

  /* Version 5: a data cache that is not maintained around DMA. */
  {
    fluffy_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.board_file = argv[2];
    fluffy_system* f = NULL;
    OK(fluffy_open(&options, &f));
    /* 0x100: turns the data cache on. 0x112: stores to 0x24000400. 0x122: loads from 0x24000420.
     * Has DMA1 copy the first to the second, waits, and 0x132: loads that again. 0x134: b . */
    static const uint16_t program[] = {0x480D, 0x6801, 0xF441, 0x3180, 0x6001, 0xF3BF, 0x8F4F,
                                       0xF3BF, 0x8F6F, 0x4C0A, 0x6024, 0x480A, 0x2101, 0x6141,
                                       0x6184, 0xF104, 0x0520, 0x682A, 0x61C5, 0xF245, 0x6181,
                                       0x6101, 0x6901, 0x07C9, 0xD1FC, 0x682A, 0xE7FE, 0x0000,
                                       0xED14, 0xE000, 0x0400, 0x2400, 0x0000, 0x4002};
    const uint32_t vectors[2] = {0x20020000u, 0x24000101u};
    OK(fluffy_mem_write(f, 0x24000000u, vectors, sizeof vectors));
    OK(fluffy_mem_write(f, 0x24000100u, program, sizeof program));
    stale_log slog;
    fluffy_hook shook = 0;
    CHECK(fluffy_hook_stale_data(f, NULL, NULL, &shook) == FLUFFY_ERROR_ARGUMENT);
    OK(fluffy_hook_stale_data(f, record_stale, &slog, &shook));
    memset(&slog, 0, sizeof slog);
    OK(fluffy_reset(f));
    CHECK(run(f, 5000, 0, 0) == FLUFFY_STOP_CYCLES);
    CHECK(reg(f, 2) == 0x24000400u); /* The right data all the same. */
    CHECK(slog.count == 2 && slog.named == 2);
    CHECK(slog.kind[0] == FLUFFY_STALE_OTHER_READS && slog.address[0] == 0x24000400u &&
          slog.pc[0] == 0x24000114u);
    CHECK(slog.kind[1] == FLUFFY_STALE_CORE_READS && slog.address[1] == 0x24000420u &&
          slog.pc[1] == 0x24000132u);
    /* The host's own DMA. The core's word at 0x24000400 is still in its cache. */
    OK(fluffy_note_dma(f, 0x24000420u, 32, 0, "ours"));
    CHECK(slog.count == 2);
    OK(fluffy_note_dma(f, 0x240003F0u, 64, 1, "ours"));
    CHECK(slog.count == 3 && slog.ours == 1);
    CHECK(slog.kind[2] == FLUFFY_STALE_BOTH_WROTE && slog.address[2] == 0x24000400u &&
          slog.pc[2] == 0x24000114u);
    CHECK(fluffy_note_dma(f, 0xFFFFFFF0u, 0x20, 1, "ours") == FLUFFY_ERROR_ARGUMENT);
    CHECK(fluffy_note_dma(f, 0, 4, 1, NULL) == FLUFFY_ERROR_ARGUMENT);
    OK(fluffy_dma_request(f, 9, 1));
    OK(fluffy_dma_request(f, 9, 0));
    CHECK(fluffy_dma_request(f, 0, 1) == FLUFFY_ERROR_ARGUMENT);
    CHECK(fluffy_dma_request(f, 128, 1) == FLUFFY_ERROR_ARGUMENT);
    OK(fluffy_hook_remove(f, shook));
    OK(fluffy_reset(f));
    CHECK(run(f, 5000, 0, 0) == FLUFFY_STOP_CYCLES);
    CHECK(slog.count == 3);
    fluffy_close(f);
  }

  /* 64-bit range wraparound must be rejected cleanly. */
  {
    fluffy_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.core_type = FLUFFY_CORTEX_M0PLUS;
    fluffy_system* f = NULL;
    OK(fluffy_open(&options, &f));
    OK(fluffy_mem_map(f, 0x20000000u, 0x1000u, FLUFFY_PERM_ALL));
    uint8_t buf[16];
    const size_t wrap = (size_t)0 - 16u;
    CHECK(fluffy_mem_read(f, 0x20000010u, buf, wrap) == FLUFFY_ERROR_ARGUMENT);
    CHECK(fluffy_mem_write(f, 0x20000010u, buf, wrap) == FLUFFY_ERROR_ARGUMENT);
    CHECK(fluffy_mem_unmap(f, 0x1000u, 0xFFFFFFFFFFFFF000ULL) == FLUFFY_ERROR_ARGUMENT);
    CHECK(fluffy_mem_protect(f, 0x1000u, 0xFFFFFFFFFFFFF000ULL, FLUFFY_PERM_READ) ==
          FLUFFY_ERROR_ARGUMENT);
    fluffy_close(f);
  }

  /* Sleeping core with max_host_ns returns FLUFFY_STOP_ASLEEP immediately, and registers can be
   * written while asleep. Also check unknown run flags / features rejection. */
  {
    fluffy_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.core_type = FLUFFY_CORTEX_M0PLUS;
    options.features = 0x100u;
    fluffy_system* bad = NULL;
    CHECK(fluffy_open(&options, &bad) == FLUFFY_ERROR_ARGUMENT && bad == NULL);

    options.features = 0;
    fluffy_system* f = NULL;
    OK(fluffy_open(&options, &f));
    OK(fluffy_mem_map(f, 0x0u, 0x1000u, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
    OK(fluffy_mem_map(f, 0x20000000u, 0x1000u, FLUFFY_PERM_ALL));
    const uint32_t vectors[2] = {0x20001000u, 0x41u};
    const uint16_t wfi_loop[2] = {0xBF30u, 0xE7FDu}; /* wfi; b .-2 */
    OK(fluffy_mem_write(f, 0u, vectors, sizeof vectors));
    OK(fluffy_mem_write(f, 0x40u, wfi_loop, sizeof wfi_loop));
    OK(fluffy_reset(f));

    fluffy_run_options ro;
    memset(&ro, 0, sizeof ro);
    ro.size = sizeof ro;
    ro.flags = 0x80u;
    CHECK(fluffy_run(f, &ro, NULL) == FLUFFY_ERROR_ARGUMENT);

    ro.flags = 0;
    ro.max_host_ns = 5ULL * 1000 * 1000 * 1000; /* 5s: must NOT spin. */
    uint32_t reason = 99;
    OK(fluffy_run(f, &ro, &reason));
    CHECK(reason == FLUFFY_STOP_ASLEEP);
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_R0, 0x12345678u));
    CHECK(reg(f, FLUFFY_REG_R0) == 0x12345678u);
    fluffy_close(f);
  }

  /* Version 3: reset-request hook (SYSRESETREQ and Lockup). */
  {
    fluffy_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.core_type = FLUFFY_CORTEX_M0PLUS;
    fluffy_system* f = NULL;
    OK(fluffy_open(&options, &f));
    OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
    OK(fluffy_mem_map(f, kRam, 0x1000, FLUFFY_PERM_ALL));
    /* 0x40: movs r4, #0x5A; ldr r0, =0xE000ED0C; ldr r1, =0x05FA0004; str r1, [r0];
     * 0x48: movs r4, #0x99; b . (must NOT run while reset-request hook is attached!) */
    static const uint16_t reset_prog[] = {
        0x245A, 0x4803, 0x4903, 0x6001, /* 40: movs r4,#0x5A; ldr r0; ldr r1; str r1,[r0] */
        0x2499, 0xE7FE,                 /* 48: movs r4,#0x99; b . */
        0x0000, 0x0000,                 /* 4C: pad */
        0xED0C, 0xE000,                 /* 50: AIRCR */
        0x0004, 0x05FA,                 /* 54: VECTKEY | SYSRESETREQ */
    };
    /* 0x60 (HardFault handler): udf #0 -> triggers Lockup! */
    static const uint16_t hf_lockup[] = {0xDE00, 0xE7FE};
    const uint32_t vectors[4] = {kRam + 0x1000, 0x41, 0x61, 0x61};
    OK(fluffy_mem_write(f, kFlash, vectors, sizeof vectors));
    OK(fluffy_mem_write(f, kFlash + 0x40, reset_prog, sizeof reset_prog));
    OK(fluffy_mem_write(f, kFlash + 0x60, hf_lockup, sizeof hf_lockup));
    OK(fluffy_reset(f));

    reset_log rlog;
    memset(&rlog, 0, sizeof rlog);
    fluffy_hook rhook = 0;
    OK(fluffy_hook_reset_request(f, record_reset, &rlog, &rhook));

    uint32_t reason = 99;
    fluffy_run_options ro;
    memset(&ro, 0, sizeof ro);
    ro.size = sizeof ro;
    ro.max_cycles = 10000;
    OK(fluffy_run(f, &ro, &reason));
    CHECK(reason == FLUFFY_STOP_ASLEEP);
    CHECK(rlog.count == 1 && rlog.core == 0 && rlog.cause == FLUFFY_RESET_SYSRESETREQ);
    CHECK(rlog.pc == 0x46u && rlog.reg_pc == 0x46u && rlog.reg_r4 == 0x5Au && rlog.cycle > 0);
    /* Core must not have executed movs r4, #0x99. */
    CHECK(reg(f, 4) == 0x5Au);

    /* Removing the hook restores auto-reset on SYSRESETREQ. */
    OK(fluffy_hook_remove(f, rhook));
    OK(fluffy_reset(f));
    ro.max_cycles = 200;
    OK(fluffy_run(f, &ro, &reason));
    CHECK(reason == FLUFFY_STOP_CYCLES);

    /* Lockup: jump to udf #0 at 0x60 -> enters HardFault at 0x60 -> udf #0 -> Lockup. */
    memset(&rlog, 0, sizeof rlog);
    OK(fluffy_hook_reset_request(f, record_reset, &rlog, &rhook));
    OK(fluffy_reset(f));
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_PC, 0x60));
    ro.max_cycles = 10000;
    OK(fluffy_run(f, &ro, &reason));
    CHECK(reason == FLUFFY_STOP_ASLEEP);
    CHECK(rlog.count == 1 && rlog.cause == FLUFFY_RESET_LOCKUP && rlog.pc == 0x60u);
    fluffy_close(f);
  }

  /* Inside a fault hook, xPSR has the IT state of the instruction PC gives, not the next. */
  {
    fluffy_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.core_type = FLUFFY_CORTEX_M4;
    fluffy_system* f = NULL;
    OK(fluffy_open(&options, &f));
    OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
    OK(fluffy_mem_map(f, kRam, 0x1000, FLUFFY_PERM_ALL));
    /* 0x40: ldr r6,[pc,#12]; movs r0,#1; movs r2,#0; cmp r2,#0; itt eq;
     * 0x4A: streq r0,[r6], which faults; moveq r2,#1; b .; 0x50: 0x60000000. HardFault at 0x80: b . */
    static const uint16_t program[] = {0x4E03, 0x2001, 0x2200, 0x2A00, 0xBF04,
                                       0x6030, 0x2201, 0xE7FE, 0x0000, 0x6000};
    static const uint16_t handler[] = {0xE7FE};
    const uint32_t vectors[4] = {kRam + 0x1000, 0x41, 0, 0x81};
    OK(fluffy_mem_write(f, kFlash, vectors, sizeof vectors));
    OK(fluffy_mem_write(f, kFlash + 0x40, program, sizeof program));
    OK(fluffy_mem_write(f, kFlash + 0x80, handler, sizeof handler));
    fault_log flog;
    fluffy_hook fhook = 0;
    OK(fluffy_hook_fault(f, record_fault, &flog, &fhook));
    memset(&flog, 0, sizeof flog);
    flog.stop_on_fault = 1;
    OK(fluffy_reset(f));
    CHECK(run(f, 1000, 0, 0) == FLUFFY_STOP_REQUESTED);
    CHECK(flog.count == 1 && flog.pc == 0x4Au && flog.reg_pc == 0x4Au);
    /* ITSTATE 0x04 at the first of the two instructions, in bits 15:10 and 26:25. */
    CHECK((flog.reg_xpsr & 0x0600FC00u) == 0x400u);
    fluffy_close(f);
  }

  /* Version 3: fault hook covering Cortex-M0+ fault causes + Cortex-M4 fault. */
  {
    fluffy_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.core_type = FLUFFY_CORTEX_M0PLUS;
    fluffy_system* f = NULL;
    OK(fluffy_open(&options, &f));
    OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
    OK(fluffy_mem_map(f, kRam, 0x1000, FLUFFY_PERM_ALL));
    /* HardFault at 0x80: b . ; SVCall at 0x84: bx lr */
    static const uint16_t handlers[] = {0xE7FE, 0x0000, 0x4770, 0x0000};
    /* 0x40: udf #0; 0x44: ldr r0, [r1]; 0x48: bx lr (invalid return); 0x4C: svc #0 */
    static const uint16_t snippets[] = {0xDE00, 0xE7FE, 0x6808, 0xE7FE,
                                        0x4770, 0xE7FE, 0xDF00, 0xE7FE};
    uint32_t vectors[16];
    memset(vectors, 0, sizeof vectors);
    vectors[0] = kRam + 0x1000;
    vectors[1] = 0x41;
    vectors[3] = 0x81;  /* HardFault */
    vectors[11] = 0x85; /* SVCall */
    OK(fluffy_mem_write(f, kFlash, vectors, sizeof vectors));
    OK(fluffy_mem_write(f, kFlash + 0x40, snippets, sizeof snippets));
    OK(fluffy_mem_write(f, kFlash + 0x80, handlers, sizeof handlers));

    fault_log flog;
    fluffy_hook fhook = 0;
    OK(fluffy_hook_fault(f, record_fault, &flog, &fhook));

    /* 1. Undefined instruction. */
    memset(&flog, 0, sizeof flog);
    flog.stop_on_fault = 1;
    OK(fluffy_reset(f));
    CHECK(run(f, 1000, 0, 0) == FLUFFY_STOP_REQUESTED);
    CHECK(flog.count == 1 && flog.cause == FLUFFY_FAULT_UNDEFINED && flog.pc == 0x40u &&
          flog.reg_pc == 0x40u && flog.address == 0u);

    /* 2. Unaligned access. */
    memset(&flog, 0, sizeof flog);
    flog.stop_on_fault = 1;
    OK(fluffy_reset(f));
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_SP, kRam + 0x1000));
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_PC, 0x44));
    OK(fluffy_reg_write(f, 0, 1, kRam + 1));
    CHECK(run(f, 1000, 0, 0) == FLUFFY_STOP_REQUESTED);
    CHECK(flog.count == 1 && flog.cause == FLUFFY_FAULT_UNALIGNED && flog.pc == 0x44u &&
          flog.address == kRam + 1);

    /* 3. Data bus fault (unmapped address). */
    memset(&flog, 0, sizeof flog);
    flog.stop_on_fault = 1;
    OK(fluffy_reset(f));
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_SP, kRam + 0x1000));
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_PC, 0x44));
    OK(fluffy_reg_write(f, 0, 1, 0x50000000u));
    CHECK(run(f, 1000, 0, 0) == FLUFFY_STOP_REQUESTED);
    CHECK(flog.count == 1 && flog.cause == FLUFFY_FAULT_DATA_BUS && flog.pc == 0x44u &&
          flog.address == 0x50000000u);

    /* 4. SVC at HardFault priority (HardFault handler executes svc #0). */
    const uint16_t hf_svc[] = {0xDF00, 0xE7FE};
    OK(fluffy_mem_write(f, kFlash + 0x80, hf_svc, sizeof hf_svc));
    memset(&flog, 0, sizeof flog);
    OK(fluffy_reset(f));
    CHECK(run(f, 1000, 0, 0) == FLUFFY_STOP_ASLEEP); /* Lockup after SVC in HardFault. */
    CHECK(flog.count == 2 && flog.cause == FLUFFY_FAULT_SVC_PRIORITY && flog.pc == 0x80u);

    /* 5. Invalid EXC_RETURN inside HardFault (HardFault executes bx lr with 0xFFFFFF00). */
    const uint16_t hf_bad_ret[] = {
        0x4801, 0x4686, 0x4770, 0xE7FE, /* 80: ldr r0,[pc,#4]; mov lr,r0; bx lr; b . */
        0xFF00, 0xFFFF,                 /* 88: 0xFFFFFF00 */
    };
    OK(fluffy_mem_write(f, kFlash + 0x80, hf_bad_ret, sizeof hf_bad_ret));
    memset(&flog, 0, sizeof flog);
    OK(fluffy_reset(f));
    CHECK(run(f, 1000, 0, 0) == FLUFFY_STOP_ASLEEP);
    CHECK(flog.count == 2 && flog.cause == FLUFFY_FAULT_INVALID_PC && flog.pc == 0x84u &&
          flog.address == 0xFFFFFF00u);

    /* 6. Vector table bus fault (VTOR points to unmapped 0x50000000, then svc #0). */
    OK(fluffy_mem_write(f, kFlash + 0x80, handlers, sizeof handlers));
    /* 0xA0: ldr r0, =0xE000ED08; ldr r1, =0x50000000; str r1, [r0]; svc #0; b . */
    static const uint16_t vtor_fault[] = {
        0x4802, 0x4903, 0x6001, 0xDF00, 0xE7FE, 0x0000, 0xED08, 0xE000, 0x0000, 0x5000,
    };
    OK(fluffy_mem_write(f, kFlash + 0xA0, vtor_fault, sizeof vtor_fault));
    memset(&flog, 0, sizeof flog);
    flog.stop_on_fault = 1;
    OK(fluffy_reset(f));
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_SP, kRam + 0x1000));
    OK(fluffy_reg_write(f, 0, FLUFFY_REG_PC, 0xA0));
    CHECK(run(f, 1000, 0, 0) == FLUFFY_STOP_REQUESTED);
    CHECK(flog.count == 1 && flog.cause == FLUFFY_FAULT_VECTOR_BUS &&
          flog.address == 0x50000000u + 11u * 4u);
    fluffy_close(f);

    /* 7. Cortex-M4 fault hook (UNDEFINSTR). */
    options.core_type = FLUFFY_CORTEX_M4;
    OK(fluffy_open(&options, &f));
    OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
    OK(fluffy_mem_map(f, kRam, 0x1000, FLUFFY_PERM_ALL));
    OK(fluffy_mem_write(f, kFlash, vectors, sizeof vectors));
    OK(fluffy_mem_write(f, kFlash + 0x40, snippets, sizeof snippets));
    OK(fluffy_mem_write(f, kFlash + 0x80, handlers, sizeof handlers));
    memset(&flog, 0, sizeof flog);
    flog.stop_on_fault = 1;
    OK(fluffy_hook_fault(f, record_fault, &flog, &fhook));
    OK(fluffy_reset(f));
    CHECK(run(f, 1000, 0, 0) == FLUFFY_STOP_REQUESTED);
    CHECK(flog.count == 1 && flog.cause == FLUFFY_FAULT_UNDEFINED && flog.pc == 0x40u);
    fluffy_close(f);
  }

  /* Version 3: system-space access hook (FLUFFY_ACCESS_SYSTEM) and fluffy_sysreg_read. */
  {
    fluffy_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.core_type = FLUFFY_CORTEX_M0PLUS;
    fluffy_system* f = NULL;
    OK(fluffy_open(&options, &f));
    OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
    OK(fluffy_mem_map(f, kRam, 0x1000, FLUFFY_PERM_ALL));
    /* 0x40: write VTOR = 0x200; enable SysTick with reload = 5 (CLKSOURCE | ENABLE); b . */
    static const uint16_t sys_prog[] = {
        0x4805, 0x4906, 0x6001, /* 40: ldr r0,=VTOR; ldr r1,=0x200; str r1,[r0] (at 0x44) */
        0x4806, 0x2105, 0x6041, /* 46: ldr r0,=SYST_CSR; movs r1,#5; str r1,[r0,#4] (RVR) */
        0x2100, 0x6081,         /* 4C: movs r1,#0; str r1,[r0,#8] (CVR) */
        0x2105, 0x6001,         /* 50: movs r1,#5; str r1,[r0,#0] (CSR: ENABLE|CLKSOURCE) */
        0xE7FE, 0x0000,         /* 54: b . */
        0xED08, 0xE000,         /* 58: VTOR */
        0x0200, 0x0000,         /* 5C: 0x200 */
        0xE010, 0xE000,         /* 60: SYST_CSR */
    };
    const uint32_t vectors[2] = {kRam + 0x1000, 0x41};
    OK(fluffy_mem_write(f, kFlash, vectors, sizeof vectors));
    OK(fluffy_mem_write(f, kFlash + 0x40, sys_prog, sizeof sys_prog));
    OK(fluffy_reset(f));

    sys_access_log slog;
    memset(&slog, 0, sizeof slog);
    fluffy_hook shook = 0;
    OK(fluffy_hook_access(f, FLUFFY_ACCESS_WRITE | FLUFFY_ACCESS_SYSTEM, 0xE000ED08u, 0xE000ED0Cu,
                          record_sys_access, &slog, &shook));
    CHECK(run(f, 200, 0, 0) == FLUFFY_STOP_CYCLES);
    CHECK(slog.count == 1 && slog.kind == FLUFFY_ACCESS_WRITE && slog.address == 0xE000ED08u &&
          slog.bytes == 4 && slog.value == 0x200u && slog.pc == 0x44u && slog.cycle > 0);

    uint32_t cpuid = 0, vtor = 0, csr1 = 0, csr2 = 0;
    OK(fluffy_sysreg_read(f, 0, 0xE000ED00u, &cpuid));
    CHECK(cpuid == 0x410CC601u);
    OK(fluffy_sysreg_read(f, 0, 0xE000ED08u, &vtor));
    CHECK(vtor == 0x200u);
    /* Reading SYST_CSR via fluffy_sysreg_read must NOT clear COUNTFLAG (bit 16). */
    OK(fluffy_sysreg_read(f, 0, 0xE000E010u, &csr1));
    OK(fluffy_sysreg_read(f, 0, 0xE000E010u, &csr2));
    CHECK((csr1 & (1u << 16)) != 0u && (csr2 & (1u << 16)) != 0u);
    /* Invalid addresses rejected. */
    CHECK(fluffy_sysreg_read(f, 0, 0xE000ED01u, &cpuid) == FLUFFY_ERROR_ARGUMENT);
    CHECK(fluffy_sysreg_read(f, 0, 0x20000000u, &cpuid) == FLUFFY_ERROR_ARGUMENT);
    fluffy_close(f);
  }

  /* Version 3: fluffy_mmio_fault raises a precise bus fault from an MMIO callback. */
  {
    device d;
    memset(&d, 0, sizeof d);
    d.fault_read = 1;
    fluffy_system* f = open_system(&d);
    fault_log flog;
    memset(&flog, 0, sizeof flog);
    flog.stop_on_fault = 1;
    fluffy_hook fhook = 0;
    OK(fluffy_hook_fault(f, record_fault, &flog, &fhook));
    CHECK(run(f, 1000, 0, 0) == FLUFFY_STOP_REQUESTED);
    CHECK(flog.count == 1 && flog.cause == FLUFFY_FAULT_DATA_BUS && flog.address == kDevice &&
          flog.pc == kLoop);
    fluffy_close(f);

    memset(&d, 0, sizeof d);
    d.fault_write = 1;
    f = open_system(&d);
    memset(&flog, 0, sizeof flog);
    flog.stop_on_fault = 1;
    OK(fluffy_hook_fault(f, record_fault, &flog, &fhook));
    CHECK(run(f, 1000, 0, 0) == FLUFFY_STOP_REQUESTED);
    CHECK(flog.count == 1 && flog.cause == FLUFFY_FAULT_DATA_BUS && flog.address == kDevice + 4 &&
          flog.pc == kLoop + 2);
    fluffy_close(f);
  }

  /* Version 5: a read that waits 300 cycles takes 300 more. */
  {
    uint64_t cycles[2];
    for (int waits = 0; waits < 2; ++waits) {
      device d = {.wait = waits ? 300 : 0};
      fluffy_system* f = open_system(&d);
      while (d.reads < 5) CHECK(run(f, 0, 1, 0) == FLUFFY_STOP_INSTRUCTIONS);
      cycles[waits] = stats(f).cycles;
      CHECK(fluffy_mmio_wait(f, 1) == FLUFFY_ERROR_STATE);
      fluffy_close(f);
    }
    CHECK(cycles[1] - cycles[0] == 5 * 300);
  }

  /* Version 3: custom CPUID, SYST_CALIB, slow multiplier, NO_VTOR, wait states, I/O port. */
  {
    /* 1. Custom CPUID, SYST_CALIB, slow multiplier (32 cycles vs 1) and NO_VTOR. */
    static const uint16_t opt_prog[] = {
        0x2003, 0x2107, 0x4348, /* 40: movs r0,#3; movs r1,#7; muls r0,r1 */
        0x4A02, 0x2380, 0x6013, /* 46: ldr r2,[pc,#8] (Align(0x4A,4)+8=0x50); str r3,[r2] */
        0xE7FE, 0x0000,         /* 4C: b . */
        0xED08, 0xE000,         /* 50: VTOR */
    };
    const uint32_t vectors[2] = {kRam + 0x1000, 0x41};
    uint64_t fast_cycles = 0;
    uint64_t slow_cycles = 0;
    for (int slow = 0; slow < 2; ++slow) {
      fluffy_options options;
      memset(&options, 0, sizeof options);
      options.size = sizeof options;
      options.core_type = FLUFFY_CORTEX_M0PLUS;
      if (slow) {
        options.features = FLUFFY_FEATURE_SLOW_MULTIPLIER | FLUFFY_FEATURE_NO_VTOR;
        options.cpuid = 0x410CC600u; /* Cortex-M0+ r0p0 */
        options.systick_calib = 0x40001234u;
      }
      fluffy_system* f = NULL;
      OK(fluffy_open(&options, &f));
      OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
      OK(fluffy_mem_map(f, kRam, 0x1000, FLUFFY_PERM_ALL));
      OK(fluffy_mem_write(f, kFlash, vectors, sizeof vectors));
      OK(fluffy_mem_write(f, kFlash + 0x40, opt_prog, sizeof opt_prog));
      OK(fluffy_reset(f));
      fluffy_run_options ro;
      memset(&ro, 0, sizeof ro);
      ro.size = sizeof ro;
      ro.flags = FLUFFY_RUN_UNTIL;
      ro.until = 0x4Cu;
      ro.max_cycles = 1000;
      uint32_t reason = 99;
      OK(fluffy_run(f, &ro, &reason));
      CHECK(reason == FLUFFY_STOP_UNTIL);
      CHECK(reg(f, 0) == 21u);
      if (slow) {
        slow_cycles = stats(f).cycles;
        uint32_t cpuid = 0, calib = 0, vtor = 0;
        OK(fluffy_sysreg_read(f, 0, 0xE000ED00u, &cpuid));
        OK(fluffy_sysreg_read(f, 0, 0xE000E01Cu, &calib));
        OK(fluffy_sysreg_read(f, 0, 0xE000ED08u, &vtor));
        CHECK(cpuid == 0x410CC600u && calib == 0x40001234u && vtor == 0u);
      } else {
        fast_cycles = stats(f).cycles;
      }
      fluffy_close(f);
    }
    CHECK(slow_cycles == fast_cycles + 31u);

    /* 2. Memory wait states via fluffy_mem_map_ptr_ex. */
    uint8_t flash_buf[0x1000];
    uint64_t ws0_cycles = 0;
    uint64_t ws3_cycles = 0;
    for (int ws = 0; ws <= 3; ws += 3) {
      memset(flash_buf, 0, sizeof flash_buf);
      memcpy(flash_buf, vectors, sizeof vectors);
      memcpy(flash_buf + 0x40, opt_prog, sizeof opt_prog);
      fluffy_options options;
      memset(&options, 0, sizeof options);
      options.size = sizeof options;
      options.core_type = FLUFFY_CORTEX_M0PLUS;
      fluffy_system* f = NULL;
      OK(fluffy_open(&options, &f));
      OK(fluffy_mem_map_ptr_ex(f, kFlash, sizeof flash_buf, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC,
                               flash_buf, (uint32_t)ws));
      OK(fluffy_mem_map(f, kRam, 0x1000, FLUFFY_PERM_ALL));
      OK(fluffy_reset(f));
      fluffy_run_options ro;
      memset(&ro, 0, sizeof ro);
      ro.size = sizeof ro;
      ro.flags = FLUFFY_RUN_UNTIL;
      ro.until = 0x4Cu;
      ro.max_cycles = 1000;
      uint32_t reason = 99;
      OK(fluffy_run(f, &ro, &reason));
      CHECK(reason == FLUFFY_STOP_UNTIL);
      if (ws == 0) {
        ws0_cycles = stats(f).cycles;
      } else {
        ws3_cycles = stats(f).cycles;
      }
      fluffy_close(f);
    }
    CHECK(ws3_cycles > ws0_cycles);

    /* 3. Cortex-M0+ single-cycle I/O port at 0xF8000000 mapped with fluffy_mmio_map. */
    static const uint16_t ioport_prog[] = {
        0x4805, 0x2101,                 /* 40: ldr r0,[pc,#20] (0x58); movs r1,#1 */
        0x6041, 0x6041, 0x6041, 0x6041, /* 44: 4 x str r1, [r0, #4] */
        0x6041, 0x6041, 0x6041, 0x6041, /* 4C: 4 x str r1, [r0, #4] */
        0xE7FE, 0x0000,                 /* 54: b . */
        0x0000, 0xF800,                 /* 58: 0xF8000000 */
    };
    uint64_t bus_io_cycles = 0;
    uint64_t fast_io_cycles = 0;
    for (int fast_io = 0; fast_io < 2; ++fast_io) {
      fluffy_options options;
      memset(&options, 0, sizeof options);
      options.size = sizeof options;
      options.core_type = FLUFFY_CORTEX_M0PLUS;
      if (fast_io) {
        options.io_port_base = 0xF8000000u;
        options.io_port_size = 0x1000u;
      }
      fluffy_system* f = NULL;
      OK(fluffy_open(&options, &f));
      OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
      OK(fluffy_mem_map(f, kRam, 0x1000, FLUFFY_PERM_ALL));
      device iodev;
      memset(&iodev, 0, sizeof iodev);
      OK(fluffy_mmio_map(f, 0xF8000000u, 0x1000u, device_read, &iodev, device_write, &iodev));
      OK(fluffy_mem_write(f, kFlash, vectors, sizeof vectors));
      OK(fluffy_mem_write(f, kFlash + 0x40, ioport_prog, sizeof ioport_prog));
      OK(fluffy_reset(f));
      fluffy_run_options ro;
      memset(&ro, 0, sizeof ro);
      ro.size = sizeof ro;
      ro.flags = FLUFFY_RUN_UNTIL;
      ro.until = 0x54u;
      ro.max_cycles = 1000;
      uint32_t reason = 99;
      OK(fluffy_run(f, &ro, &reason));
      CHECK(reason == FLUFFY_STOP_UNTIL && iodev.last_written == 1u);
      if (fast_io) {
        fast_io_cycles = stats(f).cycles;
      } else {
        bus_io_cycles = stats(f).cycles;
      }
      fluffy_close(f);
    }
    CHECK(bus_io_cycles == fast_io_cycles + 8u);
  }

  /* Version 3: heterogeneous dual-core Cortex-M33 (LPC55S69-style) + core_slice_cycles. */
  {
    /* Core 0 loop at 0x40: increments r0 up to 200, stores to kRam, b .
     * Core 1 loop at 0x240: increments r0 up to 150, stores to kRam+4, b . */
    static const uint16_t core0_prog[] = {
        0x2000, 0x4903, 0x3001, 0x28C8, 0xD1FC, 0x6008, 0xE7FE, 0x0000, 0x0000, 0x2000,
    };
    static const uint16_t core1_prog[] = {
        0x2000, 0x4903, 0x3001, 0x2896, 0xD1FC, 0x6048, 0xE7FE, 0x0000, 0x0000, 0x2000,
    };
    const uint32_t vec0[2] = {kRam + 0x800, 0x41};
    const uint32_t vec1[2] = {kRam + 0x1000, 0x241};
    uint64_t prev_cycles = 0;
    uint64_t prev_insns = 0;
    for (int trial = 0; trial < 2; ++trial) {
      fluffy_core_options cores[2];
      memset(cores, 0, sizeof cores);
      cores[0].size = sizeof cores[0];
      cores[0].core_type = FLUFFY_CORTEX_M33;
      cores[0].features =
          FLUFFY_FEATURE_MPU | FLUFFY_FEATURE_FPU | FLUFFY_FEATURE_DSP | FLUFFY_FEATURE_TRUSTZONE;
      cores[0].vector_table = 0x000u;
      cores[0].cpuid = 0x410FD210u;

      cores[1].size = sizeof cores[1];
      cores[1].core_type = FLUFFY_CORTEX_M33;
      cores[1].features = 0; /* Plain M33: no FPU/MPU/DSP/TrustZone. */
      cores[1].vector_table = 0x200u;
      cores[1].cpuid = 0x410FD211u;

      fluffy_options options;
      memset(&options, 0, sizeof options);
      options.size = sizeof options;
      options.core_options = cores;
      options.core_options_count = 2;
      options.core_slice_cycles = 100;

      fluffy_system* f = NULL;
      OK(fluffy_open(&options, &f));
      OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
      OK(fluffy_mem_map(f, kRam, 0x1000, FLUFFY_PERM_ALL));
      OK(fluffy_mem_write(f, 0x000u, vec0, sizeof vec0));
      OK(fluffy_mem_write(f, 0x040u, core0_prog, sizeof core0_prog));
      OK(fluffy_mem_write(f, 0x200u, vec1, sizeof vec1));
      OK(fluffy_mem_write(f, 0x240u, core1_prog, sizeof core1_prog));
      OK(fluffy_reset(f));

      /* Core 0 has FPU; Core 1 does not. Each has its own CPUID. */
      uint32_t tmp = 0;
      OK(fluffy_reg_read(f, 0, FLUFFY_REG_S0, &tmp));
      CHECK(fluffy_reg_read(f, 1, FLUFFY_REG_S0, &tmp) == FLUFFY_ERROR_ARGUMENT);
      OK(fluffy_sysreg_read(f, 0, 0xE000ED00u, &tmp));
      CHECK(tmp == 0x410FD210u);
      OK(fluffy_sysreg_read(f, 1, 0xE000ED00u, &tmp));
      CHECK(tmp == 0x410FD211u);

      /* Release Core 1 from reset and run both cores in sliced mode. */
      OK(fluffy_core_set_reset(f, 1, 0));
      CHECK(run(f, 4000, 0, 0) == FLUFFY_STOP_CYCLES);

      uint32_t out0 = 0, out1 = 0;
      OK(fluffy_mem_read(f, kRam, &out0, 4));
      OK(fluffy_mem_read(f, kRam + 4, &out1, 4));
      CHECK(out0 == 200u && out1 == 150u);
      const fluffy_stats st = stats(f);
      if (trial == 0) {
        prev_cycles = st.cycles;
        prev_insns = st.instructions;
      } else {
        CHECK(st.cycles == prev_cycles && st.instructions == prev_insns);
      }
      fluffy_close(f);
    }
  }

  if (failures != 0) fprintf(stderr, "%d checks failed\n", failures);
  return failures == 0 ? 0 : 1;
}
