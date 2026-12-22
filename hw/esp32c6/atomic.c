// SPDX-License-Identifier: Apache-2.0
// The probe for the ESP32-C6 HP CPU's atomic instructions. It writes (tag, value) pairs to
// `signature`, and ends at `done`, as the CPU probe does.
//
// Tags:
//   0x100n_0000  AMO n over every pair of operands, as a hash of old and new values
//   0x20nn_000f  LR and SC test nn: f = 0 LR's value, 1 SC's result, 2 the word after
//   0x30nn_000f  access test nn: f = 0 traps, 1 cause, 2 mtval, 3 result, 4 the word after
//   0x50nn_0000  for n of one kind of instruction between LR and SC: bit n is set if SC succeeds,
//                for n up to 31, then up to 63 in 0x50nn_0001
//   0x7FFF_FFFF  0x600DF00D, the end
#include <stdint.h>

extern uint32_t signature[];
extern volatile uint32_t trap_record[4];
extern volatile uint32_t trap_count;
extern volatile uint32_t trap_resume;

static void put(uint32_t tag, uint32_t value) {
  uint32_t n = signature[0];
  signature[1 + 2 * n] = tag;
  signature[2 + 2 * n] = value;
  signature[0] = n + 1;
}

void fatal(void) {
  for (unsigned i = 0; i < 3; ++i) put(0x7FFFFFFE, trap_record[i]);
}

#define AMO_WORD(funct5, aqrl) ((funct5) << 27 | (aqrl) << 25 | 11u << 20 | 10u << 15 | 2u << 12 | \
                                10u << 7 | 0x2Fu)
// a0 = op(address in a0, operand in a1)
#define AMO(name, funct5, aqrl)                                                              \
  static uint32_t name(uint32_t address, uint32_t operand) {                                 \
    register uint32_t a0 __asm__("a0") = address;                                            \
    register uint32_t a1 __asm__("a1") = operand;                                            \
    __asm__ volatile(".option push\n.option norvc\n.word %2\n.option pop" : "+r"(a0)         \
                     : "r"(a1), "i"(AMO_WORD(funct5, aqrl)) : "memory");                     \
    return a0;                                                                               \
  }
AMO(amo_add, 0x00u, 0u)
AMO(amo_swap, 0x01u, 3u)
AMO(amo_xor, 0x04u, 1u)
AMO(amo_and, 0x0Cu, 2u)
AMO(amo_or, 0x08u, 3u)
AMO(amo_min, 0x10u, 0u)
AMO(amo_max, 0x14u, 0u)
AMO(amo_minu, 0x18u, 0u)
AMO(amo_maxu, 0x1Cu, 0u)
AMO(reserved_op, 0x05u, 0u)
AMO(lr_with_rs2, 0x02u, 0u)  // Reserved: rs2 is a1.
AMO(sc_plain, 0x03u, 0u)

static uint32_t (*const amos[])(uint32_t, uint32_t) = {
    amo_add, amo_swap, amo_xor, amo_and, amo_or, amo_min, amo_max, amo_minu, amo_maxu,
};

static const uint32_t operands[] = {
    0,          1,          2,          3,          0xFFFFFFFF, 0xFFFFFFFE, 0xFFFFFFFD,
    0x7FFFFFFF, 0x80000000, 0x80000001, 0x0000001F, 0x00000020, 0x12345678, 0xFEDCBA98,
    0x0000FFFF, 0xFFFF0000,
};

static uint32_t hash(uint32_t h, uint32_t value) {
  h = (h << 7 | h >> 25) ^ value;
  return h + 0x9E3779B9;
}

static volatile uint32_t words[1024] __attribute__((aligned(4096)));
#define ADDRESS(i) ((uint32_t)(uintptr_t) & words[i])

// LR.W of words[0], then `between`, which may use t1 and t2 and has a2 = words, then SC.W to
// a2 + `offset`.
#define SEQUENCE(name, between, offset)                                                       \
  static void name(uint32_t test) {                                                           \
    for (unsigned i = 0; i < 1024; ++i) words[i] = 0x100 + i;                                 \
    uint32_t loaded, result;                                                                  \
    register uint32_t a2 __asm__("a2") = ADDRESS(0);                                          \
    trap_resume = 1;                                                                          \
    __asm__ volatile(                                                                         \
        ".option push\n.option arch, +a\n.option norvc\n"                                     \
        "li t0, 0x5C5C\nli t3, " #offset "\nadd t3, a2, t3\n"                                 \
        "lr.w %0, (a2)\n" between "\nsc.w %1, t0, (t3)\n.option pop"                          \
        : "=&r"(loaded), "=&r"(result)                                                        \
        : "r"(a2)                                                                             \
        : "t0", "t1", "t2", "t3", "memory");                                                  \
    trap_resume = 0;                                                                          \
    put(0x20000000 | test << 16, loaded);                                                     \
    put(0x20000001 | test << 16, result);                                                     \
    put(0x20000002 | test << 16, words[(offset) / 4]);                                        \
  }
SEQUENCE(seq_plain, "", 0)
SEQUENCE(seq_twice, "sc.w t1, t0, (a2)", 0)
SEQUENCE(seq_next_word, "", 4)
SEQUENCE(seq_next_line, "", 64)
SEQUENCE(seq_far, "", 2048)
SEQUENCE(seq_store_same, "li t1, 7\nsw t1, 0(a2)", 0)
SEQUENCE(seq_store_byte, "li t1, 7\nsb t1, 1(a2)", 0)
SEQUENCE(seq_store_next, "li t1, 7\nsw t1, 4(a2)", 0)
SEQUENCE(seq_store_far, "li t1, 7\nsw t1, 1024(a2)", 0)
SEQUENCE(seq_load_same, "lw t1, 0(a2)", 0)
SEQUENCE(seq_load_far, "lw t1, 1024(a2)", 0)
SEQUENCE(seq_trap, "ecall", 0)
SEQUENCE(seq_failed_sc, "addi t2, a2, 4\nsc.w t1, t0, (t2)", 0)
SEQUENCE(seq_second_lr, "addi t2, a2, 4\nlr.w t1, (t2)", 0)
SEQUENCE(seq_second_lr_there, "addi t2, a2, 4\nlr.w t1, (t2)", 4)
SEQUENCE(seq_amo_same, "li t1, 7\namoadd.w t2, t1, (a2)", 0)
SEQUENCE(seq_amo_next, "li t1, 7\naddi t2, a2, 4\namoadd.w t2, t1, (t2)", 0)
SEQUENCE(seq_fence, "fence\n.word 0x0000100F", 0)
SEQUENCE(seq_wait, "li t1, 20000\n1: addi t1, t1, -1\nbnez t1, 1b", 0)
SEQUENCE(seq_misaligned_lr, "addi t2, a2, 6\nlr.w t1, (t2)", 0)
SEQUENCE(seq_misaligned_sc, "addi t2, a2, 6\nsc.w t1, t0, (t2)", 0)
SEQUENCE(seq_nop, "nop", 0)
SEQUENCE(seq_add_const, "addi t1, t0, 1", 0)
SEQUENCE(seq_nops, ".rept 64\nnop\n.endr", 0)
SEQUENCE(seq_many_nops, ".rept 1500\nnop\n.endr", 0)
SEQUENCE(seq_not_taken, "bnez zero, 1f\n1:", 0)
SEQUENCE(seq_taken, "beqz zero, 1f\nnop\n1:", 0)
SEQUENCE(seq_back, "li t1, 2\n1: addi t1, t1, -1\nbnez t1, 1b", 0)
SEQUENCE(seq_jump, "j 1f\nnop\n1:", 0)
SEQUENCE(seq_fence_only, "fence", 0)
SEQUENCE(seq_fence_i, ".word 0x0000100F", 0)
SEQUENCE(seq_mul, "mul t1, t0, t0", 0)
SEQUENCE(seq_div, "li t1, 3\ndiv t1, t0, t1", 0)
SEQUENCE(seq_csr_read, "csrr t1, mscratch", 0)
SEQUENCE(seq_csr_write, "csrr t1, mscratch\ncsrw mscratch, t1", 0)
SEQUENCE(seq_compressed, ".option rvc\nc.nop\nc.nop\n.option norvc", 0)
SEQUENCE(seq_branch_out, "bne t0, t0, 1f\naddi t1, t0, 1\n1:", 0)
SEQUENCE(seq_loop_10, "li t1, 10\n1: addi t1, t1, -1\nbnez t1, 1b", 0)
SEQUENCE(seq_loop_200, "li t1, 200\n1: addi t1, t1, -1\nbnez t1, 1b", 0)

static void (*const sequences[])(uint32_t) = {
    seq_plain,         seq_twice,         seq_next_word,       seq_next_line, seq_far,
    seq_store_same,    seq_store_byte,    seq_store_next,      seq_store_far, seq_load_same,
    seq_load_far,      seq_trap,          seq_failed_sc,       seq_second_lr, seq_second_lr_there,
    seq_amo_same,      seq_amo_next,      seq_fence,           seq_wait,      seq_misaligned_lr,
    seq_misaligned_sc,
    seq_nop, seq_add_const, seq_nops, seq_many_nops, seq_not_taken, seq_taken, seq_back, seq_jump, seq_fence_only, seq_fence_i, seq_mul, seq_div, seq_csr_read, seq_csr_write, seq_compressed, seq_branch_out, seq_loop_10, seq_loop_200,
};

static uint32_t lr(uint32_t address, uint32_t unused) {
  (void)unused;
  uint32_t value = 0x5EA15EA1;
  __asm__ volatile(".option push\n.option arch, +a\n.option norvc\nlr.w %0, (%1)\n.option pop"
                   : "+&r"(value) : "r"(address));
  return value;
}
static uint32_t lr_sc(uint32_t address, uint32_t value) {
  uint32_t result = 0x5EA15EA1;
  __asm__ volatile(
      ".option push\n.option arch, +a\n.option norvc\nlr.w t1, (%1)\nsc.w %0, %2, (%1)\n.option pop"
      : "+&r"(result) : "r"(address), "r"(value) : "t1", "memory");
  return result;
}

static void access(uint32_t test, uint32_t (*op)(uint32_t, uint32_t), uint32_t address,
                   uint32_t operand) {
  trap_record[0] = trap_record[2] = 0;
  const uint32_t before = trap_count;
  trap_resume = 1;
  const uint32_t result = op(address, operand);
  trap_resume = 0;
  put(0x30000000 | test << 16, trap_count - before);
  put(0x30000001 | test << 16, trap_record[0]);
  put(0x30000002 | test << 16, trap_record[2]);
  put(0x30000003 | test << 16, result);
  put(0x30000004 | test << 16, *(volatile uint32_t*)(uintptr_t)(address & ~3u));
}

// Code made in RAM: LR.W, `n` halves or words of `filler`, SC.W and a return of SC's result.
static uint16_t code[160] __attribute__((aligned(64)));
static uint32_t with_filler(uint32_t filler, unsigned n, unsigned start) {
  uint16_t* p = code + start;
  const uint32_t entry = (uint32_t)(uintptr_t)p;
#define EMIT(word) (*p++ = (uint16_t)(word), *p++ = (uint16_t)((word) >> 16))
  EMIT(0x100522AFu);  // lr.w t0, (a0)
  for (unsigned i = 0; i < n; ++i) {
    *p++ = (uint16_t)filler;
    if ((filler & 3) == 3) *p++ = (uint16_t)(filler >> 16);
  }
  EMIT(0x1855252Fu);  // sc.w a0, t0, (a0)
  EMIT(0x00008067u);  // ret
  __asm__ volatile("fence\n.word 0x0000100F" ::: "memory");
  return ((uint32_t (*)(uint32_t))(uintptr_t)entry)(ADDRESS(0));
}

int main(void) {
  signature[0] = 0;
  const unsigned count = sizeof operands / sizeof operands[0];
  for (unsigned n = 0; n < sizeof amos / sizeof amos[0]; ++n) {
    uint32_t h = 0;
    for (unsigned i = 0; i < count; ++i) {
      for (unsigned j = 0; j < count; ++j) {
        words[0] = operands[i];
        h = hash(h, amos[n](ADDRESS(0), operands[j]));
        h = hash(h, words[0]);
      }
    }
    put(0x10000000 | n << 16, h);
  }
  for (unsigned n = 0; n < sizeof sequences / sizeof sequences[0]; ++n) sequences[n](n);

  static uint32_t (*const kinds[])(uint32_t, uint32_t) = {lr, sc_plain, lr_sc, amo_add, amo_swap};
  // RAM, misaligned RAM, LP SRAM, a plain register (the system timer's TARGET2_LO), one of
  // INTPRI's, the CLINT's compare register, a register of the CPU's PLIC block, and address 0.
  const uint32_t places[] = {ADDRESS(8),  ADDRESS(8) + 1, ADDRESS(8) + 2, 0x50000100, 0x6000A030,
                             0x600C500C,  0x20001810,     0x20001010,     0};
  uint32_t test = 0;
  for (unsigned p = 0; p < sizeof places / sizeof places[0]; ++p) {
    if (places[p] != 0) *(volatile uint32_t*)(uintptr_t)(places[p] & ~3u) = 5;
    for (unsigned k = 0; k < sizeof kinds / sizeof kinds[0]; ++k) {
      access(test++, kinds[k], places[p], 2 + k);
    }
  }
  access(test++, reserved_op, ADDRESS(8), 1);
  access(test++, lr_with_rs2, ADDRESS(8), 1);
  static const struct {
    uint32_t word;
    uint32_t start;
  } fillers[] = {
      {0x00000013, 0},  // nop
      {0x0001, 0},      // c.nop
      {0x02534333, 0},  // div t1, t1, t0
      {0x02530333, 0},  // mul t1, t1, t0
      {0x00000463, 0},  // beqz zero, .+8: skips every other one
      {0x00000013, 1},  // nop, not on a word
      {0x00000013, 6},  // nop, elsewhere in a line
      {0x34002373, 0},  // csrr t1, mscratch
  };
  for (unsigned k = 0; k < sizeof fillers / sizeof fillers[0]; ++k) {
    uint32_t good[2] = {0, 0};
    // An even number of branches ends on the SC.
    for (unsigned n = 0; n < 64; n += k == 4 ? 2 : 1) {
      if (with_filler(fillers[k].word, n, fillers[k].start) == 0) good[n / 32] |= 1u << n % 32;
    }
    put(0x50000000 | k << 16, good[0]);
    put(0x50000001 | k << 16, good[1]);
  }
  put(0x7FFFFFFF, 0x600DF00D);
  return 0;
}
