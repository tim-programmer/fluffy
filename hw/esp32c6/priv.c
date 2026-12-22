// SPDX-License-Identifier: Apache-2.0
// The probe for the ESP32-C6 HP CPU's privilege: user mode, the PMP, user interrupts, triggers
// and the performance counter's events. It writes (tag, value) pairs to `signature`, and ends at
// `done`, as the CPU probe does.
//
// Tags:
//   0x10vv_0ccc  CSR ccc after writing pattern vv
//   0x20nn_cc00  PMP setup nn, access cc: mcause in bits 0-7, a0's low bits in 8-15, and mtval's
//                in 16-31
//   0x30nn_000f  user mode test nn, as above, with 4 for mstatus
//   0x31nn_000f  user mode's load and store at place nn: f = 0 and 1 as for the PMP, 2 the word after
//   0x40nn_0ccc  CSR ccc read from user mode: mcause
//   0x50nn_000f  user interrupt test nn: user_record, then mcause and a0
//   0x60nn_000f  trigger test nn, as the user mode tests
//   0x70nn_0000  event nn's count over event_code
//   0x7FFF_FFFF  0x600DF00D, the end
#include <stdint.h>

extern uint32_t signature[];
extern volatile uint32_t trap_record[4], trap_count, trap_resume;
extern volatile uint32_t run_record[5], user_record[5];
extern char user_vectors[], event_code[];
uint32_t run_in(uint32_t entry, uint32_t a0, uint32_t a1, uint32_t mstatus);
void s_ecall(void), s_lw(void), s_lh(void), s_lb(void), s_sw(void), s_sb(void), s_amo(void),
    s_lr(void), s_wfi(void), s_mret(void), s_uret(void), s_ebreak(void), s_fence_i(void),
    s_spin(void), s_user_wait(void);

#define REG(address) (*(volatile uint32_t*)(uintptr_t)(address))
#define U(pointer) ((uint32_t)(uintptr_t)(pointer))
#define STRING(x) #x
#define CSR_READ(number)                                       \
  ({                                                           \
    uint32_t value_;                                           \
    __asm__ volatile("csrr %0, " STRING(number) : "=r"(value_)); \
    value_;                                                    \
  })
#define CSR_WRITE(number, value) \
  __asm__ volatile("csrw " STRING(number) ", %0" ::"r"(value) : "memory")

static void put(uint32_t tag, uint32_t value) {
  uint32_t n = signature[0];
  if (n == 1023) return;  // Full.
  signature[1 + 2 * n] = tag;
  signature[2 + 2 * n] = value;
  signature[0] = n + 1;
}

void fatal(void) {
  for (unsigned i = 0; i < 3; ++i) put(0x7FFFFFFE, trap_record[i]);
}

// CSR instructions made in RAM, as their numbers are part of them.
static uint32_t code[8] __attribute__((aligned(16)));
static uint32_t csr_code(uint32_t first, uint32_t second, uint32_t last) {
  code[0] = first;
  code[1] = second;
  code[2] = last;
  __asm__ volatile(".word 0x0000100F" ::: "memory");
  return U(code);
}
#define CSRR_A0(n) ((n) << 20 | 2u << 12 | 10u << 7 | 0x73u)
#define CSRW_A0(n) ((n) << 20 | 10u << 15 | 1u << 12 | 0x73u)
#define RET 0x00008067u
#define ECALL 0x00000073u
#define NOP 0x00000013u

static uint32_t csr_get(uint32_t n) {
  trap_resume = 1;
  const uint32_t value = ((uint32_t (*)(uint32_t))(uintptr_t)csr_code(CSRR_A0(n), RET, RET))(
      0xDEADBEEF);
  trap_resume = 0;
  return value;
}
static void csr_set(uint32_t n, uint32_t value) {
  trap_resume = 1;
  ((void (*)(uint32_t))(uintptr_t)csr_code(CSRW_A0(n), RET, RET))(value);
  trap_resume = 0;
}

static void csr_patterns(uint32_t n, uint32_t mask) {
  static const uint32_t patterns[] = {0xFFFFFFFF, 0x55555555, 0};
  const uint32_t before = csr_get(n);
  put(0x10FF0000 | n, before);
  if (before == 0xDEADBEEF) return;
  for (unsigned i = 0; i < 3; ++i) {
    csr_set(n, patterns[i] & mask);
    put(0x10000000 | i << 16 | n, csr_get(n));
  }
  csr_set(n, before);
}

#define MPP_USER 0x00200000u    // TW, as at reset, and MPP 0.
#define MPP_MACHINE 0x00201800u

static void record(uint32_t tag, uint32_t entry, int with_status) {
  put(tag, run_record[0]);
  put(tag | 1, run_record[2]);
  put(tag | 2, run_record[4]);
  put(tag | 3, run_record[1] - entry);
  if (with_status) put(tag | 4, run_record[3]);
}

static void record_access(uint32_t tag) {
  put(tag, (run_record[0] & 0xFF) | (run_record[4] & 0xFF) << 8 | run_record[2] << 16);
}

static volatile uint32_t data[1024] __attribute__((aligned(4096)));

static void set_pmp(unsigned entry, uint32_t cfg, uint32_t address) {
  csr_set(0x3B0 + entry, address);
  const uint32_t reg = 0x3A0 + entry / 4, shift = entry % 4 * 8;
  csr_set(reg, (csr_get(reg) & ~(0xFFu << shift)) | cfg << shift);
}
static void clear_pmp(void) {
  for (unsigned i = 0; i < 4; ++i) csr_set(0x3A0 + i, 0);
  for (unsigned i = 0; i < 16; ++i) csr_set(0x3B0 + i, 0);
}
#define R 1u
#define W 2u
#define X 4u
#define TOR 0x08u
#define NA4 0x10u
#define NAPOT 0x18u
#define NAPOT_ADDRESS(base, size) ((base) >> 2 | ((size) / 8 - 1))

static void accesses(uint32_t setup, uint32_t mstatus) {
  static void (*const ops[])(void) = {s_lw, s_sw, s_lb, s_sb, s_amo, s_lr};
  // In the region at data + 256, at its edges, before it, and across its edges.
  static const uint32_t offsets[] = {256, 508, 252, 512, 254, 510};
  uint32_t n = 0;
  for (unsigned o = 0; o < sizeof ops / sizeof ops[0]; ++o) {
    for (unsigned i = 0; i < sizeof offsets / sizeof offsets[0]; ++i) {
      if (o >= 2 && i >= 4) continue;  // Bytes and atomics do not cross.
      if ((o == 2 || o == 3) && setup >= 2) continue;  // Bytes, twice only.
      for (unsigned k = 60; k < 132 && setup != 15; ++k) data[k] = 0x01010101 * (k & 255);
      run_in(U(ops[o]), U(data) + offsets[i], 7, mstatus);
      record_access(0x20000000 | setup << 16 | n++ << 8);
    }
  }
  // Jumps there, to an ECALL.
  if (setup != 15) data[64] = data[63] = ECALL;
  run_in(U(&data[64]), 0, 0, mstatus);
  record_access(0x20000000 | setup << 16 | n++ << 8);
  run_in(U(&data[63]), 0, 0, mstatus);
  record_access(0x20000000 | setup << 16 | n++ << 8);
}

static void probe_pmp(void) {
  const uint32_t all = 0x1FFFFFFF;  // NAPOT, everything.
  const uint32_t region = NAPOT_ADDRESS(U(data) + 256, 256);
  // Code for the snippets is in the first entry with X where the region is meant to stand alone.
  const uint32_t text_end = U(data) >> 2;
  clear_pmp();
  accesses(0, MPP_USER);  // No entries.
  set_pmp(15, NAPOT | R | W | X, all);
  accesses(1, MPP_USER);  // Everything allowed.
  for (uint32_t p = 0; p < 8; ++p) {
    set_pmp(3, NAPOT | p, region);  // Each permission, ahead of the entry for everything.
    accesses(2 + p, MPP_USER);
  }
  set_pmp(3, NA4 | R, (U(data) + 256) >> 2);
  accesses(10, MPP_USER);
  csr_set(0x3B2, (U(data) + 256) >> 2);
  set_pmp(3, TOR | R, (U(data) + 512) >> 2);
  accesses(11, MPP_USER);
  set_pmp(1, NAPOT | R | W, region);  // A lower entry wins.
  accesses(12, MPP_USER);
  accesses(13, MPP_MACHINE);  // Unlocked entries do not bind machine mode.
  clear_pmp();
  set_pmp(0, TOR | R | X, text_end);  // Only the code: the rest has no entry.
  accesses(14, MPP_USER);
}

static void user_test(uint32_t test, void (*op)(void), uint32_t a0, uint32_t mstatus) {
  run_in(U(op), a0, 0, mstatus);
  record(0x30000000 | test << 16, U(op), 1);
}

static void probe_user(void) {
  clear_pmp();
  set_pmp(15, NAPOT | R | W | X, 0x1FFFFFFF);
  static void (*const ops[])(void) = {s_ecall, s_ebreak, s_wfi, s_mret, s_uret, s_fence_i};
  uint32_t test = 0;
  for (unsigned i = 0; i < sizeof ops / sizeof ops[0]; ++i) {
    user_test(test++, ops[i], 0x1234, MPP_USER);
  }
  // Software interrupt 3 pending, so that WFI goes on: with TW clear, and with TW set.
  REG(0x20001800) = 1;
  CSR_WRITE(0x304, 0);
  user_test(test++, s_wfi, 0, MPP_USER);
  CSR_WRITE(0x304, 8);
  user_test(test++, s_wfi, 0, 0);
  CSR_WRITE(0x304, 8);
  user_test(test++, s_spin, 0, MPP_USER);  // Machine interrupts are always on in user mode.
  REG(0x20001800) = 0;
  CSR_WRITE(0x304, 0);
  // MPP can hold only machine and user mode?
  for (uint32_t mpp = 0; mpp < 4; ++mpp) {
    const uint32_t old = CSR_READ(mstatus);
    CSR_WRITE(mstatus, (old & ~0x1800u) | mpp << 11);
    put(0x30F00000 | mpp, CSR_READ(mstatus));
    CSR_WRITE(mstatus, old);
  }
  static const uint16_t csrs[] = {0x000, 0x004, 0x005, 0x040, 0x041, 0x042, 0x043, 0x044,
                                  0x300, 0x304, 0x340, 0x3A0, 0x7A0, 0x7E0, 0x7E1, 0x7E2,
                                  0x800, 0x801, 0x802, 0x803, 0x804, 0x805, 0x806, 0xC00,
                                  0xF14, 0xBC0, 0xBD0, 0xFC0};
  for (unsigned i = 0; i < sizeof csrs / sizeof csrs[0]; ++i) {
    run_in(csr_code(CSRR_A0((uint32_t)csrs[i]), ECALL, ECALL), 0, 0, MPP_USER);
    put(0x40000000 | csrs[i], run_record[0]);
  }
}

static void probe_places(void) {
  // The system timer's TARGET2_LO, INTPRI's priority and software interrupt, the matrix, the CLINT's
  // compare registers for machine and user mode, the PLIC block, LP SRAM, the ROM and address 0.
  static const uint32_t places[] = {0x6000A030, 0x600C5010, 0x600C5094, 0x6001005C, 0x20001810,
                                    0x20001C10, 0x20001014, 0x50000100, 0x40000000, 0};
  for (uint32_t n = 0; n < sizeof places / sizeof places[0]; ++n) {
    const uint32_t at = places[n];
    if (at != 0 && at != 0x40000000) REG(at) = 1;
    run_in(U(s_lw), at, 0, MPP_USER);
    record_access(0x31000000 | n << 16);
    if (at == 0x40000000) continue;
    run_in(U(s_sw), at, 3, MPP_USER);
    record_access(0x31000001 | n << 16);
    put(0x31000002 | n << 16, REG(at));
    if (at != 0) REG(at) = 0;
  }
}

static void probe_user_interrupts(void) {
  const uint32_t delegated = CSR_READ(0x303);
  CSR_WRITE(0x005, U(user_vectors));
  REG(0x60010000 + 4 * 22) = 9;  // Software interrupt 0 of INTPRI is source 22.
  REG(0x600C5000) = 1u << 9;
  put(0x50F00000, CSR_READ(0x005) - U(user_vectors));
  // Bits: 1 delegate line 0, 2 UIE from the start, 4 set UIE by hand, 8 enable the line,
  // 16 in machine mode with MIE, 32 enable it in uie, 64 INTPRI's line 9 in place of line 0.
  static const uint8_t tests[] = {
      1 | 2 | 8,  1 | 4 | 8,  1 | 8,           1 | 2,           2 | 8,         8,
      1 | 2 | 8 | 16, 1 | 2 | 32, 1 | 2 | 8 | 32,  1 | 4 | 8 | 32,  2 | 32,        1 | 32,
      1 | 2 | 8 | 16 | 32, 1 | 2 | 8 | 64, 1 | 2 | 32 | 64, 1 | 2 | 8 | 32 | 64};
  for (uint32_t n = 0; n < sizeof tests; ++n) {
    const unsigned t = tests[n];
    for (unsigned i = 0; i < 5; ++i) user_record[i] = 0;
    const uint32_t line = t & 64 ? 9 : 0;
    CSR_WRITE(0x303, t & 1 ? 1u << line : 0);
    CSR_WRITE(0x304, 0);
    CSR_WRITE(0x004, 0);
    if (t & 8) CSR_WRITE(0x304, 1u << line);
    if (t & 32) CSR_WRITE(0x004, 1u << line);
    put(0x50000008 | n << 16, CSR_READ(0x304));
    put(0x50000009 | n << 16, CSR_READ(0x004));
    REG(t & 64 ? 0x600C5090 : 0x20001C00) = 1;
    put(0x5000000A | n << 16, CSR_READ(0x344));
    put(0x5000000B | n << 16, CSR_READ(0x044));
    // MIE stays off until MRET, which takes it from MPIE. UIE is bit 0.
    const uint32_t mstatus = t & 16 ? MPP_MACHINE | 0x81u : MPP_USER | (t & 2 ? 1u : 0u);
    run_in(U(s_user_wait), 200, t & 4 ? 1 : 0, mstatus);
    for (unsigned i = 0; i < 5; ++i) put(0x50000000 | n << 16 | i, user_record[i]);
    put(0x50000005 | n << 16, run_record[0]);
    put(0x50000006 | n << 16, run_record[4]);
    put(0x50000007 | n << 16, run_record[3]);
    REG(0x20001C00) = 0;
    REG(0x600C5090) = 0;
  }
  CSR_WRITE(0x304, 0);
  CSR_WRITE(0x004, 0);
  CSR_WRITE(0x303, delegated);
}

static void trigger_test(uint32_t test, uint32_t tdata1, uint32_t tdata2, void (*op)(void),
                         uint32_t mstatus) {
  csr_set(0x7A1, 0);
  csr_set(0x7A2, tdata2);
  csr_set(0x7A1, tdata1);
  put(0x60000005 | test << 16, csr_get(0x7A1));
  run_in(U(op), U(data) + 256, 0x11223344, mstatus);
  put(0x60000006 | test << 16, csr_get(0x7A1));
  put(0x60000007 | test << 16, data[64]);
  csr_set(0x7A1, 0);
  record(0x60000000 | test << 16, U(op), 1);
}

static void probe_triggers(void) {
  // How many there are, and what they keep.
  for (uint32_t i = 0; i < 6; ++i) {
    csr_set(0x7A0, i);
    put(0x61000000 | i, csr_get(0x7A0));
  }
  csr_set(0x7A0, 0);
  // Without dmode (bit 27), which only the debugger may set. Type 2 is an address match.
  static const uint32_t writes[] = {0x20000000, 0x2000007F, 0x27FFFFFF & ~0x3F000u, 0x20000FC4,
                                    0x30000000, 0};
  for (uint32_t i = 0; i < sizeof writes / sizeof writes[0]; ++i) {
    csr_set(0x7A1, writes[i]);
    put(0x62000000 | i, csr_get(0x7A1));
  }
  csr_set(0x7A1, 0);
  csr_patterns(0x7A2, 0xFFFFFFFF);
  csr_patterns(0x7A3, 0xFFFFFFFF);
  csr_patterns(0x7A4, 0xFFFFFFFF);
  csr_patterns(0x7A5, 0xFFFFFFFF);

  const uint32_t at = U(data) + 256;
  data[64] = 0xCAFE;
  // tcontrol's MTE (bit 3), if there is one, lets triggers fire in machine mode, and MPTE
  // (bit 7) becomes MTE at MRET.
  uint32_t test = 0;
  for (uint32_t mte = 0; mte < 2; ++mte) {
    csr_set(0x7A5, mte ? 0x88 : 0);
    trigger_test(test++, 0x20000044, U(s_ecall), s_ecall, MPP_MACHINE);   // execute, M
    trigger_test(test++, 0x20000041, at, s_lw, MPP_MACHINE);              // load, M
    trigger_test(test++, 0x20000042, at, s_sw, MPP_MACHINE);              // store, M
    trigger_test(test++, 0x2000000C, U(s_ecall), s_ecall, MPP_USER);      // execute, U
    trigger_test(test++, 0x20000009, at, s_lw, MPP_USER);                 // load, U
    trigger_test(test++, 0x2000000A, at, s_sw, MPP_USER);                 // store, U
    trigger_test(test++, 0x20000049, at + 2, s_lw, MPP_USER);             // an address inside
    trigger_test(test++, 0x200000CB, at | 0x7F, s_lw, MPP_USER);          // NAPOT match
    trigger_test(test++, 0x20000049, at, s_amo, MPP_USER);                // load, by an AMO
  }
  csr_set(0x7A5, 0);
}

static void probe_events(void) {
  for (uint32_t bit = 0; bit < 17; ++bit) {
    for (uint32_t round = 0; round < 2; ++round) {
      csr_set(0x7E1, 0);
      csr_set(0x7E0, 1u << bit);
      csr_set(0x7E2, 0);
      const uint32_t before = csr_get(0x7E2);
      __asm__ volatile("csrwi 0x7E1, 1");
      ((void (*)(uint32_t))(uintptr_t)event_code)(U(data));
      __asm__ volatile("csrwi 0x7E1, 0");
      const uint32_t after = csr_get(0x7E2);
      if (round == 1) put(0x70000000 | bit << 16, after - before);
    }
  }
  csr_set(0x7E0, 1);
  csr_set(0x7E1, 1);
}

// Locked entries bind machine mode, and cannot be changed until reset. So this comes last.
static void probe_lock(void) {
  clear_pmp();
  set_pmp(3, 0x80 | NAPOT | R, NAPOT_ADDRESS(U(data) + 256, 256));
  accesses(15, MPP_MACHINE);
  set_pmp(3, NAPOT | R | W | X, 0x1234);
  put(0x20F00000, csr_get(0x3A0));
  put(0x20F00001, csr_get(0x3B3));
  csr_set(0x3B2, 0x1234);  // The one below, which a locked TOR would lock too.
  put(0x20F00002, csr_get(0x3B2));
  csr_set(0x3B5, (U(data) + 1024) >> 2);  // A small range: not this code.
  set_pmp(6, 0x80 | TOR | R, (U(data) + 1040) >> 2);
  csr_set(0x3B5, 0x1234);
  put(0x20F00003, csr_get(0x3B5) == (U(data) + 1024) >> 2);
}

int main(void) {
  signature[0] = 0;
  for (uint32_t i = 0; i < 4; ++i) csr_patterns(0x3A0 + i, 0x7F7F7F7F);  // Never the lock.
  for (uint32_t i = 0; i < 16; i += 15) csr_patterns(0x3B0 + i, 0xFFFFFFFF);
  static const uint16_t user[] = {0x000, 0x004, 0x005, 0x040, 0x041, 0x042, 0x043, 0x044};
  for (unsigned i = 0; i < sizeof user / sizeof user[0]; ++i) csr_patterns(user[i], 0xFFFFFFFF);
  static const uint16_t others[] = {0x800, 0x801, 0x802, 0x803, 0x804, 0x805, 0x806, 0xBC0, 0xBD0};
  for (unsigned i = 0; i < sizeof others / sizeof others[0]; ++i) {
    put(0x10FF0000 | others[i], csr_get(others[i]));
  }
  probe_user();
  probe_places();
  probe_user_interrupts();
  probe_triggers();
  probe_events();
  probe_pmp();
  probe_lock();
  put(0x7FFFFFFF, 0x600DF00D);
  return 0;
}
