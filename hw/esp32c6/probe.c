// SPDX-License-Identifier: Apache-2.0
// Architectural probe for the ESP32-C6 HP CPU, and for Fluffy's RV32 hart. The same ELF runs
// on both. It writes (tag, value) pairs to `signature`, and ends at `done`.
//
// Tags:
//   0x1000_0ccc  CSR ccc read at start, 0xDEADBEEF if it trapped (not for counters)
//   0x1100_0ccc  mcause of that read, or 0xFFFFFFFF if it did not trap
//   0x1200_0ccc  CSR ccc after writing all ones, and 0x1300_0ccc after writing zero
//   0x2000_00nn  integer operation nn over every pair of operands, as a hash
//   0x3000_00nn  load and store results
//   0x40nn_000f  trap test nn: f = 0 cause, 1 mepc, 2 mtval, 3 mstatus, 4 value, 5 traps
//   0x7FFF_FFFF  0x600DF00D, the end
#include <stdint.h>

extern uint32_t signature[];
extern volatile uint32_t trap_record[4];
extern volatile uint32_t trap_count;
extern volatile uint32_t trap_resume;
extern char csr_reads[], csr_writes[];
extern char done[];

uint32_t probe_lw(uint32_t address);
uint32_t probe_lh(uint32_t address);
uint32_t probe_lhu(uint32_t address);
uint32_t probe_lb(uint32_t address);
uint32_t probe_lbu(uint32_t address);
void probe_sw(uint32_t address, uint32_t value);
void probe_sh(uint32_t address, uint32_t value);
void probe_sb(uint32_t address, uint32_t value);
void probe_jump(uint32_t address);
void probe_ecall(void);
void probe_ebreak(void);
void probe_c_ebreak(void);
void probe_c_illegal(void);
void probe_illegal(void);
uint32_t probe_mret(uint32_t mstatus);

// In start.S's order. Flags: 1 read the value (not a counter), 2 test writes.
static const struct {
  uint16_t number;
  uint8_t flags;
} csr_list[] = {
    {0xF11, 1}, {0xF12, 1}, {0xF13, 1}, {0xF14, 1}, {0xF15, 1}, {0x300, 3}, {0x301, 3},
    {0x302, 3}, {0x303, 3}, {0x304, 3}, {0x305, 3}, {0x306, 3}, {0x30A, 3}, {0x310, 3},
    {0x320, 3}, {0x323, 3}, {0x340, 3}, {0x341, 3}, {0x342, 3}, {0x343, 3}, {0x344, 3},
    {0x3A0, 1}, {0x3B0, 1}, {0x7A0, 1}, {0x7A1, 1}, {0x7B0, 1}, {0x7E0, 3}, {0x7E1, 3},
    {0xB00, 0}, {0xB02, 0}, {0xB03, 0}, {0xB80, 0}, {0xB82, 0}, {0xC00, 0}, {0xC01, 0},
    {0xC02, 0}, {0x100, 1}, {0x180, 1}, {0x7E2, 0},
};
#define CSR_COUNT (sizeof csr_list / sizeof csr_list[0])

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
}

static uint32_t csr_read(unsigned i) {
  uint32_t (*read)(void) = (uint32_t (*)(void))(csr_reads + 16 * i);
  trap_resume = 1;
  const uint32_t value = read();
  trap_resume = 0;
  return value;
}

static uint32_t csr_write(unsigned i, uint32_t value) {
  uint32_t (*write)(uint32_t) = (uint32_t (*)(uint32_t))(csr_writes + 16 * i);
  trap_resume = 1;
  const uint32_t read = write(value);
  trap_resume = 0;
  return read;
}

static void probe_csrs(void) {
  for (unsigned i = 0; i < CSR_COUNT; ++i) {
    const uint32_t before = trap_count;
    const uint32_t value = csr_read(i);
    const int trapped = trap_count != before;
    if (csr_list[i].flags & 1) put(0x10000000 | csr_list[i].number, value);
    put(0x11000000 | csr_list[i].number, trapped ? trap_record[0] : 0xFFFFFFFF);
  }
  for (unsigned i = 0; i < CSR_COUNT; ++i) {
    if (!(csr_list[i].flags & 2)) continue;
    put(0x12000000 | csr_list[i].number, csr_write(i, 0xFFFFFFFF));
    put(0x13000000 | csr_list[i].number, csr_write(i, 0));
  }
}

#define OP(name, insn)                                                     \
  static uint32_t name(uint32_t a, uint32_t b) {                           \
    uint32_t r;                                                            \
    __asm__ volatile(insn " %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));       \
    return r;                                                              \
  }
OP(op_add, "add") OP(op_sub, "sub") OP(op_sll, "sll") OP(op_slt, "slt") OP(op_sltu, "sltu")
OP(op_xor, "xor") OP(op_srl, "srl") OP(op_sra, "sra") OP(op_or, "or") OP(op_and, "and")
OP(op_mul, "mul") OP(op_mulh, "mulh") OP(op_mulhsu, "mulhsu") OP(op_mulhu, "mulhu")
OP(op_div, "div") OP(op_divu, "divu") OP(op_rem, "rem") OP(op_remu, "remu")

static uint32_t (*const ops[])(uint32_t, uint32_t) = {
    op_add, op_sub, op_sll,    op_slt,   op_sltu, op_xor,  op_srl, op_sra,  op_or,
    op_and, op_mul, op_mulh, op_mulhsu, op_mulhu, op_div, op_divu, op_rem, op_remu,
};

static const uint32_t operands[] = {
    0,          1,          2,          3,          0xFFFFFFFF, 0xFFFFFFFE, 0xFFFFFFFD,
    0x7FFFFFFF, 0x80000000, 0x80000001, 0x0000001F, 0x00000020, 0x12345678, 0xFEDCBA98,
    0x0000FFFF, 0xFFFF0000,
};

static uint32_t hash(uint32_t h, uint32_t value) {
  // Rotate and add: no multiply, so a wrong multiplier cannot hide in the hash.
  h = (h << 7 | h >> 25) ^ value;
  return h + 0x9E3779B9;
}

static void probe_integer(void) {
  const unsigned count = sizeof operands / sizeof operands[0];
  for (unsigned op = 0; op < sizeof ops / sizeof ops[0]; ++op) {
    uint32_t h = 0;
    for (unsigned i = 0; i < count; ++i) {
      for (unsigned j = 0; j < count; ++j) h = hash(h, ops[op](operands[i], operands[j]));
    }
    put(0x20000000 | op, h);
  }
  // Immediate forms and the compressed instructions the compiler chooses, through a loop that
  // the compiler cannot fold.
  volatile uint32_t seed = 0x13579BDF;
  uint32_t x = seed, h = 0;
  for (int i = 0; i < 64; ++i) {
    x = (x >> 3 | x << 29) + 0x2468ACE1;
    h = hash(h, (x & 0x7FF) + (uint32_t)((int32_t)x >> 13) - (x ^ 0x555));
    h = hash(h, ((int32_t)x < -1000) + (x < 2000U) + (x << (i & 31)));
  }
  put(0x20000100, h);
  uint32_t pc;
  __asm__ volatile("auipc %0, 0x12345" : "=r"(pc));
  put(0x20000101, pc);
}

static void probe_memory(void) {
  static volatile uint32_t words[4];
  const uint32_t base = (uint32_t)(uintptr_t)words;
  words[0] = 0x80FF7F01;
  words[1] = 0x01234567;
  for (unsigned i = 0; i < 4; ++i) {
    put(0x30000000 | i, probe_lb(base + i));
    put(0x30000010 | i, probe_lbu(base + i));
  }
  put(0x30000020, probe_lh(base));
  put(0x30000021, probe_lh(base + 2));
  put(0x30000022, probe_lhu(base + 2));
  put(0x30000023, probe_lw(base));
  probe_sb(base + 9, 0xAB);
  probe_sh(base + 10, 0xCDEF);
  put(0x30000030, words[2]);
  probe_sw(base + 12, 0x76543210);
  put(0x30000031, words[3]);
}

static unsigned trap_tests;

static void record(uint32_t value, uint32_t before) {
  const uint32_t tag = 0x40000000 | trap_tests++ << 16;
  const uint32_t traps = trap_count - before;
  trap_resume = 0;
  put(tag | 0, traps ? trap_record[0] : 0xFFFFFFFF);
  put(tag | 1, traps ? trap_record[1] : 0);
  put(tag | 2, traps ? trap_record[2] : 0);
  put(tag | 3, traps ? trap_record[3] : 0);
  put(tag | 4, value);
  put(tag | 5, traps);
}

static void probe_traps(void) {
  static volatile uint32_t words[4] = {0x11223344, 0x55667788, 0x99AABBCC, 0xDDEEFF00};
  const uint32_t base = (uint32_t)(uintptr_t)words;
  uint32_t before;

  before = trap_count;
  probe_ecall();
  record(0, before);  // 0
  before = trap_count;
  probe_ebreak();
  record(0, before);  // 1
  before = trap_count;
  probe_c_ebreak();
  record(0, before);  // 2
  before = trap_count;
  probe_c_illegal();
  record(0, before);  // 3
  before = trap_count;
  probe_illegal();
  record(0, before);  // 4

  // Misaligned loads and stores in SRAM.
  before = trap_count;
  record(probe_lw(base + 1), before);  // 5
  before = trap_count;
  record(probe_lw(base + 2), before);  // 6
  before = trap_count;
  record(probe_lh(base + 1), before);  // 7
  before = trap_count;
  record(probe_lhu(base + 3), before);  // 8
  before = trap_count;
  probe_sw(base + 5, 0xA1B2C3D4);
  record(words[1], before);  // 9
  before = trap_count;
  probe_sh(base + 11, 0xE5F6);
  record(words[2], before);  // 10

  // Nothing at address 0.
  before = trap_count;
  record(probe_lw(0), before);  // 11
  before = trap_count;
  record(probe_lbu(3), before);  // 12
  before = trap_count;
  probe_sw(0, 1);
  record(0, before);  // 13
  before = trap_count;
  probe_jump(0);
  record(0, before);  // 14
  before = trap_count;
  probe_jump(4);
  record(0, before);  // 15

  // MRET with MPIE clear and set. Interrupts stay off, as mie is zero.
  before = trap_count;
  record(probe_mret(0x00001800), before);  // 16
  before = trap_count;
  record(probe_mret(0x00001880), before);  // 17
}

int main(void) {
  signature[0] = 0;
  probe_csrs();  // First, so the trap CSRs still hold their reset values.
  probe_integer();
  probe_memory();
  probe_traps();
  put(0x7FFFFFFF, 0x600DF00D);
  return 0;
}
