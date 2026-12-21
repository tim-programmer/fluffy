/* A host that drives Fluffy as a card simulator does: a Cortex-M0+ whose program polls a
 * register in its loop and is interrupted at a fixed rate, with the host's own events
 * between. The host ends each fluffy_run at its next event, and its register functions
 * read the time and, unless told otherwise, stop the run, as a host does whose models may
 * move its next event at any access. Prints the totals, which do not depend on the host,
 * and the speed.
 *
 *   fluffy_host_slices [--keep-running | --timer] [--ram ADDRESS] [--period CYCLES] [--events N]
 *                      [--body N] [--cycles N]
 *
 * --keep-running: a register function does not stop the run. --timer: one run, with the
 * host's events in fluffy_set_timer's callback, set again at each access. --ram: where the 16 KiB of RAM
 * starts (default 0x1ffff000, as a Kinetis has it; 0x20000000 for the usual place).
 * --period: cycles between interrupts (default 1031). --events: the host's events in a
 * period, the interrupt among them (default 5). --body: how many times the loop's 13
 * instructions come before its poll (default 3). --cycles: how long to run (default 200
 * million). */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fluffy/fluffy.h"

enum { kFlash = 65536, kRam = 16384, kCode = 0x100, kHandler = 0x200, kLiterals = 0x300 };
#define REGISTERS 0x40000000u

typedef struct host {
  fluffy_system* f;
  int keep_running, timer;
  uint64_t reads, writes;
  /* Events are due at whole parts of the period, the interrupt's at its end. */
  uint64_t start, period, events, event, interrupts;
} host;

static void fail(const char* what, fluffy_system* f) {
  fprintf(stderr, "%s: %s\n", what, f != NULL ? fluffy_message(f) : "");
  exit(1);
}

static uint64_t cycles_now(host* h) {
  fluffy_stats stats = {.size = sizeof stats};
  if (fluffy_get_stats(h->f, &stats) != FLUFFY_OK) fail("fluffy_get_stats", h->f);
  return stats.cycles;
}

static uint64_t next_event(const host* h) {
  return h->start + (h->event + 1) * h->period / h->events;
}

static void run_event(host* h) {
  if (++h->event % h->events != 0) return;
  if (fluffy_irq_set(h->f, 0, 0, 1) != FLUFFY_OK) fail("fluffy_irq_set", h->f);
  ++h->interrupts;
}

static void on_timer(fluffy_system* f, void* user) {
  host* h = user;
  run_event(h);
  if (fluffy_set_timer(f, next_event(h), on_timer, h) != FLUFFY_OK) fail("fluffy_set_timer", f);
}

/* At each access: the host's next event may have moved. */
static void after_access(host* h) {
  if (h->timer) {
    if (fluffy_set_timer(h->f, next_event(h), on_timer, h) != FLUFFY_OK)
      fail("fluffy_set_timer", h->f);
  } else if (!h->keep_running) {
    fluffy_stop(h->f);
  }
}

static uint32_t on_read(fluffy_system* f, uint32_t offset, uint32_t bytes, void* user) {
  host* h = user;
  (void)f;
  (void)offset;
  (void)bytes;
  (void)cycles_now(h); /* A host's model asks the time. */
  ++h->reads;
  after_access(h);
  return 0;
}

static void on_write(fluffy_system* f, uint32_t offset, uint32_t bytes, uint32_t value,
                     void* user) {
  host* h = user;
  (void)bytes;
  (void)value;
  (void)cycles_now(h);
  ++h->writes;
  if (offset == 16 && fluffy_irq_set(f, 0, 0, 0) != FLUFFY_OK) fail("fluffy_irq_set", f);
  after_access(h);
}

/* Thumb instructions, as far as the program needs them. */
static uint16_t* at;
static uint32_t address;
static void emit(unsigned instruction) {
  *at++ = (uint16_t)instruction;
  address += 2;
}
static void ldr_literal(unsigned rt, unsigned index) {
  emit(0x4800u | rt << 8 | (kLiterals + 4 * index - ((address + 4) & ~3u)) / 4);
}
static void ldr(unsigned rt, unsigned rn, unsigned offset) {
  emit(0x6800u | offset / 4 << 6 | rn << 3 | rt);
}
static void str(unsigned rt, unsigned rn, unsigned offset) {
  emit(0x6000u | offset / 4 << 6 | rn << 3 | rt);
}
static void adds(unsigned rd, unsigned rn, unsigned rm) { emit(0x1800u | rm << 6 | rn << 3 | rd); }
static void eors(unsigned rdn, unsigned rm) { emit(0x4040u | rm << 3 | rdn); }

int main(int argc, char** argv) {
  host h = {0};
  uint32_t ram_base = 0x1ffff000u;
  uint64_t period = 1031, events = 5, body = 3, total = 200000000;
  for (int i = 1; i < argc; ++i) {
    const char* value = i + 1 < argc ? argv[i + 1] : "0";
    if (strcmp(argv[i], "--keep-running") == 0) {
      h.keep_running = 1;
      continue;
    }
    if (strcmp(argv[i], "--timer") == 0) {
      h.timer = 1;
      continue;
    }
    if (strcmp(argv[i], "--ram") == 0) {
      ram_base = (uint32_t)strtoul(value, NULL, 0);
    } else if (strcmp(argv[i], "--period") == 0) {
      period = strtoull(value, NULL, 0);
    } else if (strcmp(argv[i], "--events") == 0) {
      events = strtoull(value, NULL, 0);
    } else if (strcmp(argv[i], "--body") == 0) {
      body = strtoull(value, NULL, 0);
    } else if (strcmp(argv[i], "--cycles") == 0) {
      total = strtoull(value, NULL, 0);
    } else {
      fprintf(stderr, "unknown option %s\n", argv[i]);
      return 2;
    }
    ++i;
  }
  if (events == 0 || period < events || body == 0 || body > 8) {
    fprintf(stderr, "bad --period, --events or --body\n");
    return 2;
  }

  uint8_t* flash = calloc(1, kFlash);
  uint8_t* ram = calloc(1, kRam);
  if (flash == NULL || ram == NULL) return 1;
  const uint32_t vectors[2] = {ram_base + kRam, kCode | 1};
  const uint32_t handler = kHandler | 1;
  const uint32_t literals[4] = {REGISTERS, ram_base, 0xe000e100u, 0x12345678u};
  memcpy(flash, vectors, sizeof vectors);
  memcpy(flash + 4 * 16, &handler, 4);
  memcpy(flash + kLiterals, literals, sizeof literals);

  /* r4 the registers, r5 the RAM, r6 a sum; interrupt 0 enabled. */
  at = (uint16_t*)(void*)(flash + kCode);
  address = kCode;
  ldr_literal(4, 0);
  ldr_literal(5, 1);
  ldr_literal(0, 2);
  emit(0x2101); /* MOVS r1,#1 */
  str(1, 0, 0);
  emit(0x2600); /* MOVS r6,#0 */
  const uint32_t loop = address;
  for (uint64_t i = 0; i < body; ++i) {
    ldr(0, 5, 0);
    emit(0x3001); /* ADDS r0,#1 */
    str(0, 5, 0);
    ldr_literal(1, 3);
    eors(1, 0);
    emit(0x08ca); /* LSRS r2,r1,#3 */
    adds(6, 6, 2);
    str(6, 5, 4);
    ldr(2, 5, 8);
    adds(2, 2, 1);
    emit(0x0153); /* LSLS r3,r2,#5 */
    eors(3, 6);
    str(3, 5, 12);
  }
  ldr(3, 4, 0); /* The poll. */
  emit(0x2b00); /* CMP r3,#0 */
  emit(0xd000u | (((loop - (address + 4)) / 2) & 0xff)); /* BEQ loop */
  emit(0xe7fe);                                         /* B . */

  /* The handler: three registers read, two words of RAM changed, and a register written,
   * which takes the interrupt's line down. */
  at = (uint16_t*)(void*)(flash + kHandler);
  address = kHandler;
  ldr_literal(1, 0);
  ldr(0, 1, 4);
  ldr(2, 1, 8);
  ldr(3, 1, 12);
  adds(0, 0, 2);
  ldr_literal(2, 1);
  str(0, 2, 16);
  ldr(0, 2, 20);
  emit(0x3001); /* ADDS r0,#1 */
  str(0, 2, 20);
  str(3, 1, 16);
  emit(0x4770); /* BX lr */

  char message[256] = "";
  fluffy_options options = {.size = sizeof options,
                            .core_type = FLUFFY_CORTEX_M0PLUS,
                            .irqs = 32,
                            .message = message,
                            .message_size = sizeof message};
  if (fluffy_open(&options, &h.f) != FLUFFY_OK) {
    fprintf(stderr, "fluffy_open: %s\n", message);
    return 1;
  }
  if (fluffy_mem_map_ptr(h.f, 0, kFlash, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC, flash) != FLUFFY_OK ||
      fluffy_mem_map_ptr(h.f, ram_base, kRam, FLUFFY_PERM_ALL, ram) != FLUFFY_OK ||
      fluffy_mmio_map(h.f, REGISTERS, 4096, on_read, &h, on_write, &h) != FLUFFY_OK ||
      fluffy_reset(h.f) != FLUFFY_OK) {
    fail("setting up", h.f);
  }

  struct timespec began, ended;
  timespec_get(&began, TIME_UTC);
  uint64_t runs = 0;
  const uint64_t start = cycles_now(&h);
  h.start = start;
  h.period = period;
  h.events = events;
  if (h.timer && fluffy_set_timer(h.f, next_event(&h), on_timer, &h) != FLUFFY_OK)
    fail("fluffy_set_timer", h.f);
  uint64_t now = start;
  while (now - start < total) {
    const uint64_t next = h.timer ? start + total : next_event(&h);
    if (now >= next) {
      run_event(&h);
      continue;
    }
    fluffy_run_options run = {.size = sizeof run};
    run.max_cycles = (next < start + total ? next : start + total) - now;
    uint32_t reason = 0;
    if (fluffy_run(h.f, &run, &reason) != FLUFFY_OK) fail("fluffy_run", h.f);
    ++runs;
    now = cycles_now(&h);
  }
  timespec_get(&ended, TIME_UTC);

  fluffy_stats stats = {.size = sizeof stats};
  if (fluffy_get_stats(h.f, &stats) != FLUFFY_OK) fail("fluffy_get_stats", h.f);
  uint32_t digest = 2166136261u;
  for (unsigned i = 0; i < kRam; ++i) digest = (digest ^ ram[i]) * 16777619u;
  const double seconds = (double)(ended.tv_sec - began.tv_sec) +
                         (double)(ended.tv_nsec - began.tv_nsec) / 1e9;
  printf("totals: %" PRIu64 " instructions, %" PRIu64 " cycles, %" PRIu64 " reads, %" PRIu64
         " writes, %" PRIu64 " interrupts, RAM %08" PRIx32 "\n",
         stats.instructions, stats.cycles - start, h.reads, h.writes, h.interrupts, digest);
  printf("host: %" PRIu64 " runs of %.1f instructions, %" PRIu64 " translated, %.3f s, %.1f MIPS, "
         "%.0f ns a run\n",
         runs, (double)stats.instructions / (double)runs, stats.translated_instructions, seconds,
         (double)stats.instructions / seconds / 1e6, seconds * 1e9 / (double)runs);
  fluffy_close(h.f);
  free(flash);
  free(ram);
  return 0;
}
