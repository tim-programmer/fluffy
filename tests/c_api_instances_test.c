/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Runs several Fluffy systems in one program, through the C interface: the same program
 * with different data, first in turns on one thread and then on threads of their own. Each
 * must end exactly as it does when it runs alone.
 */
#include <fluffy/fluffy.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <process.h>
#include <windows.h>
static CRITICAL_SECTION failures_lock;
#define LOCK_FAILURES() EnterCriticalSection(&failures_lock)
#define UNLOCK_FAILURES() LeaveCriticalSection(&failures_lock)
#else
#include <pthread.h>
static pthread_mutex_t failures_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK_FAILURES() pthread_mutex_lock(&failures_lock)
#define UNLOCK_FAILURES() pthread_mutex_unlock(&failures_lock)
#endif

static int failures;

#define CHECK(condition)                                                      \
  do {                                                                        \
    if (!(condition)) {                                                       \
      fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #condition); \
      LOCK_FAILURES();                                                        \
      ++failures;                                                             \
      UNLOCK_FAILURES();                                                      \
    }                                                                         \
  } while (0)

#define OK(call) CHECK((call) == FLUFFY_OK)

enum {
  kFlash = 0x00000000u,
  kRam = 0x20000000u,
  kRamSize = 0x1000u,
  kDevice = 0x40000000u,
  kDone = 0x52u,  /* b . */
  kFault = 0x60u, /* b . */
};

/* Reads the device, writes it back and counts in r1 and RAM, ten times. */
static const uint16_t kProgram[] = {
    0x4808, 0x2100,                                 /* 40: ldr r0, =kDevice; movs r1, #0 */
    0x6802, 0x6042, 0x3101, 0x4B07, 0x6019, 0x290A, /* 44: ldr; str; adds; ldr; str; cmp */
    0xD1F8, 0xE7FE,                                 /* 50: bne 44; b . */
    0,      0,      0,      0,      0,      0,      /* 54 */
    0xE7FE, 0x0000,                                 /* 60: b . */
    0x0000, 0x4000, 0x0000, 0x2000,                 /* 64: the literals */
};

/* A device whose reads count up from its own starting value. */
typedef struct device {
  uint32_t base;
  uint32_t reads;
  uint32_t last_written;
} device;

static uint32_t device_read(fluffy_system* f, uint32_t offset, uint32_t bytes, void* user) {
  device* d = user;
  (void)f;
  CHECK(offset == 0 && bytes == 4);
  return d->base + ++d->reads;
}

static void device_write(fluffy_system* f, uint32_t offset, uint32_t bytes, uint32_t value,
                         void* user) {
  device* d = user;
  (void)f;
  CHECK(offset == 4 && bytes == 4);
  d->last_written = value;
}

/* What a system ended with. */
typedef struct outcome {
  uint64_t cycles;
  uint64_t instructions;
  uint32_t count;       /* r1 */
  uint32_t ram;         /* The count, as stored. */
  uint32_t written;     /* The device's last value, written back. */
  uint32_t pc;
} outcome;

static fluffy_system* open_system(device* d) {
  fluffy_options options;
  memset(&options, 0, sizeof options);
  options.size = sizeof options;
  options.core_type = FLUFFY_CORTEX_M0PLUS;
  fluffy_system* f = NULL;
  OK(fluffy_open(&options, &f));
  if (f == NULL) exit(1);
  OK(fluffy_mem_map(f, kFlash, 0x1000, FLUFFY_PERM_READ | FLUFFY_PERM_EXEC));
  OK(fluffy_mem_map(f, kRam, kRamSize, FLUFFY_PERM_READ | FLUFFY_PERM_WRITE));
  OK(fluffy_mmio_map(f, kDevice, 0x1000, device_read, d, device_write, d));
  OK(fluffy_mem_write(f, kFlash + 0x40, kProgram, sizeof kProgram));
  const uint32_t vectors[4] = {kRam + kRamSize, 0x41, kFault | 1, kFault | 1};
  OK(fluffy_mem_write(f, kFlash, vectors, sizeof vectors));
  return f;
}

/* Runs for at most `cycles` (0 for no limit), or until the program is done. */
static uint32_t run(fluffy_system* f, uint64_t cycles) {
  fluffy_run_options options;
  memset(&options, 0, sizeof options);
  options.size = sizeof options;
  options.flags = FLUFFY_RUN_UNTIL;
  options.until = kDone;
  options.max_cycles = cycles;
  uint32_t reason = 99;
  OK(fluffy_run(f, &options, &reason));
  return reason;
}

static outcome finish(fluffy_system* f, const device* d) {
  outcome o;
  memset(&o, 0, sizeof o);
  fluffy_stats s;
  memset(&s, 0, sizeof s);
  s.size = sizeof s;
  OK(fluffy_get_stats(f, &s));
  o.cycles = s.cycles;
  o.instructions = s.instructions;
  OK(fluffy_reg_read(f, 0, 1, &o.count));
  OK(fluffy_reg_read(f, 0, 15, &o.pc));
  OK(fluffy_mem_read(f, kRam, &o.ram, 4));
  o.written = d->last_written;
  return o;
}

static int same(const outcome* a, const outcome* b) {
  return a->cycles == b->cycles && a->instructions == b->instructions && a->count == b->count &&
         a->ram == b->ram && a->written == b->written && a->pc == b->pc;
}

/* The outcome of one system with this device, run on its own. */
static outcome alone(uint32_t base) {
  device d = {.base = base};
  fluffy_system* f = open_system(&d);
  CHECK(run(f, 0) == FLUFFY_STOP_UNTIL);
  const outcome o = finish(f, &d);
  fluffy_close(f);
  return o;
}

/* --- Threads --- */

enum { kThreads = 4, kRounds = 200 };

typedef struct worker {
  uint32_t base;
  outcome expected;
  int mismatches;
} worker;

static void* work(void* arg) {
  worker* w = arg;
  for (int round = 0; round < kRounds; ++round) {
    device d = {.base = w->base};
    fluffy_system* f = open_system(&d);
    /* In slices, so that the threads' runs interleave. */
    while (run(f, 5) == FLUFFY_STOP_CYCLES) {
    }
    const outcome o = finish(f, &d);
    if (!same(&o, &w->expected) && w->mismatches++ == 0) {
      fprintf(stderr,
              "base %u, round %d: cycles %llu, not %llu; instructions %llu, not %llu; "
              "r1 %u, RAM %u, written %u, pc %#x\n",
              (unsigned)w->base, round, (unsigned long long)o.cycles,
              (unsigned long long)w->expected.cycles, (unsigned long long)o.instructions,
              (unsigned long long)w->expected.instructions, (unsigned)o.count, (unsigned)o.ram,
              (unsigned)o.written, (unsigned)o.pc);
    }
    fluffy_close(f);
  }
  return NULL;
}

#ifdef _WIN32
static unsigned __stdcall work_win32(void* arg) {
  (void)work(arg);
  return 0;
}
#endif

int main(void) {
#ifdef _WIN32
  InitializeCriticalSection(&failures_lock);
#endif
  const outcome a_alone = alone(100);
  const outcome b_alone = alone(5000);
  CHECK(a_alone.count == 10 && a_alone.ram == 10 && a_alone.pc == kDone);
  CHECK(a_alone.written == 110);
  CHECK(b_alone.written == 5010);
  /* The same program: only the data differs. */
  CHECK(a_alone.cycles == b_alone.cycles && a_alone.instructions == b_alone.instructions);

  /* Two systems open at once, run in turns, a few cycles at a time. */
  {
    device da = {.base = 100};
    device db = {.base = 5000};
    fluffy_system* a = open_system(&da);
    fluffy_system* b = open_system(&db);
    int a_running = 1;
    int b_running = 1;
    while (a_running || b_running) {
      if (a_running) a_running = run(a, 3) == FLUFFY_STOP_CYCLES;
      if (b_running) b_running = run(b, 7) == FLUFFY_STOP_CYCLES;
    }
    const outcome a_turns = finish(a, &da);
    const outcome b_turns = finish(b, &db);
    CHECK(same(&a_turns, &a_alone));
    CHECK(same(&b_turns, &b_alone));
    /* Closing one leaves the other as it was. */
    fluffy_close(a);
    uint32_t word = 0;
    OK(fluffy_mem_read(b, kRam, &word, 4));
    CHECK(word == 10);
    fluffy_close(b);
  }

  /* Systems on threads of their own, opened, run and closed over and over. */
  {
    worker workers[kThreads];
    for (int i = 0; i < kThreads; ++i) {
      workers[i].base = 1000u * (uint32_t)(i + 1);
      workers[i].expected = alone(workers[i].base);
      workers[i].mismatches = 0;
    }
#ifdef _WIN32
    HANDLE threads[kThreads];
    for (int i = 0; i < kThreads; ++i) {
      threads[i] = (HANDLE)_beginthreadex(NULL, 0, work_win32, &workers[i], 0, NULL);
      CHECK(threads[i] != NULL);
    }
    for (int i = 0; i < kThreads; ++i) {
      if (threads[i] != NULL) {
        CHECK(WaitForSingleObject(threads[i], INFINITE) == WAIT_OBJECT_0);
        CloseHandle(threads[i]);
      }
      CHECK(workers[i].mismatches == 0);
    }
#else
    pthread_t threads[kThreads];
    for (int i = 0; i < kThreads; ++i) {
      CHECK(pthread_create(&threads[i], NULL, work, &workers[i]) == 0);
    }
    for (int i = 0; i < kThreads; ++i) {
      CHECK(pthread_join(threads[i], NULL) == 0);
      CHECK(workers[i].mismatches == 0);
    }
#endif
  }

#ifdef _WIN32
  DeleteCriticalSection(&failures_lock);
#endif
  if (failures != 0) fprintf(stderr, "%d checks failed\n", failures);
  return failures == 0 ? 0 : 1;
}
