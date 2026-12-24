// SPDX-License-Identifier: Apache-2.0
// The interrupt probe for the ESP32-C6 HP CPU: the interrupt matrix, the CPU's interrupt
// controller at 0x20001000 and how they reach the hart. The sources are the four software
// interrupts in INTPRI, sources 22 to 25. It writes (tag, value) pairs to `signature`, and
// ends at `done`, as the CPU probe does.
#include <stdint.h>

extern uint32_t signature[];
extern volatile uint32_t trap_record[4];
extern volatile uint32_t trap_resume;
extern char vectors[];

#define REG(address) (*(volatile uint32_t*)(uintptr_t)(address))
#define MATRIX(source) REG(0x60010000u + 4u * (source))
#define MATRIX_STATUS REG(0x60010134u)
#define SOFTWARE(n) REG(0x600C5090u + 4u * (n))
#define SOURCE(n) (22u + (n))
// The two sets of controller registers: INTPRI's, on the peripheral bus, and those at
// 0x20001000, which ESP-IDF calls the PLIC. The latter's CONF selects the set that decides. The
// chip resets to INTPRI's, and its ROM selects the other. Built with SELECT_PLIC, the probe does
// so too, and has the names of the two sets exchanged: I_ is always the set in charge.
#define INTPRI(offset) REG(0x600C5000u + (offset))
#define PLIC(offset) REG(0x20001000u + (offset))
#ifndef SELECT_PLIC
#define I_ENABLE INTPRI(0x00)
#define I_TYPE INTPRI(0x04)
#define I_PENDING INTPRI(0x08)
#define I_PRIORITY(line) INTPRI(0x0C + 4u * (line))
#define I_THRESHOLD INTPRI(0x8C)
#define I_CLEAR INTPRI(0xA8)
#define P_ENABLE PLIC(0x00)
#define P_TYPE PLIC(0x04)
#define P_CLEAR PLIC(0x08)
#define P_PENDING PLIC(0x0C)
#define P_PRIORITY(line) PLIC(0x10 + 4u * (line))
#define P_THRESHOLD PLIC(0x90)
#else
#define P_ENABLE INTPRI(0x00)
#define P_TYPE INTPRI(0x04)
#define P_PENDING INTPRI(0x08)
#define P_PRIORITY(line) INTPRI(0x0C + 4u * (line))
#define P_THRESHOLD INTPRI(0x8C)
#define P_CLEAR INTPRI(0xA8)
#define I_ENABLE PLIC(0x00)
#define I_TYPE PLIC(0x04)
#define I_CLEAR PLIC(0x08)
#define I_PENDING PLIC(0x0C)
#define I_PRIORITY(line) PLIC(0x10 + 4u * (line))
#define I_THRESHOLD PLIC(0x90)
#endif
#define M_CONF PLIC(0x3FC)
#define U_CONF PLIC(0x7FC)
#define P_CLAIM REG(0x20001094u)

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
  put(0x7FFFFFFE, trap_record[0]);
  put(0x7FFFFFFE, trap_record[1]);
  put(0x7FFFFFFE, trap_record[2]);
  for (;;) {
  }
}

static void interrupts_on(void) { __asm__ volatile("csrsi mstatus, 8"); }
static void interrupts_off(void) { __asm__ volatile("csrci mstatus, 8"); }

static void pause(void) {
  for (volatile int i = 0; i < 64; ++i) {
  }
}

// What the handler saw, for the first entries of a test.
#define kEntries 4
static volatile uint32_t entries;
#define kFields 6
static volatile uint32_t seen[kEntries][kFields];
// What the handler does: bit n clears software interrupt n once taken from the line in
// clear_line[n]; kClearIntpri and kClearPlic also pulse CLEAR for the line in one set of
// registers; entries past give_up clear all.
#define kClearIntpri 0x100u
#define kClearPlic 0x200u
#define kClearEdge (kClearIntpri | kClearPlic)
static volatile uint32_t action;
static volatile uint32_t clear_line[4];
static volatile uint32_t give_up;
static volatile uint32_t read_claim;
// Called with the line, if set, before the handler acts.
static void (*volatile in_handler)(uint32_t line);

static void clear(uint32_t lines) {
  I_CLEAR = lines;
  I_CLEAR = 0;
  P_CLEAR = lines;
  P_CLEAR = 0;
}

void irq(uint32_t cause) {
  const uint32_t n = entries;
  const uint32_t line = cause & 31;
  if (n < kEntries) {
    seen[n][0] = cause;
    seen[n][1] = CSR_READ(mstatus);
    seen[n][2] = CSR_READ(mip);
    seen[n][3] = I_PENDING;
    seen[n][4] = P_PENDING;
    seen[n][5] = read_claim ? P_CLAIM : (I_THRESHOLD | P_THRESHOLD << 16);
  }
  entries = n + 1;
  if (in_handler) in_handler(line);
  for (unsigned i = 0; i < 4; ++i) {
    if ((action & (1u << i)) && clear_line[i] == line) SOFTWARE(i) = 0;
  }
  if (action & kClearIntpri) {
    I_CLEAR = 1u << line;
    I_CLEAR = 0;
  }
  if (action & kClearPlic) {
    P_CLEAR = 1u << line;
    P_CLEAR = 0;
  }
  if (n + 1 >= give_up) {
    for (unsigned i = 0; i < 4; ++i) SOFTWARE(i) = 0;
    I_ENABLE = 0;
    P_ENABLE = 0;
  }
}

static void quiesce(void) {
  interrupts_off();
  I_ENABLE = 0;
  P_ENABLE = 0;
  for (unsigned i = 0; i < 4; ++i) {
    SOFTWARE(i) = 0;
    MATRIX(SOURCE(i)) = 0;
    clear_line[i] = 0xFF;
  }
  I_TYPE = 0;
  P_TYPE = 0;
  clear(0xFFFFFFFF);
  I_THRESHOLD = 0;
  P_THRESHOLD = 0;
  for (unsigned line = 0; line < 32; ++line) {
    I_PRIORITY(line) = 0;
    P_PRIORITY(line) = 0;
  }
  CSR_WRITE(mie, 0xFFFFFFFF);
  entries = 0;
  action = 0;
  give_up = 8;
  read_claim = 0;
  in_handler = 0;
  for (unsigned i = 0; i < kEntries; ++i) {
    for (unsigned j = 0; j < kFields; ++j) seen[i][j] = 0;
  }
}

// The state that can be seen without taking an interrupt.
static void snap(uint32_t tag) {
  put(tag | 0, CSR_READ(mip));
  put(tag | 1, I_PENDING);
  put(tag | 2, P_PENDING);
  put(tag | 3, MATRIX_STATUS);
  put(tag | 4, entries);
}

// Interrupts on for a moment, then what the handler saw.
static void take(uint32_t tag) {
  interrupts_on();
  pause();
  interrupts_off();
  put(tag | 0x10, entries);
  for (uint32_t i = 0; i < entries && i < kEntries; ++i) {
    for (uint32_t j = 0; j < kFields; ++j) put(tag | (0x20 + (i << 4)) | j, seen[i][j]);
  }
  snap(tag | 0x80);
}

// Which bits of a register can be written, then what it reads after writing zero.
static void mask(uint32_t tag, volatile uint32_t* reg) {
  const uint32_t old = *reg;
  *reg = 0xFFFFFFFF;
  put(tag, *reg);
  *reg = 0;
  put(tag | 1, *reg);
  *reg = old;
}

static void set_type(uint32_t lines) {
  I_TYPE = lines;
  P_TYPE = lines;
}

// Routes a software interrupt to a line, with the same priority and enable in both sets.
static void route(unsigned software, unsigned line, uint32_t priority) {
  MATRIX(SOURCE(software)) = line;
  I_PRIORITY(line) = priority;
  P_PRIORITY(line) = priority;
  I_ENABLE |= 1u << line;
  P_ENABLE |= 1u << line;
  clear_line[software] = line;
  action |= 1u << software;
}

static void pulse_source(void) {
  SOFTWARE(0) = 1;
  pause();
  SOFTWARE(0) = 0;
  pause();
}

// Leaves line 9 with a latched edge and its source low.
static void latch_edge(void) {
  route(0, 9, 1);
  set_type(1u << 9);
  pulse_source();
  action = 0;
  give_up = 2;
}

// Handlers. Clearing MPIE makes MRET return with interrupts off.
static void return_masked(uint32_t line) {
  (void)line;
  __asm__ volatile("csrc mstatus, %0" ::"r"(0x80));
}
static void hold_clear(uint32_t line) { I_CLEAR = 1u << line; }
static void clear_other(uint32_t line) {
  (void)line;
  I_CLEAR = 1u << 10;
  I_CLEAR = 0;
  pause();
  put(0x53600100, I_PENDING);
  return_masked(line);
}
static void clear_twice(uint32_t line) {
  I_CLEAR = 1u << line;
  I_CLEAR = 0;
  pulse_source();
  put(0x53600110, I_PENDING);  // A new edge since the clear.
  I_CLEAR = 1u << line;
  I_CLEAR = 0;
  pause();
  put(0x53600111, I_PENDING);
  return_masked(line);
}
static void claim_only(uint32_t line) {
  put(0x53600120, P_CLAIM);
  put(0x53600121, I_PENDING);
  return_masked(line);
}
static void complete_only(uint32_t line) {
  P_CLAIM = line;
  pause();
  put(0x53600130, I_PENDING);
  return_masked(line);
}

static void clear_intpri(uint32_t lines) {
  I_CLEAR = lines;
  pause();
  I_CLEAR = 0;
  pause();
}

static void complete(uint32_t line) {
  P_CLAIM = line;
  pause();
}

// Takes the pending interrupt, whose handler is `handler`, and returns with interrupts off.
static void take_with(void (*handler)(uint32_t)) {
  in_handler = handler;
  give_up = 8;
  action = 0;
  interrupts_on();
  pause();
  interrupts_off();
}

#ifdef SELECT_PLIC
static volatile uint32_t taken_at;
static void note_time(uint32_t line) {
  (void)line;
  if (entries == 1) taken_at = CSR_READ(0x7E2);
}

// Writes `value` to `reg` with interrupts on, and gives the cycles until the handler notes the
// time.
static uint32_t cycles_after(volatile uint32_t* reg, uint32_t value) {
  pause();
  in_handler = note_time;
  interrupts_on();
  pause();
  const uint32_t start = CSR_READ(0x7E2);
  *reg = value;
  pause();
  interrupts_off();
  return taken_at - start;
}

// A line is pending when `reg` is written, and the next instruction turns interrupts on.
static void hide(uint32_t tag, volatile uint32_t* reg, uint32_t value) {
  __asm__ volatile(
      "sw %1, 0(%0); csrsi mstatus, 8; .rept 32; nop; .endr; csrci mstatus, 8" ::"r"(reg),
      "r"(value)
      : "memory");
  put(tag, entries);
  quiesce();
}

static void pending_line(void) {
  route(0, 9, 2);
  I_THRESHOLD = 1;
  P_THRESHOLD = 1;
  SOFTWARE(0) = 1;
  pause();
}

// 20: the selection, and how soon a change to the set in charge acts.
static void selection(void) {
  mask(0x54000000, &M_CONF);
  mask(0x54000010, &U_CONF);
  for (uint32_t conf = 0; conf < 4; ++conf) {
    // The machine's CONF and user mode's, with a line enabled in one set and then the other.
    for (unsigned set = 0; set < 2; ++set) {
      M_CONF = conf & 1;
      U_CONF = conf >> 1;
      route(0, 9, 1);
      if (set == 0) INTPRI(0) = 0;
      if (set == 1) PLIC(0) = 0;
      SOFTWARE(0) = 1;
      take(0x54100000 | conf << 12 | set << 8);
      quiesce();
    }
  }
  for (uint32_t conf = 0; conf < 2; ++conf) {
    const uint32_t tag = 0x54200000 | conf << 8;
    M_CONF = conf;
    volatile uint32_t* const set = conf ? &PLIC(0) : &INTPRI(0);
    volatile uint32_t* const priorities = conf ? &PLIC(0x10) : &INTPRI(0x0C);
    volatile uint32_t* const threshold = conf ? &PLIC(0x90) : &INTPRI(0x8C);
    pending_line();
    hide(tag | 0, threshold, 5);
    pending_line();
    hide(tag | 1, set, 0);
    pending_line();
    hide(tag | 2, &priorities[9], 0);
    pending_line();
    hide(tag | 3, &SOFTWARE(0), 0);
    pending_line();
    *threshold = 5;
    put(tag | 0x10, cycles_after(threshold, 1));
    quiesce();
    pending_line();
    *set = 0;
    put(tag | 0x11, cycles_after(set, 1u << 9));
    quiesce();
    pending_line();
    SOFTWARE(0) = 0;
    put(tag | 0x12, cycles_after(&SOFTWARE(0), 1));
    quiesce();
  }
  M_CONF = 1;
  // An edge latched under one selection, seen under the other and back.
  latch_edge();
  put(0x54300000, CSR_READ(mip) | I_PENDING << 1 | P_PENDING << 2);
  M_CONF = 0;
  pause();
  put(0x54300001, CSR_READ(mip) | I_PENDING << 1 | P_PENDING << 2);
  M_CONF = 1;
  pause();
  put(0x54300002, CSR_READ(mip) | I_PENDING << 1 | P_PENDING << 2);
  quiesce();
}
#endif

int main(void) {
  signature[0] = 0;
#ifdef SELECT_PLIC
  // This one also runs after the ROM, which leaves its own settings.
  CSR_WRITE(mstatus, 0x1800);
  CSR_WRITE(mie, 0);
  CSR_WRITE(mideleg, 0x111);
  CSR_WRITE(0x7E0, 1);
  CSR_WRITE(0x7E1, 1);
  for (unsigned source = 0; source < 77; ++source) MATRIX(source) = 0;
  M_CONF = 1;
#endif
  CSR_WRITE(mtvec, (uint32_t)(uintptr_t)vectors);
  put(0x50000000, CSR_READ(mtvec));
  put(0x50000001, CSR_READ(mideleg));
  put(0x50000002, CSR_READ(mie));
  quiesce();

  // Registers. Nothing is routed while they are written.
  mask(0x51000000, &MATRIX(SOURCE(0)));
  mask(0x51000100, &I_ENABLE);
  mask(0x51000200, &I_TYPE);
  mask(0x51000300, &I_PENDING);
  mask(0x51000400, &I_PRIORITY(9));
  mask(0x51000500, &I_PRIORITY(0));
  mask(0x51000600, &I_THRESHOLD);
  mask(0x51000700, &I_CLEAR);
  mask(0x51000800, &P_ENABLE);
  mask(0x51000900, &P_TYPE);
  mask(0x51000A00, &P_CLEAR);
  mask(0x51000B00, &P_PENDING);
  mask(0x51000C00, &P_PRIORITY(9));
  mask(0x51000D00, &P_PRIORITY(0));
  mask(0x51000E00, &P_THRESHOLD);
  mask(0x51000F00, &P_CLAIM);
  mask(0x51001000, &SOFTWARE(0));
  mask(0x51001100, &MATRIX_STATUS);
  quiesce();

  // 1: which enables and priorities let line 9 through: bit 0 INTPRI's enable, 1 the
  // other enable, 2 INTPRI's priority 1, 3 the other priority 1.
  for (uint32_t gates = 0; gates < 16; ++gates) {
    MATRIX(SOURCE(0)) = 9;
    clear_line[0] = 9;
    action = 1;
    if (gates & 1) I_ENABLE = 1u << 9;
    if (gates & 2) P_ENABLE = 1u << 9;
    if (gates & 4) I_PRIORITY(9) = 1;
    if (gates & 8) P_PRIORITY(9) = 1;
    SOFTWARE(0) = 1;
    pause();
    const uint32_t pending =
        (CSR_READ(mip) >> 9 & 1) | (I_PENDING >> 9 & 1) << 1 | (P_PENDING >> 9 & 1) << 2;
    interrupts_on();
    pause();
    interrupts_off();
    put(0x52000000 | gates << 8, pending | entries << 8);
    quiesce();
  }

  // 2: mie, and the source raised before routing, with everything enabled.
  route(0, 9, 1);
  CSR_WRITE(mie, 0);
  SOFTWARE(0) = 1;
  pause();
  snap(0x52100000);
  take(0x52100100);
  put(0x52100200, CSR_READ(mie));
  quiesce();
  SOFTWARE(0) = 1;
  pause();
  snap(0x52110000);
  route(0, 9, 1);
  take(0x52110100);
  quiesce();

  // 3: a level source the handler does not clear, until the third entry.
  route(0, 9, 1);
  action = 0;
  give_up = 3;
  SOFTWARE(0) = 1;
  take(0x52200000);
  quiesce();

  // 4: priority 0, and thresholds below, at and above the priority, in each set alone.
  route(0, 9, 0);
  SOFTWARE(0) = 1;
  take(0x52300000);
  quiesce();
  static const uint32_t thresholds[] = {1, 2, 3, 15};
  for (unsigned set = 0; set < 3; ++set) {
    for (unsigned i = 0; i < 4; ++i) {
      route(0, 9, 2);
      if (set != 1) I_THRESHOLD = thresholds[i];
      if (set != 0) P_THRESHOLD = thresholds[i];
      SOFTWARE(0) = 1;
      take(0x52310000 | set << 12 | i << 8);
      quiesce();
    }
  }

  // 5: an edge line, in both sets and then in each alone. The source rises and falls before
  // interrupts are on.
  for (unsigned set = 0; set < 3; ++set) {
    const uint32_t tag = 0x52400000 | set << 12;
    route(0, 9, 1);
    if (set != 1) I_TYPE = 1u << 9;
    if (set != 0) P_TYPE = 1u << 9;
    SOFTWARE(0) = 1;
    pause();
    SOFTWARE(0) = 0;
    pause();
    snap(tag);
    action = 0;
    give_up = 2;
    take(tag | 0x100);  // The handler does not clear the edge.
    quiesce();
  }
  route(0, 9, 1);
  set_type(1u << 9);
  SOFTWARE(0) = 1;
  pause();
  SOFTWARE(0) = 0;
  action = kClearEdge;
  take(0x52430000);  // It does.
  quiesce();
  route(0, 9, 1);
  set_type(1u << 9);
  SOFTWARE(0) = 1;
  pause();
  action = 1 | kClearEdge;
  take(0x52440000);  // The source is still high when it clears the edge.
  quiesce();
  route(0, 9, 1);
  set_type(1u << 9);
  SOFTWARE(0) = 1;
  pause();
  SOFTWARE(0) = 0;
  I_CLEAR = 1u << 9;
  I_CLEAR = 0;
  snap(0x52450000);  // INTPRI's clear alone.
  P_CLEAR = 1u << 9;
  P_CLEAR = 0;
  snap(0x52450100);  // And the other.
  quiesce();

  // 6: two lines pending at once, with different priorities and then the same.
  static const uint8_t pairs[][4] = {{9, 2, 10, 5}, {10, 2, 9, 5}, {9, 3, 10, 3}, {20, 3, 6, 3}};
  for (unsigned i = 0; i < 4; ++i) {
    route(0, pairs[i][0], pairs[i][1]);
    route(1, pairs[i][2], pairs[i][3]);
    SOFTWARE(0) = 1;
    SOFTWARE(1) = 1;
    pause();
    take(0x52500000 | i << 12);
    quiesce();
  }

  // 7: line 0, and lines delegated to user mode by mideleg (4) or not (1).
  static const uint8_t lines[] = {0, 4, 1, 31};
  for (unsigned i = 0; i < 4; ++i) {
    route(0, lines[i], 1);
    SOFTWARE(0) = 1;
    pause();
    snap(0x52600000 | i << 12);
    take(0x52600000 | i << 12);
    quiesce();
  }

  // 8: two sources on one line, and the claim register while they are pending.
  route(0, 9, 1);
  route(1, 9, 1);
  SOFTWARE(0) = 1;
  SOFTWARE(1) = 1;
  pause();
  snap(0x52700000);
  put(0x52700100, P_CLAIM);
  put(0x52700101, P_CLAIM);
  read_claim = 1;
  take(0x52700200);
  quiesce();

  // 9: a pending line, enabled while interrupts are on.
  MATRIX(SOURCE(0)) = 9;
  I_PRIORITY(9) = 1;
  P_PRIORITY(9) = 1;
  clear_line[0] = 9;
  action = 1;
  SOFTWARE(0) = 1;
  interrupts_on();
  I_ENABLE = 1u << 9;
  P_ENABLE = 1u << 9;
  pause();
  interrupts_off();
  put(0x52800000, entries);
  put(0x52800001, seen[0][0]);
  quiesce();

  // 10: ways to clear a latched edge outside the handler. Each starts with one latched, and
  // snaps after the step, then after undoing it.
  for (unsigned way = 0; way < 10; ++way) {
    const uint32_t tag = 0x53000000 | way << 12;
    latch_edge();
    if (way == 5) CSR_WRITE(mie, 0);
    switch (way) {
      case 0:
        I_CLEAR = 1u << 9;
        break;
      case 1:
        P_CLEAR = 1u << 9;
        break;
      case 2:
      case 5:
        clear(1u << 9);
        break;
      case 3:
        I_TYPE = 0;
        break;
      case 4:
        I_ENABLE = 0;
        break;
      case 6:
        MATRIX(SOURCE(0)) = 0;
        break;
      case 7:
        (void)P_CLAIM;
        P_CLAIM = 9;
        break;
      case 8:
        I_CLEAR = 0xFFFFFFFF;
        break;
      case 9:
        I_THRESHOLD = 15;
        break;
    }
    pause();
    snap(tag);
    if (way == 5) CSR_WRITE(mie, 0xFFFFFFFF);
    I_CLEAR = 0;
    P_CLEAR = 0;
    I_THRESHOLD = 0;
    I_TYPE = 1u << 9;
    I_ENABLE = 1u << 9;
    MATRIX(SOURCE(0)) = 9;
    pause();
    snap(tag | 0x100);
    quiesce();
  }
  // Whether quiesce() itself leaves an edge behind for the next user of the line.
  route(0, 9, 1);
  set_type(1u << 9);
  pause();
  snap(0x530F0000);
  quiesce();

  // 11: each CLEAR alone, pulsed in the handler.
  for (unsigned set = 0; set < 2; ++set) {
    latch_edge();
    action = set == 0 ? kClearIntpri : kClearPlic;
    give_up = 3;
    take(0x53100000 | set << 12);
    quiesce();
  }

  // 12: when an edge is latched. Each word is INTPRI's pending lines.
  route(0, 9, 1);  // The line is disabled as the source rises and falls.
  set_type(1u << 9);
  I_ENABLE = 0;
  pulse_source();
  I_ENABLE = 1u << 9;
  pause();
  put(0x53200000, I_PENDING);
  quiesce();
  route(0, 9, 1);  // The type becomes edge while the source is high, and it then falls.
  SOFTWARE(0) = 1;
  pause();
  set_type(1u << 9);
  pause();
  put(0x53200001, I_PENDING);
  SOFTWARE(0) = 0;
  pause();
  put(0x53200002, I_PENDING);
  quiesce();
  route(0, 9, 1);  // The source is routed while it is high.
  set_type(1u << 9);
  MATRIX(SOURCE(0)) = 0;
  SOFTWARE(0) = 1;
  pause();
  MATRIX(SOURCE(0)) = 9;
  pause();
  SOFTWARE(0) = 0;
  pause();
  put(0x53200003, I_PENDING);
  quiesce();
  route(0, 9, 1);  // CLEAR is held as the source rises and falls.
  set_type(1u << 9);
  I_CLEAR = 1u << 9;
  P_CLEAR = 1u << 9;
  pulse_source();
  put(0x53200004, I_PENDING);
  I_CLEAR = 0;
  P_CLEAR = 0;
  pause();
  put(0x53200005, I_PENDING);
  quiesce();
  route(0, 9, 1);  // CLEAR is held on a level line.
  SOFTWARE(0) = 1;
  I_CLEAR = 1u << 9;
  P_CLEAR = 1u << 9;
  pause();
  put(0x53200006, I_PENDING);
  quiesce();
  latch_edge();  // A pulse of both while the source is high, then with the source low.
  SOFTWARE(0) = 1;
  pause();
  clear(1u << 9);
  pause();
  put(0x53200007, I_PENDING);
  SOFTWARE(0) = 0;
  pause();
  put(0x53200008, I_PENDING);
  quiesce();
  route(0, 9, 1);  // A second source on the line rises while the first is high.
  route(1, 9, 1);
  set_type(1u << 9);
  SOFTWARE(0) = 1;
  pause();
  clear(1u << 9);
  pause();
  put(0x53200009, I_PENDING);
  SOFTWARE(1) = 1;
  pause();
  put(0x5320000A, I_PENDING);
  quiesce();

  // 13: every line, with mideleg as it resets and then zero: the handler's entries, its
  // mcause, and whether mip, INTPRI and the other set showed only that line pending.
  const uint32_t delegated = CSR_READ(mideleg);
  for (unsigned pass = 0; pass < 2; ++pass) {
    if (pass == 1) CSR_WRITE(mideleg, 0);
    for (unsigned line = 0; line < 32; ++line) {
      route(0, line, 1);
      SOFTWARE(0) = 1;
      pause();
      const uint32_t bit = 1u << line;
      const uint32_t pending =
          (CSR_READ(mip) == bit) | (I_PENDING == bit) << 1 | (P_PENDING == bit) << 2;
      interrupts_on();
      pause();
      interrupts_off();
      put(0x53300000 | pass << 12 | line, entries | (seen[0][0] & 0xFF) << 8 | pending << 16);
      quiesce();
    }
  }
  CSR_WRITE(mideleg, delegated);

  // 14: the claim register. Lines and INTPRI's priorities, then the other set's.
  static const uint8_t claims[][6] = {{9, 2, 2, 10, 5, 5}, {9, 5, 5, 10, 2, 2}, {9, 3, 3, 10, 3, 3},
                                      {9, 2, 5, 10, 5, 2}, {9, 3, 2, 10, 3, 5}, {20, 3, 3, 6, 3, 3},
                                      {9, 0, 0, 10, 0, 0}};
  put(0x53400000, P_CLAIM);
  for (unsigned i = 0; i < sizeof claims / sizeof claims[0]; ++i) {
    const uint32_t tag = 0x53400100 + (i << 8);
    route(0, claims[i][0], claims[i][1]);
    route(1, claims[i][3], claims[i][4]);
    P_PRIORITY(claims[i][0]) = claims[i][2];
    P_PRIORITY(claims[i][3]) = claims[i][5];
    SOFTWARE(0) = 1;
    SOFTWARE(1) = 1;
    pause();
    put(tag, P_CLAIM);
    CSR_WRITE(mie, 0);
    put(tag | 1, P_CLAIM);
    CSR_WRITE(mie, 0xFFFFFFFF);
    P_CLAIM = P_CLAIM;
    put(tag | 2, P_CLAIM);
    I_THRESHOLD = 4;
    pause();
    put(tag | 3, P_CLAIM);
    I_THRESHOLD = 0;
    read_claim = 1;
    interrupts_on();
    pause();
    interrupts_off();
    put(tag | 4, entries);
    put(tag | 5, seen[0][0] & 0xFF);
    put(tag | 6, seen[0][5]);
    put(tag | 7, seen[1][0] & 0xFF);
    put(tag | 8, seen[1][5]);
    put(tag | 9, P_CLAIM);
    quiesce();
  }

  // 15: WFI with interrupts off goes on once a line is pending, and takes nothing.
  route(0, 9, 1);
  SOFTWARE(0) = 1;
  pause();
  __asm__ volatile("wfi");
  put(0x53500000, entries);
  quiesce();

  // 16: what lets CLEAR or CLAIM drop an edge. Each value is INTPRI's pending lines, unless
  // it says otherwise.
  latch_edge();  // Reading CLAIM alone, then CLEAR.
  put(0x53600000, P_CLAIM);
  pause();
  put(0x53600001, I_PENDING);
  put(0x53600002, P_CLAIM);
  clear_intpri(1u << 9);
  put(0x53600003, I_PENDING);
  quiesce();
  latch_edge();  // Writing CLAIM alone: another line, then the line.
  P_CLAIM = 10;
  pause();
  put(0x53600010, I_PENDING);
  P_CLAIM = 9;
  pause();
  put(0x53600011, I_PENDING);
  quiesce();
  latch_edge();  // mcause saying that the line was taken.
  CSR_WRITE(mcause, 0x80000009);
  clear_intpri(1u << 9);
  put(0x53600020, I_PENDING);
  CSR_WRITE(mcause, 0);
  quiesce();
  latch_edge();  // Taken, and cleared after the handler has returned. Then a new edge.
  take_with(return_masked);
  put(0x53600030, entries);
  put(0x53600031, I_PENDING);
  clear_intpri(1u << 9);
  put(0x53600032, I_PENDING);
  pulse_source();
  put(0x53600033, I_PENDING);
  clear_intpri(1u << 9);
  put(0x53600034, I_PENDING);
  quiesce();
  latch_edge();  // Another line cleared by the handler of line 9.
  route(1, 10, 1);
  I_TYPE = 3u << 9;
  SOFTWARE(1) = 1;
  pause();
  SOFTWARE(1) = 0;
  pause();
  take_with(clear_other);
  put(0x53600101, I_PENDING);
  clear_intpri(3u << 9);
  put(0x53600102, I_PENDING);
  quiesce();
  latch_edge();  // Two clears in one handler, with an edge between.
  take_with(clear_twice);
  put(0x53600112, I_PENDING);
  quiesce();
  latch_edge();  // Reading CLAIM in the handler, and writing it.
  take_with(claim_only);
  quiesce();
  latch_edge();
  take_with(complete_only);
  quiesce();
  latch_edge();  // CLEAR left set by the handler, then a new edge, then CLEAR released.
  take_with(hold_clear);
  put(0x53600140, entries);
  put(0x53600141, I_PENDING);
  pulse_source();
  put(0x53600142, I_PENDING);
  I_CLEAR = 0;
  pause();
  put(0x53600143, I_PENDING);
  quiesce();
  latch_edge();  // CLEAR pulsed in the handler while the source stays high.
  SOFTWARE(0) = 1;
  pause();
  in_handler = return_masked;
  action = kClearIntpri;
  interrupts_on();
  pause();
  interrupts_off();
  put(0x53600150, entries);
  put(0x53600151, I_PENDING);
  quiesce();
  route(0, 9, 1);  // An edge line enabled while its source is high.
  set_type(1u << 9);
  I_ENABLE = 0;
  SOFTWARE(0) = 1;
  pause();
  I_ENABLE = 1u << 9;
  pause();
  put(0x53600160, I_PENDING);
  SOFTWARE(0) = 0;
  pause();
  put(0x53600161, I_PENDING);
  quiesce();
  route(0, 9, 2);  // CLAIM with the threshold above the line from the start.
  I_THRESHOLD = 4;
  SOFTWARE(0) = 1;
  pause();
  put(0x53600170, P_CLAIM);
  put(0x53600171, I_PENDING);
  quiesce();
  latch_edge();  // An edge latched above the threshold, claimed and completed below it.
  I_THRESHOLD = 4;
  P_CLAIM = 9;
  pause();
  I_THRESHOLD = 0;
  pause();
  put(0x53600180, I_PENDING);
  quiesce();
  latch_edge();  // The same with the line disabled.
  I_ENABLE = 0;
  P_CLAIM = 9;
  pause();
  I_ENABLE = 1u << 9;
  pause();
  put(0x53600190, I_PENDING);
  quiesce();
  route(0, 9, 1);  // Completing a level line, and an edge line, whose source is high.
  SOFTWARE(0) = 1;
  pause();
  P_CLAIM = 9;
  pause();
  put(0x536001A0, I_PENDING);
  set_type(1u << 9);
  pause();
  P_CLAIM = 9;
  pause();
  put(0x536001A1, I_PENDING);
  quiesce();
  // Whether being taken as a level line lets CLEAR drop an edge later.
  route(0, 9, 1);
  SOFTWARE(0) = 1;
  take_with(return_masked);
  SOFTWARE(0) = 0;
  set_type(1u << 9);
  pulse_source();
  put(0x536001B0, I_PENDING);
  clear_intpri(1u << 9);
  put(0x536001B1, I_PENDING);
  quiesce();

  // 17: when a completion works, and how long a claim lasts. INTPRI's pending lines again.
  latch_edge();  // Completed while the source is high after a second edge.
  SOFTWARE(0) = 1;
  pause();
  complete(9);
  put(0x53700000, I_PENDING);
  complete(9);
  put(0x53700001, I_PENDING);
  SOFTWARE(0) = 0;
  pause();
  put(0x53700002, I_PENDING);
  complete(9);
  put(0x53700003, I_PENDING);
  quiesce();
  route(0, 9, 1);  // Latched as a level line, then made an edge line with the source high.
  SOFTWARE(0) = 1;
  pause();
  set_type(1u << 9);
  pause();
  complete(9);
  put(0x53700010, I_PENDING);
  quiesce();
  latch_edge();  // Two edges, each completed.
  complete(9);
  pulse_source();
  put(0x53700020, I_PENDING);
  complete(9);
  put(0x53700021, I_PENDING);
  quiesce();
  route(0, 9, 1);  // Completed as a level line, then an edge completed.
  SOFTWARE(0) = 1;
  pause();
  complete(9);
  SOFTWARE(0) = 0;
  pause();
  set_type(1u << 9);
  pulse_source();
  put(0x53700030, I_PENDING);
  complete(9);
  put(0x53700031, I_PENDING);
  quiesce();
  // After being taken: the line disabled and enabled, the threshold raised and lowered, a new
  // edge, or cleared while disabled. Then CLEAR.
  for (unsigned way = 0; way < 4; ++way) {
    latch_edge();
    take_with(return_masked);
    if (way == 0 || way == 3) I_ENABLE = 0;
    if (way == 1) I_THRESHOLD = 15;
    if (way == 2) pulse_source();
    pause();
    if (way == 3) clear_intpri(1u << 9);
    I_ENABLE = 1u << 9;
    I_THRESHOLD = 0;
    pause();
    if (way != 3) clear_intpri(1u << 9);
    put(0x53700040 | way, I_PENDING);
    quiesce();
  }
  route(0, 9, 1);  // Latched as a level line, made an edge line, taken and cleared.
  SOFTWARE(0) = 1;
  pause();
  set_type(1u << 9);
  take_with(return_masked);
  clear_intpri(1u << 9);
  put(0x53700050, I_PENDING);
  quiesce();
  route(0, 9, 1);  // The type changed while the source is high and the line disabled.
  I_ENABLE = 0;
  SOFTWARE(0) = 1;
  pause();
  set_type(1u << 9);
  pause();
  I_ENABLE = 1u << 9;
  pause();
  put(0x53700060, I_PENDING);
  quiesce();
  latch_edge();  // CLAIM read while the threshold hides the line.
  I_THRESHOLD = 15;
  pause();
  put(0x53700070, P_CLAIM);
  I_THRESHOLD = 0;
  pause();
  clear_intpri(1u << 9);
  put(0x53700071, I_PENDING);
  quiesce();
  latch_edge();  // Two edges latched, one claimed by reading CLAIM, and each cleared.
  route(1, 10, 5);
  I_TYPE = 3u << 9;
  SOFTWARE(1) = 1;
  pause();
  SOFTWARE(1) = 0;
  pause();
  put(0x53700080, P_CLAIM);
  clear_intpri(1u << 9);
  put(0x53700081, I_PENDING);
  clear_intpri(1u << 10);
  put(0x53700082, I_PENDING);
  quiesce();

  // 18: writes to CLAIM one at a time. INTPRI's pending lines again.
  latch_edge();
  complete(9);
  put(0x53800000, I_PENDING);
  complete(9);
  put(0x53800001, I_PENDING);
  quiesce();
  latch_edge();  // A write, a new edge, and CLEAR.
  complete(9);
  pulse_source();
  clear_intpri(1u << 9);
  put(0x53800010, I_PENDING);
  quiesce();
  latch_edge();  // Taken, a new edge, and a write, then another.
  take_with(return_masked);
  pulse_source();
  complete(9);
  put(0x53800020, I_PENDING);
  complete(9);
  put(0x53800021, I_PENDING);
  quiesce();
  latch_edge();  // A write of another line, or of none, then CLEAR.
  complete(10);
  clear_intpri(1u << 9);
  put(0x53800030, I_PENDING);
  quiesce();
  latch_edge();
  complete(0);
  clear_intpri(1u << 9);
  put(0x53800031, I_PENDING);
  quiesce();
  latch_edge();  // CLAIM read, a new edge, then CLEAR, CLAIM read again, and CLEAR.
  (void)P_CLAIM;
  pulse_source();
  clear_intpri(1u << 9);
  put(0x53800040, I_PENDING);
  (void)P_CLAIM;
  clear_intpri(1u << 9);
  put(0x53800041, I_PENDING);
  quiesce();
  latch_edge();  // Lines 9 and 10 latched, 10 first in order. Writes of 9, then of 10.
  route(1, 10, 5);
  I_TYPE = 3u << 9;
  SOFTWARE(1) = 1;
  pause();
  SOFTWARE(1) = 0;
  pause();
  for (unsigned i = 0; i < 6; ++i) {
    complete(i < 3 ? 9 : 10);
    put(0x53800050 | i, I_PENDING);
  }
  quiesce();
  route(0, 9, 1);  // A write while a level line, then three as an edge line.
  SOFTWARE(0) = 1;
  pause();
  complete(9);
  set_type(1u << 9);
  pause();
  for (unsigned i = 0; i < 3; ++i) {
    complete(9);
    put(0x53800060 | i, I_PENDING);
  }
  quiesce();
  latch_edge();  // Taken, a new edge, taken again, and CLEAR.
  take_with(return_masked);
  pulse_source();
  take_with(return_masked);
  clear_intpri(1u << 9);
  put(0x53800070, I_PENDING);
  quiesce();

  // 19: dropping an edge that was never claimed, with the line disabled, as the reference manual
  // describes. Then with the threshold instead, and with CLEAR set before the line is disabled.
  for (unsigned way = 0; way < 4; ++way) {
    latch_edge();
    if (way == 3) I_CLEAR = 1u << 9;
    if (way == 1) I_THRESHOLD = 15;
    if (way != 1) I_ENABLE = 0;
    pause();
    if (way < 2) I_CLEAR = 1u << 9;
    if (way == 2) P_CLEAR = 1u << 9;
    pause();
    if (way == 3) I_ENABLE = 1u << 9;
    pause();
    I_CLEAR = 0;
    P_CLEAR = 0;
    I_THRESHOLD = 0;
    I_ENABLE = 1u << 9;
    pause();
    put(0x53900000 | way, I_PENDING);
    quiesce();
  }
  // The other set's priorities of the lines that are the CPU's own.
  mask(0x53900100, &P_PRIORITY(3));
  mask(0x53900110, &P_PRIORITY(4));
  mask(0x53900120, &P_PRIORITY(7));
#ifdef SELECT_PLIC
  selection();
#endif

  put(0x7FFFFFFF, 0x600DF00D);
  return 0;
}
