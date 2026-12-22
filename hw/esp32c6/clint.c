// SPDX-License-Identifier: Apache-2.0
// The probe for the ESP32-C6 HP CPU's own interrupts, the CLINT at 0x20001800: a software and a
// timer interrupt for each of machine and user mode, on lines 3, 7, 0 and 4. It takes them all in
// machine mode. It writes (tag, value) pairs to `signature`, and ends at `done`, as the CPU
// probe does.
#include <stdint.h>

extern uint32_t signature[];
extern volatile uint32_t trap_record[4];
extern char clint_vectors[];

// As intc.S's, but interrupt 0 goes to the base too, where exceptions go.
__asm__(
    ".option push\n.option norvc\n.balign 256\n"
    "clint_vectors: j 1f\n.rept 31\nj irq_entry\n.endr\n"
    "1: csrw mscratch, t0\n"
    "csrr t0, mcause\n"
    "bltz t0, 2f\n"
    "csrr t0, mscratch\n"
    "j trap_entry\n"
    "2: csrr t0, mscratch\n"
    "j irq_entry\n"
    ".option pop\n");

#define REG(address) (*(volatile uint32_t*)(uintptr_t)(address))
#define CLINT(offset) REG(0x20001000u + (offset))
// The machine set at 0x800, and the user set at 0xC00.
#define SIP(user) CLINT(0x800u + 0x400u * (user))
#define TIMECTL(user) CLINT(0x804u + 0x400u * (user))
#define TIME_LO(user) CLINT(0x808u + 0x400u * (user))
#define TIME_HI(user) CLINT(0x80Cu + 0x400u * (user))
#define TIMECMP_LO(user) CLINT(0x810u + 0x400u * (user))
#define TIMECMP_HI(user) CLINT(0x814u + 0x400u * (user))
#define kCount 1u     // MTCE: the counter runs.
#define kEnable 2u    // MTIE and UTIE.
#define kPending 4u   // MTIP and UTIP.
#define kOverflow 8u  // MTOF and UTOF.

#define MATRIX(source) REG(0x60010000u + 4u * (source))
#define I_ENABLE REG(0x600C5000u)
#define I_TYPE REG(0x600C5004u)
#define I_PENDING REG(0x600C5008u)
#define I_PRIORITY(line) REG(0x600C500Cu + 4u * (line))
#define I_THRESHOLD REG(0x600C508Cu)
#define SOFTWARE(n) REG(0x600C5090u + 4u * (n))
#define P_PENDING REG(0x2000100Cu)
#define P_CLAIM REG(0x20001094u)
#define P_THRESHOLD REG(0x20001090u)
#define TIMER(offset) REG(0x6000A000u + (offset))

#define CSR_READ(name)                                  \
  ({                                                    \
    uint32_t value_;                                    \
    __asm__ volatile("csrr %0, " #name : "=r"(value_)); \
    value_;                                             \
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

static void interrupts_on(void) { __asm__ volatile("csrsi mstatus, 8"); }
static void interrupts_off(void) { __asm__ volatile("csrci mstatus, 8"); }

static void pause(void) {
  for (volatile int i = 0; i < 64; ++i) {
  }
}

// The system timer's counter 0: 16 MHz.
static uint32_t ticks(void) {
  TIMER(0x04) = 1u << 30;
  pause();
  return TIMER(0x44);
}

static void set_time(uint32_t high, uint32_t low) {
  TIME_LO(0) = 0;
  TIME_HI(0) = high;
  TIME_LO(0) = low;
}
static void set_compare(unsigned user, uint32_t high, uint32_t low) {
  TIMECMP_HI(user) = high;
  TIMECMP_LO(user) = low;
}

#define kEntries 8
static volatile uint32_t entries;
static volatile uint32_t seen[kEntries][3];

// Stops the source of the interrupt taken.
void irq(uint32_t cause) {
  const uint32_t n = entries;
  if (n < kEntries) {
    seen[n][0] = cause;
    seen[n][1] = CSR_READ(mip);
    seen[n][2] = TIMECTL(0) | TIMECTL(1) << 8;
  }
  entries = n + 1;
  switch (cause & 31) {
    case 0: SIP(1) = 0; break;
    case 3: SIP(0) = 0; break;
    case 4: TIMECTL(1) &= ~kEnable; break;
    case 7: TIMECTL(0) &= ~kEnable; break;
    case 9: SOFTWARE(0) = 0; break;
    case 31: SOFTWARE(1) = 0; break;
    default: break;
  }
  pause();
  if (n >= kEntries) CSR_WRITE(mie, 0);
}

static void quiesce(void) {
  interrupts_off();
  for (unsigned user = 0; user < 2; ++user) {
    SIP(user) = 0;
    TIMECTL(user) = 0;
    set_compare(user, 0xFFFFFFFF, 0xFFFFFFFF);
  }
  set_time(0, 0);
  SOFTWARE(0) = 0;
  SOFTWARE(1) = 0;
  MATRIX(22) = 9;
  MATRIX(23) = 31;
  I_ENABLE = 0;
  I_TYPE = 0;
  I_THRESHOLD = 0;
  P_THRESHOLD = 0;
  for (unsigned line = 0; line < 32; ++line) I_PRIORITY(line) = 0;
  CSR_WRITE(mie, 0xFFFFFFFF);
  CSR_WRITE(mideleg, 0);
  pause();
  entries = 0;
}

static void snap(uint32_t tag) {
  pause();
  put(tag | 0, CSR_READ(mip));
  put(tag | 1, TIMECTL(0));
  put(tag | 2, TIMECTL(1));
  put(tag | 3, I_PENDING);
  put(tag | 4, P_PENDING);
  put(tag | 5, P_CLAIM);
}

static void take(uint32_t tag) {
  entries = 0;
  interrupts_on();
  for (int i = 0; i < 12; ++i) pause();
  interrupts_off();
  put(tag | 0x10, entries);
  for (uint32_t i = 0; i < entries && i < kEntries; ++i) {
    for (uint32_t j = 0; j < 3; ++j) put(tag | (0x20 + (i << 4)) | j, seen[i][j]);
  }
}

// All four pending.
static void raise_all(void) {
  set_time(0, 100);
  for (unsigned user = 0; user < 2; ++user) {
    set_compare(user, 0, 50);
    TIMECTL(user) = kEnable;
    SIP(user) = 1;
  }
  TIMECTL(0) = kCount | kEnable;
  pause();
}

int main(void) {
  signature[0] = 0;
  CSR_WRITE(mtvec, (uint32_t)(uintptr_t)clint_vectors);
  CSR_WRITE(mie, 0);

  // 1: the registers from reset, and what they hold after ones and then zeros.
  for (uint32_t offset = 0x800; offset < 0x818; offset += 4) put(0x56000000 | offset, CLINT(offset));
  for (uint32_t offset = 0xC00; offset < 0xC18; offset += 4) put(0x56000000 | offset, CLINT(offset));
  for (uint32_t set = 0x800; set <= 0xC00; set += 0x400) {
    for (uint32_t offset = set; offset < set + 0x18; offset += 4) {
      if (offset == set + 4) continue;  // TIMECTL, below.
      CLINT(offset) = 0xFFFFFFFF;
      pause();
      put(0x56010000 | offset, CLINT(offset));
      CLINT(offset) = 0;
      pause();
      put(0x56020000 | offset, CLINT(offset));
    }
  }
  quiesce();
  CSR_WRITE(mie, 0);
  for (unsigned user = 0; user < 2; ++user) {
    for (uint32_t bit = 0; bit < 6; ++bit) {  // Nothing is past, so what sticks is storage.
      TIMECTL(user) = 1u << bit;
      pause();
      put(0x56030000 | user << 8 | bit << 4, TIMECTL(user));
      put(0x56030001 | user << 8 | bit << 4, TIMECTL(user ^ 1));
      TIMECTL(user) = 0;
      pause();
      put(0x56030002 | user << 8 | bit << 4, TIMECTL(user));
    }
    TIMECTL(user) = 0xFFFFFFF0;
    pause();
    put(0x56030080 | user << 8, TIMECTL(user));
    TIMECTL(user) = 0;
  }
  quiesce();

  // 2: the counter. The user set shows the same one, and cannot write it.
  set_time(0x12345678, 0x9ABCDEF0);
  pause();
  put(0x56100000, TIME_LO(0));
  put(0x56100001, TIME_HI(0));
  put(0x56100002, TIME_LO(1));
  put(0x56100003, TIME_HI(1));
  TIME_LO(1) = 5;
  TIME_HI(1) = 5;
  pause();
  put(0x56100004, TIME_LO(0));
  put(0x56100005, TIME_HI(0));
  TIMECTL(1) = kCount;  // Does not start it.
  pause();
  put(0x56100006, TIME_LO(0));
  TIMECTL(1) = 0;
  // Counts for each 10 ticks of 16 MHz, rounded.
  set_time(0, 0);
  TIMECTL(0) = kCount;
  uint32_t count = TIME_LO(0);
  uint32_t start = ticks();
  while (ticks() - start < 20000) {
  }
  uint32_t passed = ticks() - start;
  count = TIME_LO(0) - count;
  put(0x56100010, (count * 10 + passed / 2) / passed);
  // A write while it runs, and a carry.
  TIME_LO(0) = 0xFFFFFF00;
  for (int i = 0; i < 8; ++i) pause();
  put(0x56100011, TIME_HI(0));
  put(0x56100012, TIME_LO(0) < 0x10000);
  TIME_HI(0) = 7;
  pause();
  put(0x56100013, TIME_HI(0));
  put(0x56100014, TIME_LO(0) < 0x10000);
  TIMECTL(0) = 0;
  pause();
  count = TIME_LO(0);
  pause();
  put(0x56100015, TIME_LO(0) - count);
  // Through WFI, until the counter passes 100000.
  quiesce();
  set_compare(0, 0, 100000);
  start = ticks();
  TIMECTL(0) = kCount | kEnable;
  __asm__ volatile("wfi");
  passed = ticks() - start;
  put(0x56100020, TIME_LO(0) >= 100000 && TIME_LO(0) < 105000);
  put(0x56100021, (passed + 500) / 1000);
  put(0x56100022, CSR_READ(mip));
  quiesce();

  // 3: the comparison: time, compare. The counter runs, so they are well apart.
  static const uint32_t cases[][4] = {
      {0, 0, 0, 0x100000},      {0, 0x100000, 0, 0x80000}, {1, 0, 0, 0xFFFFFFFF},
      {0, 0xFFF00000, 1, 0},    {0x80000000, 0, 0, 1},     {0, 1, 0x80000000, 0},
      {0, 0, 0, 0},             {2, 0, 1, 0xF0000000},     {1, 0xF0000000, 2, 0},
  };
  for (unsigned user = 0; user < 2; ++user) {
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
      quiesce();
      set_time(cases[i][0], cases[i][1]);
      set_compare(user, cases[i][2], cases[i][3]);
      TIMECTL(user) = kEnable;
      TIMECTL(0) |= kCount;
      pause();
      put(0x56200000 | user << 8 | i << 4, TIMECTL(user));
      put(0x56200001 | user << 8 | i << 4, CSR_READ(mip));
    }
    // It follows the comparison, the enables, the counter's enable, and mie.
    const uint32_t tag = 0x56210000 | user << 8;
    quiesce();
    set_time(0, 0x100000);
    set_compare(user, 0, 0x1000);
    pause();
    TIMECTL(user) = kEnable;  // Stopped.
    snap(tag | 0x00);
    TIMECTL(0) |= kCount;
    snap(tag | 0x10);
    TIMECTL(0) &= ~kCount;  // Stopped while pending.
    snap(tag | 0x20);
    set_time(0, 0);  // And changes while stopped.
    snap(tag | 0x30);
    set_time(0, 0x100000);
    snap(tag | 0x40);
    TIMECTL(0) |= kCount;
    snap(tag | 0x50);
    set_compare(user, 0, 0x80000000);
    snap(tag | 0x60);
    set_compare(user, 0, 0x1000);
    snap(tag | 0x70);
    set_time(0, 0);
    TIMECTL(0) &= ~kCount;
    set_time(0, 0);
    TIMECTL(0) |= kCount;
    set_compare(user, 0, 0x80000000);
    snap(tag | 0x80);
    set_compare(user, 0, 0);
    CSR_WRITE(mie, 0);
    snap(tag | 0x90);
    CSR_WRITE(mie, 0xFFFFFFFF);
    TIMECTL(user) = user ? kEnable | kPending : kCount | kEnable | kPending;
    snap(tag | 0xA0);
    TIMECTL(user) = user ? 0 : kCount;  // Not enabled.
    snap(tag | 0xB0);
    if (user) TIMECTL(0) = 0;
    TIMECTL(user) = kEnable;
    TIMECTL(user) = 0;
    snap(tag | 0xC0);
  }

  // 4: overflow. The compare values are at their maximum, or zero for the second pass.
  for (unsigned pass = 0; pass < 2; ++pass) {
    const uint32_t tag = 0x56300000 | pass << 8;
    quiesce();
    if (pass) {
      set_compare(0, 0, 0x100000);
      set_compare(1, 0, 0x100000);
    }
    set_time(0xFFFFFFFF, 0xFFFFFF00);
    TIMECTL(1) = kEnable;
    TIMECTL(0) = kCount | kEnable;
    for (int i = 0; i < 8; ++i) pause();
    put(tag | 0, TIME_HI(0));
    snap(tag | 0x10);
    TIMECTL(0) = kEnable;  // Stops, and writes 0 to the flag.
    snap(tag | 0x20);
    TIMECTL(0) = kEnable | kOverflow;
    snap(tag | 0x30);
    TIMECTL(1) = kEnable;
    snap(tag | 0x40);
    TIMECTL(1) = kEnable | kOverflow;
    snap(tag | 0x50);
    TIMECTL(0) = 0;
    TIMECTL(1) = 0;
    snap(tag | 0x60);
  }
  quiesce();  // Written to zero while stopped, or running: no overflow.
  set_time(0xFFFFFFFF, 0xFFFFFFFF);
  set_time(0, 0);
  pause();
  put(0x56310000, TIMECTL(0));
  TIMECTL(0) = kCount;
  set_time(0xFFFFFFFF, 0);
  TIME_HI(0) = 0;
  pause();
  put(0x56310001, TIMECTL(0));

  // With neither timer interrupt enabled, then writing ones and zeros to a flag that is set, with
  // the counter stopped and running.
  for (unsigned running = 0; running < 2; ++running) {
    const uint32_t tag = 0x56320000 | running << 8;
    quiesce();
    set_time(0xFFFFFFFF, 0xFFFFFF00);
    TIMECTL(0) = kCount;
    for (int i = 0; i < 8; ++i) pause();
    put(tag | 0, TIMECTL(0));
    put(tag | 1, TIMECTL(1));
    for (unsigned user = 0; user < 2; ++user) {
      TIMECTL(user) = kOverflow | (user ? 0 : running);
      pause();
      put(tag | user << 4 | 2, TIMECTL(0));
      put(tag | user << 4 | 3, TIMECTL(1));
      TIMECTL(user) = user ? 0 : running;
      pause();
      put(tag | user << 4 | 4, TIMECTL(0));
      put(tag | user << 4 | 5, TIMECTL(1));
    }
  }

  // 5: each interrupt alone, then with mideleg set for it.
  for (unsigned i = 0; i < 4; ++i) {
    for (unsigned delegated = 0; delegated < 2; ++delegated) {
      const uint32_t tag = 0x56400000 | i << 12 | delegated << 11;
      quiesce();
      if (delegated) CSR_WRITE(mideleg, 0xFFFFFFFF);
      if (i < 2) {
        SIP(i) = 1;
      } else {
        set_time(0, 100);
        set_compare(i - 2, 0, 50);
        TIMECTL(i - 2) = kEnable;
        TIMECTL(0) |= kCount;
      }
      snap(tag);
      take(tag | 0x100);
      snap(tag | 0x200);
    }
  }
  quiesce();
  CSR_WRITE(mideleg, 0xFFFFFFFF);
  pause();
  put(0x56410000, CSR_READ(mideleg));

  // 6: the order of all four. Then what masks them: nothing in the controllers, but mie does.
  quiesce();
  raise_all();
  snap(0x56500000);
  take(0x56500100);
  quiesce();
  I_THRESHOLD = 0xFF;
  P_THRESHOLD = 0xF;
  I_TYPE = 0xFFFFFFFF;
  raise_all();
  snap(0x56510000);
  take(0x56510100);
  static const uint32_t masks[] = {0x91, 0x19, 0x11, 0x10, 0x89};
  for (unsigned i = 0; i < 5; ++i) {
    quiesce();
    raise_all();
    CSR_WRITE(mie, masks[i]);
    pause();
    take(0x56520000 | i << 12);
    CSR_WRITE(mie, 0);
  }

  // 7: with two lines from the matrix, at priorities 0 and 15, and with a threshold.
  for (unsigned i = 0; i < 4; ++i) {
    quiesce();
    I_PRIORITY(9) = i == 1 ? 15 : 0;
    I_PRIORITY(31) = i == 2 ? 15 : i == 3 ? 1 : 0;
    I_THRESHOLD = i == 3 ? 1 : 0;
    // Writes to the priorities of the CLINT's lines, which it may use.
    I_PRIORITY(3) = 15;
    I_PRIORITY(4) = 15;
    I_ENABLE = 1u << 9 | 1u << 31;
    SOFTWARE(0) = 1;
    SOFTWARE(1) = 1;
    raise_all();
    snap(0x56600000 | i << 12);
    take(0x56600100 | i << 12);
    SOFTWARE(0) = 0;
  }

  // 8: WFI with interrupts off goes on for each, and is not held up by one that is past.
  quiesce();
  SIP(0) = 1;
  __asm__ volatile("wfi");
  put(0x56700000, CSR_READ(mip));
  quiesce();
  SIP(1) = 1;
  __asm__ volatile("wfi");
  put(0x56700001, CSR_READ(mip));
  // The user timer wakes it, then is taken.
  quiesce();
  set_compare(1, 0, 20000);
  TIMECTL(1) = kEnable;
  TIMECTL(0) = kCount;
  __asm__ volatile("wfi");
  put(0x56700002, CSR_READ(mip));
  put(0x56700003, TIME_LO(1) >= 20000 && TIME_LO(1) < 25000);
  take(0x56700100);
  // A periodic timer: the handler turns it off, so it comes once for each time it is set.
  quiesce();
  TIMECTL(0) = kCount;
  for (uint32_t i = 1; i <= 3; ++i) {
    set_compare(0, 0, i * 20000);
    TIMECTL(0) = kCount | kEnable;
    pause();
    interrupts_on();
    __asm__ volatile("wfi");
    pause();
    interrupts_off();
    put(0x56700200 | i, entries);
    put(0x56700210 | i, TIME_LO(0) / 20000);
  }
  quiesce();

  put(0x7FFFFFFF, 0x600DF00D);
  return 0;
}
