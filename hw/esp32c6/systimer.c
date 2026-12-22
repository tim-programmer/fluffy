// SPDX-License-Identifier: Apache-2.0
// The system timer probe for the ESP32-C6 HP CPU: its two counters, three alarms and their
// interrupts. It writes (tag, value) pairs to `signature`, and ends at `done`, as the CPU probe
// does. Nothing it writes depends on how fast the CPU runs: waits are measured with counter 1,
// and values that vary are written as comparisons.
#include <stdint.h>

extern uint32_t signature[];
extern volatile uint32_t trap_record[4];
extern char vectors[];

#define REG(address) (*(volatile uint32_t*)(uintptr_t)(address))
#define TIMER(offset) REG(0x6000A000u + (offset))
#define CONF TIMER(0x00)
#define OP(unit) TIMER(0x04 + 4u * (unit))
#define LOAD_HI(unit) TIMER(0x0C + 8u * (unit))
#define LOAD_LO(unit) TIMER(0x10 + 8u * (unit))
#define TARGET_HI(alarm) TIMER(0x1C + 8u * (alarm))
#define TARGET_LO(alarm) TIMER(0x20 + 8u * (alarm))
#define TARGET_CONF(alarm) TIMER(0x34 + 4u * (alarm))
#define VALUE_HI(unit) TIMER(0x40 + 8u * (unit))
#define VALUE_LO(unit) TIMER(0x44 + 8u * (unit))
#define COMP_LOAD(alarm) TIMER(0x50 + 4u * (alarm))
#define UNIT_LOAD(unit) TIMER(0x5C + 4u * (unit))
#define INT_ENA TIMER(0x64)
#define INT_RAW TIMER(0x68)
#define INT_CLR TIMER(0x6C)
#define INT_ST TIMER(0x70)
#define REAL_LO(alarm) TIMER(0x74 + 8u * (alarm))
#define REAL_HI(alarm) TIMER(0x78 + 8u * (alarm))
#define kUnit0 (1u << 30)
#define kUnit1 (1u << 29)
#define kAlarm(n) (1u << (24 - (n)))
#define kPeriodic (1u << 30)
#define kOnUnit1 (1u << 31)
#define kUpdate (1u << 30)
#define kValid (1u << 29)
#define SOURCE(alarm) (57u + (alarm))
#define MATRIX(source) REG(0x60010000u + 4u * (source))
#define MATRIX_STATUS1 REG(0x60010138u)
#define LINE_ENABLE REG(0x600C5000u)
#define LINE_PRIORITY(line) REG(0x600C500Cu + 4u * (line))

#define CSR_READ(name)                                 \
  ({                                                   \
    uint32_t value_;                                   \
    __asm__ volatile("csrr %0, " #name : "=r"(value_)); \
    value_;                                            \
  })
#define CSR_WRITE(name, value) __asm__ volatile("csrw " #name ", %0" ::"r"(value))

static void put(uint32_t tag, uint32_t value) {
  uint32_t n = signature[0];
  signature[1 + 2 * n] = tag;
  signature[2 + 2 * n] = value;
  signature[0] = n + 1;
}

void fatal(void) {
  for (unsigned i = 0; i < 3; ++i) put(0x7FFFFFFE, trap_record[i]);
  for (;;) {
  }
}

static uint64_t now(unsigned unit) {
  OP(unit) = kUpdate;
  while ((OP(unit) & kValid) == 0) {
  }
  const uint32_t low = VALUE_LO(unit);
  return (uint64_t)VALUE_HI(unit) << 32 | low;
}

static void set_unit(unsigned unit, uint64_t value) {
  LOAD_HI(unit) = (uint32_t)(value >> 32);
  LOAD_LO(unit) = (uint32_t)value;
  UNIT_LOAD(unit) = 1;
}

static void set_target(unsigned alarm, uint64_t value) {
  TARGET_HI(alarm) = (uint32_t)(value >> 32);
  TARGET_LO(alarm) = (uint32_t)value;
  COMP_LOAD(alarm) = 1;
}

// Waits for counter 1 to count `ticks`.
static void wait(uint32_t ticks) {
  const uint64_t start = now(1);
  while (now(1) - start < ticks) {
  }
}

// Counter 1 runs, counter 0 holds 1000, and the alarms are off with nothing pending. Counter 0
// runs for a while first, as an alarm sees its mode change only when its counter ticks.
static void quiesce(void) {
  CONF = kUnit0 | kUnit1;
  INT_ENA = 0;
  for (unsigned alarm = 0; alarm < 3; ++alarm) {
    TARGET_CONF(alarm) = 0;
    set_target(alarm, 0);
  }
  wait(100);
  CONF = kUnit1;
  set_unit(0, 1000);
  INT_CLR = 7;
  wait(100);
}

static volatile uint32_t entries;
static volatile uint32_t causes[4];

// Clears the alarm that the line stands for: line 9 is alarm 0, and so on.
void irq(uint32_t cause) {
  const uint32_t n = entries;
  if (n < 4) causes[n] = cause;
  entries = n + 1;
  INT_CLR = 1u << ((cause & 31) - 9);
  (void)INT_ST;
  if (n >= 8) LINE_ENABLE = 0;
}

int main(void) {
  signature[0] = 0;
  CSR_WRITE(mtvec, (uint32_t)(uintptr_t)vectors);

  // 1: what each register holds after ones and then zeros are written. The operation and load
  // registers are left out, and CONF is written last, with nothing for it to start.
  put(0x54000000, CONF);
  CONF = 0;
  for (uint32_t offset = 0x0C; offset <= 0x88; offset += 4) {
    if ((offset >= 0x50 && offset <= 0x60) || (offset >= 0x68 && offset <= 0x70)) continue;
    volatile uint32_t* reg = &TIMER(offset);
    *reg = 0xFFFFFFFF;
    put(0x54000100 | offset, *reg);
    *reg = 0;
    put(0x54000200 | offset, *reg);
  }
  for (uint32_t offset = 0x50; offset <= 0x60; offset += 4) put(0x54000100 | offset, TIMER(offset));
  CONF = 0xFFFFFFFF;
  put(0x54000001, CONF);
  CONF = 0;
  put(0x54000002, CONF);
  quiesce();

  // 2: reading a counter. Counter 0 is stopped.
  set_unit(0, 0x123456789ABCDull);
  put(0x54100000, VALUE_LO(0) == 0x6789ABCD);  // Not yet: only an update copies it.
  now(0);
  put(0x54100001, VALUE_HI(0));
  put(0x54100002, VALUE_LO(0));
  put(0x54100003, OP(0));
  put(0x54100004, OP(0));
  OP(0) = 0;
  put(0x54100005, OP(0));
  OP(0) = kValid;
  put(0x54100006, OP(0));
  wait(1000);
  put(0x54100007, now(0) == 0x123456789ABCDull);
  LOAD_LO(0) = 5;  // Not loaded.
  LOAD_HI(0) = 5;
  put(0x54100008, now(0) == 0x123456789ABCDull);
  UNIT_LOAD(0) = 0;
  put(0x54100009, now(0) == 0x123456789ABCDull);
  UNIT_LOAD(0) = 1;
  put(0x5410000A, now(0) == 0x500000005ull);
  put(0x5410000B, UNIT_LOAD(0));
  // Running: it counts, goes on from a new value, and wraps at 52 bits.
  CONF = kUnit0 | kUnit1;
  uint64_t start = now(0);
  wait(1000);
  uint64_t passed = now(0) - start;
  put(0x54100010, passed >= 1000 && passed < 1200);
  set_unit(0, 70000);
  passed = now(0) - 70000;
  put(0x54100011, passed < 200);
  set_unit(0, 0xFFFFFFFFFFF00ull);
  wait(1000);
  passed = now(0);
  put(0x54100013, passed >= 700 && passed < 1000);
  // CPU cycles for each ten ticks, rounded.
  CSR_WRITE(0x7E0, 1);
  CSR_WRITE(0x7E1, 1);
  start = now(1);
  uint32_t cycles = CSR_READ(0x7E2);
  while ((passed = now(1) - start) < 16000) {
  }
  cycles = CSR_READ(0x7E2) - cycles;
  put(0x54100020, (cycles * 10 + (uint32_t)passed / 2) / (uint32_t)passed);
  quiesce();

  // 3: when an alarm fires, with counter 0 stopped at 1000. Each value is INT_RAW once the
  // alarm is on, once cleared, and once the target is loaded again.
  static const uint16_t targets[] = {999, 1000, 1001, 0};
  for (unsigned i = 0; i < 4; ++i) {
    const uint32_t tag = 0x54200000 | i << 8;
    set_target(0, targets[i]);
    put(tag, REAL_LO(0));
    wait(100);
    put(tag | 1, INT_RAW);
    CONF = kUnit1 | kAlarm(0);
    wait(100);
    put(tag | 2, INT_RAW);
    INT_CLR = 1;
    wait(100);
    put(tag | 3, INT_RAW);
    COMP_LOAD(0) = 1;
    wait(100);
    put(tag | 4, INT_RAW);
    INT_CLR = 1;
    CONF = kUnit1;
    wait(100);
    CONF = kUnit1 | kAlarm(0);
    wait(100);
    put(tag | 5, INT_RAW);
    quiesce();
  }
  // The stopped counter is loaded: below the target, at it, past it and below it again.
  set_target(0, 2000);
  CONF = kUnit1 | kAlarm(0);
  static const uint16_t values[] = {1999, 2000, 2001, 3000, 1000, 3000};
  for (unsigned i = 0; i < 6; ++i) {
    set_unit(0, values[i]);
    wait(100);
    put(0x54210000 | i, INT_RAW);
    INT_CLR = 1;
    wait(100);
  }
  // A new target that is written but not loaded, then loaded.
  TARGET_LO(0) = 500;
  wait(100);
  put(0x54210010, INT_RAW);
  put(0x54210011, REAL_LO(0));
  COMP_LOAD(0) = 1;
  wait(100);
  put(0x54210012, INT_RAW);
  put(0x54210013, REAL_LO(0));
  quiesce();

  // 4: the counter runs up to a target, and past it.
  set_unit(0, 0);
  set_target(0, 4000);
  CONF = kUnit0 | kUnit1 | kAlarm(0);
  wait(2000);
  put(0x54300000, INT_RAW);
  wait(4000);
  put(0x54300001, INT_RAW);
  put(0x54300002, INT_ST);
  INT_ENA = 1;
  put(0x54300003, INT_ST);
  INT_ENA = 2;
  put(0x54300004, INT_ST);
  INT_RAW = 1;  // Writing it does not clear it, or does.
  wait(100);
  put(0x54300005, INT_RAW);
  INT_CLR = 6;
  wait(100);
  put(0x54300006, INT_RAW);
  INT_CLR = 1;
  wait(100);
  put(0x54300007, INT_RAW);
  put(0x54300008, INT_CLR);
  wait(4000);
  put(0x54300009, INT_RAW);
  quiesce();
  // An alarm that is off as its target passes, then on.
  set_unit(0, 0);
  set_target(0, 1000);
  CONF = kUnit0 | kUnit1;
  wait(2000);
  put(0x54300010, INT_RAW);
  CONF = kUnit0 | kUnit1 | kAlarm(0);
  wait(100);
  put(0x54300011, INT_RAW);
  quiesce();
  // Alarm 1 watches counter 1, and counter 0 is stopped below the target.
  start = now(1);
  TARGET_CONF(1) = kOnUnit1;
  set_target(1, start + 4000);
  CONF = kUnit1 | kAlarm(1);
  wait(1000);
  put(0x54300020, INT_RAW);
  wait(4000);
  put(0x54300021, INT_RAW);
  quiesce();

  // When an alarm that has fired and been cleared fires again, with the counter still running
  // and past the target.
  for (unsigned way = 0; way < 8; ++way) {
    set_unit(0, 0);
    set_target(0, 1000);
    CONF = kUnit0 | kUnit1 | kAlarm(0);
    wait(2000);
    INT_CLR = 1;
    wait(100);
    switch (way) {
      case 0: COMP_LOAD(0) = 1; break;
      case 1:
        CONF = kUnit0 | kUnit1;
        wait(100);
        CONF = kUnit0 | kUnit1 | kAlarm(0);
        break;
      case 2: set_unit(0, 5000); break;
      case 3: set_target(0, 500); break;
      case 4:
        CONF = kUnit1 | kAlarm(0);
        wait(100);
        CONF = kUnit0 | kUnit1 | kAlarm(0);
        break;
      case 5: TARGET_CONF(0) = 5; break;
      case 6:
        INT_ENA = 1;
        INT_ENA = 0;
        break;
      case 7: set_unit(0, 0); break;
    }
    wait(200);
    put(0x54310000 | way, INT_RAW);
    wait(2000);
    put(0x54310010 | way, INT_RAW);
    quiesce();
  }
  // The counter jumps past a target.
  set_unit(0, 0);
  set_target(0, 100000);
  CONF = kUnit0 | kUnit1 | kAlarm(0);
  wait(100);
  set_unit(0, 200000);
  wait(100);
  put(0x54320000, INT_RAW);
  quiesce();
  // Counter stopped past the target, then started.
  set_target(0, 500);
  CONF = kUnit1 | kAlarm(0);
  wait(100);
  put(0x54320001, INT_RAW);
  CONF = kUnit0 | kUnit1 | kAlarm(0);
  wait(100);
  put(0x54320002, INT_RAW);
  quiesce();
  // Which targets are in the past: a little under and over half of the counter's range away.
  static const uint64_t far[] = {(1ull << 51) - 100000, (1ull << 51) + 100000, (1ull << 52) - 1000};
  for (unsigned i = 0; i < 3; ++i) {
    set_unit(0, 0);
    set_target(0, far[i]);
    CONF = kUnit0 | kUnit1 | kAlarm(0);
    wait(100);
    put(0x54320010 | i, INT_RAW);
    quiesce();
  }

  // 5: periodic alarms, on counter 0 from 0. Each fire is cleared, and the values are the
  // number of them, the first target and the steps between targets.
  set_unit(0, 0);
  TARGET_CONF(0) = kPeriodic | 4000;
  COMP_LOAD(0) = 1;
  put(0x54400000, REAL_LO(0));
  CONF = kUnit0 | kUnit1 | kAlarm(0);
  uint32_t last = 0;
  for (unsigned i = 0; i < 4; ++i) {
    while (INT_RAW == 0) {
    }
    const uint32_t at = (uint32_t)now(0);
    const uint32_t real = REAL_LO(0);
    INT_CLR = 1;
    put(0x54400010 + (i << 4), real - last);
    put(0x54400011 + (i << 4), at >= 4000 * (i + 1) && at < 4000 * (i + 1) + 200);
    last = real;
  }
  // Not cleared for three periods: is anything lost, and does the target keep moving?
  wait(12000);
  put(0x54400050, INT_RAW);
  INT_CLR = 1;
  wait(100);
  put(0x54400051, INT_RAW);
  put(0x54400052, REAL_LO(0) - last);
  // The period changes while it runs, without and then with a load.
  TARGET_CONF(0) = kPeriodic | 1000;
  put(0x54400053, REAL_LO(0) - last);
  uint32_t fires = 0;
  start = now(1);
  while (now(1) - start < 8000) {
    if (INT_RAW) {
      ++fires;
      INT_CLR = 1;
    }
  }
  put(0x54400054, fires);
  COMP_LOAD(0) = 1;
  start = now(0);
  fires = REAL_LO(0) - (uint32_t)start;
  put(0x54400055, fires > 500 && fires <= 1000);
  fires = 0;
  INT_CLR = 1;
  start = now(1);
  while (now(1) - start < 8500) {
    if (INT_RAW) {
      ++fires;
      INT_CLR = 1;
    }
  }
  put(0x54400056, fires);
  quiesce();
  // Counter 0 starts late: is the first target from the load, or from the alarm going on?
  set_unit(0, 0);
  TARGET_CONF(0) = kPeriodic | 4000;
  COMP_LOAD(0) = 1;
  CONF = kUnit0 | kUnit1;
  wait(2000);
  put(0x54400060, REAL_LO(0));
  CONF = kUnit0 | kUnit1 | kAlarm(0);
  wait(100);
  put(0x54400061, REAL_LO(0));
  put(0x54400062, INT_RAW);
  wait(2400);
  put(0x54400063, INT_RAW);
  wait(2000);
  put(0x54400064, INT_RAW);
  quiesce();
  // It goes on after the target has passed by several periods.
  set_unit(0, 0);
  TARGET_CONF(0) = kPeriodic | 4000;
  COMP_LOAD(0) = 1;
  CONF = kUnit0 | kUnit1;
  wait(14000);
  CONF = kUnit0 | kUnit1 | kAlarm(0);
  wait(100);
  put(0x54400070, INT_RAW);
  put(0x54400071, REAL_LO(0));
  quiesce();

  // As the reference manual starts one: the counter runs, the period is loaded in target mode,
  // and then the mode changes. Values are the target less the count at each step.
  for (unsigned way = 0; way < 4; ++way) {
    const uint32_t tag = 0x54410000 | way << 8;
    set_unit(0, 0);
    CONF = kUnit0 | kUnit1;
    wait(2000);
    if (way == 1) set_target(0, 7000);
    if (way != 2) TARGET_CONF(0) = 4000;
    if (way == 2) TARGET_CONF(0) = kPeriodic | 4000;
    COMP_LOAD(0) = 1;
    wait(100);
    put(tag, REAL_LO(0));
    uint32_t before = (uint32_t)now(0);
    TARGET_CONF(0) = kPeriodic | 4000;
    wait(100);
    uint32_t real = REAL_LO(0);
    put(tag | 1, real - before >= 4000 && real - before < 4100);
    if (way == 3) wait(1000);
    before = (uint32_t)now(0);
    CONF = kUnit0 | kUnit1 | kAlarm(0);
    wait(100);
    real = REAL_LO(0);
    put(tag | 2, real - before >= 4000 && real - before < 4100);
    put(tag | 3, real - before >= 2900 && real - before < 3100);
    put(tag | 4, INT_RAW);
    INT_CLR = 1;
    while (INT_RAW == 0 && (uint32_t)now(0) - before < 20000) {
    }
    const uint32_t fired = (uint32_t)now(0);
    put(tag | 5, fired - real < 100);
    put(tag | 6, REAL_LO(0) - real);
    INT_CLR = 1;
    // Off for over two periods, then on.
    CONF = kUnit0 | kUnit1;
    wait(10000);
    put(tag | 7, REAL_LO(0));  // Zero while the alarm is off.
    put(tag | 8, INT_RAW);
    before = (uint32_t)now(0);
    CONF = kUnit0 | kUnit1 | kAlarm(0);
    wait(100);
    put(tag | 9, INT_RAW);
    put(tag | 10, REAL_LO(0) - before >= 4000 && REAL_LO(0) - before < 4100);
    put(tag | 11, (REAL_LO(0) - real) % 4000 == 0);
    // The counter stops for a while, and goes back to 0.
    INT_CLR = 1;
    real = REAL_LO(0);
    set_unit(0, 0);
    wait(100);
    put(tag | 12, INT_RAW);
    put(tag | 13, REAL_LO(0) - real);
    // The mode set again while it runs.
    before = (uint32_t)now(0);
    TARGET_CONF(0) = 4000;
    wait(100);
    put(tag | 14, INT_RAW);
    TARGET_CONF(0) = kPeriodic | 4000;
    wait(100);
    put(tag | 15, REAL_LO(0) - before >= 4000 && REAL_LO(0) - before < 4300);
    quiesce();
  }

  // Started with counter 0 stopped at 1000: the period loaded in target mode or not, and the
  // alarm on as the counter starts or later. The targets are exact.
  for (unsigned way = 0; way < 4; ++way) {
    const uint32_t tag = 0x54420000 | way << 8;
    TARGET_CONF(0) = 4000;
    if ((way & 1) == 0) COMP_LOAD(0) = 1;
    TARGET_CONF(0) = kPeriodic | 4000;
    wait(20);
    CONF = way < 2 ? kUnit0 | kUnit1 | kAlarm(0) : kUnit0 | kUnit1;
    wait(500);
    put(tag, INT_RAW);
    COMP_LOAD(0) = 1;
    CONF = kUnit0 | kUnit1 | kAlarm(0);
    wait(100);
    put(tag | 1, INT_RAW);
    put(tag | 2, REAL_LO(0));
    INT_CLR = 1;
    wait(5000);
    put(tag | 3, INT_RAW);
    put(tag | 4, REAL_LO(0));
    // The mode goes off and on while the counter is stopped, which restarts nothing.
    CONF = kUnit1 | kAlarm(0);
    TARGET_CONF(0) = 4000;
    wait(100);
    put(tag | 5, REAL_LO(0));
    TARGET_CONF(0) = kPeriodic | 4000;
    wait(100);
    CONF = kUnit0 | kUnit1 | kAlarm(0);
    wait(100);
    put(tag | 6, REAL_LO(0));
    quiesce();
  }

  // 6: the interrupts, sources 57 to 59, on lines 9 to 11.
  for (unsigned alarm = 0; alarm < 3; ++alarm) {
    MATRIX(SOURCE(alarm)) = 9 + alarm;
    LINE_PRIORITY(9 + alarm) = 1;
  }
  LINE_ENABLE = 7u << 9;
  CSR_WRITE(mie, 0xFFFFFFFF);
  set_unit(0, 0);
  set_target(0, 3000);
  set_target(1, 1000);
  set_target(2, 2000);
  INT_ENA = 5;
  CONF = kUnit0 | kUnit1 | kAlarm(0) | kAlarm(1) | kAlarm(2);
  wait(4000);
  put(0x54500000, INT_RAW);
  put(0x54500001, INT_ST);
  put(0x54500002, MATRIX_STATUS1);
  put(0x54500003, CSR_READ(mip));
  INT_ENA = 7;
  wait(100);  // The matrix shows it a little later.
  put(0x54500004, MATRIX_STATUS1);
  __asm__ volatile("csrsi mstatus, 8");
  wait(100);
  __asm__ volatile("csrci mstatus, 8");
  put(0x54500005, entries);
  for (unsigned i = 0; i < 3; ++i) put(0x54500010 | i, causes[i]);
  put(0x54500006, INT_RAW);
  put(0x54500007, MATRIX_STATUS1);
  // WFI until an alarm, with interrupts off and then on.
  CONF = kUnit0 | kUnit1 | kAlarm(0);
  entries = 0;
  set_unit(0, 0);
  set_target(0, 4000);
  __asm__ volatile("wfi");
  put(0x54500020, now(0) >= 4000 && now(0) < 4400);
  put(0x54500021, entries);
  put(0x54500022, CSR_READ(mip));
  INT_CLR = 1;
  (void)INT_ST;
  set_unit(0, 0);
  set_target(0, 4000);
  __asm__ volatile("csrsi mstatus, 8");
  while (entries == 0) __asm__ volatile("wfi");
  __asm__ volatile("csrci mstatus, 8");
  put(0x54500023, now(0) >= 4000 && now(0) < 4400);
  put(0x54500024, entries);
  put(0x54500025, causes[0]);

  put(0x7FFFFFFF, 0x600DF00D);
  return 0;
}
