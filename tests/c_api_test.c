/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Uses Fluffy through its C interface only: maps memory and callbacks, adds hooks, changes
 * the map during a run, and checks that hooks slow down only what they cover.
 * Usage: c_api_test <board.toml>
 */
#include <fluffy/fluffy.h>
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
} device;

static uint32_t device_read(fluffy_system* f, uint32_t offset, uint32_t bytes, void* user) {
  device* d = user;
  CHECK(offset == 0 && bytes == 4);
  ++d->reads;
  if (d->stop_after != 0 && d->reads == (uint32_t)d->stop_after) OK(fluffy_stop(f));
  return 100 + d->reads;
}

static void device_write(fluffy_system* f, uint32_t offset, uint32_t bytes, uint32_t value,
                         void* user) {
  device* d = user;
  (void)f;
  CHECK(offset == 4 && bytes == 4);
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
  return s;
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

int main(int argc, char** argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: c_api_test <board.toml>\n");
    return 2;
  }
  CHECK(fluffy_version() >= 2);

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
      fluffy_close(f);
    }
  }

  if (failures != 0) fprintf(stderr, "%d checks failed\n", failures);
  return failures == 0 ? 0 : 1;
}
