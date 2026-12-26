/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Fluffy's C interface, for running firmware from programs in C and other languages.
 *
 * Rules that hold for every function:
 * - Every structure passed in starts with its size in bytes. Set it with sizeof. A smaller
 *   size, from an older header, means the fields past it take their defaults.
 * - Functions return FLUFFY_OK or an error code, and fluffy_message() says more about the
 *   last error. Nothing is thrown, and nothing aborts, whatever the arguments.
 * - Callbacks run on the thread that called fluffy_run, with the system at the exact cycle
 *   of the access or instruction. They may call any function here except fluffy_open,
 *   fluffy_close, fluffy_run and fluffy_reset, including ones that change the memory map.
 * - A hook slows down only the addresses it covers.
 * - One fluffy instance must not be used by two threads at once. Instances are independent.
 */
#ifndef FLUFFY_FLUFFY_H
#define FLUFFY_FLUFFY_H

#include <stddef.h>
#include <stdint.h>

#include "coprocessor.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(FLUFFY_STATIC)
#define FLUFFY_API
#elif defined(_WIN32) && defined(FLUFFY_BUILDING)
#define FLUFFY_API __declspec(dllexport)
#elif defined(_WIN32)
#define FLUFFY_API __declspec(dllimport)
#else
#define FLUFFY_API __attribute__((visibility("default")))
#endif

/* Bumped when something is added. Older programs keep working. Version 2 adds coprocessors,
 * custom instructions and the IDAU. Version 3 adds reset-request and fault hooks, system-space
 * access hooks and reads, instruction PC on access/problem reports, MMIO bus faults, per-core
 * options and sliced multi-core execution. Version 4 adds
 * the experimental Cortex-M7 core type. Version 5 adds the host's timer,
 * private registers that Fluffy has no model of, RV32 harts and the hook for
 * stale data. */
#define FLUFFY_API_VERSION 5u

typedef struct fluffy_system fluffy_system;

typedef enum fluffy_error {
  FLUFFY_OK = 0,
  FLUFFY_ERROR_ARGUMENT = 1,    /* A null pointer, bad size, misaligned or overlapping range. */
  FLUFFY_ERROR_UNMAPPED = 2,    /* No memory there to read or write. */
  FLUFFY_ERROR_BOARD = 3,       /* The board file could not be read or built. */
  FLUFFY_ERROR_UNSUPPORTED = 4, /* Not implemented, such as a core type. */
  FLUFFY_ERROR_STATE = 5,       /* Not allowed now, such as writing registers mid-instruction. */
  FLUFFY_ERROR_NOT_FOUND = 6,   /* No such hook. */
  FLUFFY_ERROR_MEMORY = 7,      /* Out of host memory. */
  FLUFFY_ERROR_INTERNAL = 8,
} fluffy_error;

/* The interface version of the library, which may be newer than the header. */
FLUFFY_API uint32_t fluffy_version(void);
/* A short description of an error code. Never null. */
FLUFFY_API const char* fluffy_error_string(int error);
/* More about the last error from this instance, or "". Valid until the next call that
 * fails. */
FLUFFY_API const char* fluffy_message(const fluffy_system* f);

/* --- Opening --- */

typedef enum fluffy_core_type {
  FLUFFY_CORTEX_M0PLUS = 0,
  FLUFFY_CORTEX_M4 = 1,
  FLUFFY_CORTEX_M33 = 2,
  FLUFFY_CORTEX_M7 = 3,
  FLUFFY_RISCV32 = 4, /* Version 5: one RV32 hart, described by fluffy_options.riscv. */
} fluffy_core_type;

#define FLUFFY_FEATURE_MPU 1u
#define FLUFFY_FEATURE_FPU 2u
#define FLUFFY_FEATURE_DSP 4u
#define FLUFFY_FEATURE_TRUSTZONE 8u
/* Version 3 core-specific feature flags. */
#define FLUFFY_FEATURE_SLOW_MULTIPLIER 16u /* Cortex-M0+: 32-cycle multiplier. */
#define FLUFFY_FEATURE_NO_VTOR 32u         /* Cortex-M0+: omit VTOR. */
#define FLUFFY_FEATURE_NO_UNPRIVILEGED 64u /* Cortex-M0+: omit unprivileged Thread mode. */
#define FLUFFY_FEATURE_BITBAND 128u        /* Cortex-M4: bit-band alias regions. */

/* How the system's implementation-defined attribution unit marks a range of memory for a core
 * with TrustZone. Memory no region covers is Non-secure, so the SAU decides. */
typedef enum fluffy_security {
  FLUFFY_NON_SECURE = 0,
  FLUFFY_NON_SECURE_CALLABLE = 1,
  FLUFFY_SECURE = 2,
  FLUFFY_EXEMPT = 3, /* Neither the IDAU nor the SAU applies, as for the system space. */
} fluffy_security;

typedef struct fluffy_idau_region {
  uint32_t base;
  uint64_t size;
  uint32_t security; /* fluffy_security */
  int32_t region;    /* What TT reports as IREGION, or -1 for none. */
} fluffy_idau_region;

/* Version 3: per-core configuration, for heterogeneous multi-core systems and core options
 * without a board file. Set `size` to sizeof(fluffy_core_options). */
typedef struct fluffy_core_options {
  uint32_t size;
  uint32_t core_type;           /* fluffy_core_type */
  uint32_t features;            /* FLUFFY_FEATURE_* */
  uint32_t irqs;                /* External interrupt lines. 0 means 32. */
  uint32_t priority_bits;       /* 0 means the core's default (2 for M0+, 4 otherwise). */
  uint32_t vector_table;        /* VTOR at reset. */
  uint32_t cpuid;               /* 0 means the core's default CPUID (0xE000ED00). */
  uint32_t systick_calib;       /* Value read from SYST_CALIB (0xE000E01C). */
  uint32_t io_port_base;        /* Cortex-M0+ single-cycle I/O port base. */
  uint32_t io_port_size;        /* Cortex-M0+ single-cycle I/O port size. 0 for none. */
  uint32_t coprocessors;        /* Cortex-M33: bitmask for coprocessors 0..7. */
  uint32_t custom_instructions; /* Cortex-M33: bitmask for CDE coprocessors 0..7. */
  const fluffy_idau_region* idau;
  uint32_t idau_count;
} fluffy_core_options;

/* Version 5: an RV32 hart without a board file. Set `size` to sizeof(fluffy_riscv_options).
 * Everything here is copied. */
typedef struct fluffy_riscv_options {
  uint32_t size;
  /* "generic", for machine mode with the standard CSRs, or "esp32-c6-hp" or "esp32-c6-lp", its
   * low-power core. Null means generic. */
  const char* profile;
  /* What the hart has beyond RV32I: `extension_count` names from "m", "a", "c", "zicsr",
   * "zifencei" and "xfluffy", a sample vendor extension, for the generic profile only. Zicsr and
   * Zifencei are always there. Null means the
   * profile's own: M and C for generic. For RV32I alone, point to any array and give a count
   * of 0. */
  const char* const* extensions;
  uint32_t extension_count;
  uint32_t reset_pc; /* Where the hart starts. */
} fluffy_riscv_options;

typedef struct fluffy_options {
  uint32_t size;
  /* A board file. Null for cores alone with nothing mapped, described by the rest. */
  const char* board_file;
  uint32_t core_type; /* fluffy_core_type */
  uint32_t cores;     /* 0 means 1. Only the first runs; the others are held in reset. */
  uint32_t features;  /* FLUFFY_FEATURE_* */
  uint32_t irqs;      /* External interrupt lines. 0 means 32. */
  uint32_t vector_table;
  /* Characters a board's UART sends, and messages from peripheral models. May be null. */
  void (*output)(void* user, const char* text, size_t length);
  void* output_user;
  /* If fluffy_open fails, it writes why here, as a null-terminated string. May be null. */
  char* message;
  size_t message_size;
  /* Version 2, for a Cortex-M33 described here rather than by a board file, which has its own
   * keys for them. Bit n of `coprocessors` puts coprocessor n, 0 to 7, on the core's
   * coprocessor interface: fluffy_coprocessor_attach gives it behaviour. Bit n of
   * `custom_instructions` gives coprocessor n custom instructions (CDE) too. */
  uint32_t coprocessors;
  uint32_t custom_instructions;
  /* With FLUFFY_FEATURE_TRUSTZONE: the IDAU's regions, `idau_count` of them, copied. */
  const fluffy_idau_region* idau;
  uint32_t idau_count;
  /* Version 3: per-core configuration array (1 to 8 entries). When `core_options_count > 0`,
   * each entry describes one core and overrides the single-core fields above. Cannot be
   * combined with `board_file`. */
  const fluffy_core_options* core_options;
  uint32_t core_options_count;
  /* Version 3: uniform core fields when `core_options_count == 0` and `board_file == NULL`. */
  uint32_t priority_bits; /* 0 means the core's default (2 for M0+, 4 otherwise). */
  uint32_t cpuid;         /* 0 means the core's default CPUID. */
  uint32_t systick_calib; /* Value read from SYST_CALIB (0xE000E01C). */
  uint32_t io_port_base;  /* Cortex-M0+ single-cycle I/O port base. */
  uint32_t io_port_size;  /* Cortex-M0+ single-cycle I/O port size. 0 for none. */
  /* Version 3: multi-core execution slice in cycles. 0 (the default) interleaves cores
   * cycle-accurately; a positive value lets each core run up to the next slice boundary per
   * turn for faster, deterministic multi-core execution. Each core then sees what the others
   * write, and their events and interrupts, up to a slice early or late, and cores compete
   * for memory less than they would: instruction fetches not at all. 1,000 runs two busy
   * cores about five times faster than 0. See docs/AS-BUILT.md, Performance. */
  uint32_t core_slice_cycles;
  /* Version 5: needed with a core_type of FLUFFY_RISCV32, and not allowed otherwise. The fields
   * for Arm cores above must then be 0, and `cores` 0 or 1. Null with a board file, which
   * describes its own harts, of which there can be several. */
  const fluffy_riscv_options* riscv;
} fluffy_options;

/* Some functions are for Arm cores only, and return FLUFFY_ERROR_UNSUPPORTED on a system with
 * RV32 harts: those for coprocessors, private registers, exceptions, faults and reset
 * requests. fluffy_hook_trap is for RV32 harts only. */

/* Builds a system. On failure *out is null. */
FLUFFY_API int fluffy_open(const fluffy_options* options, fluffy_system** out);
/* Frees everything, including memory mapped with fluffy_mem_map. Null is allowed. */
FLUFFY_API void fluffy_close(fluffy_system* f);
/* Resets the cores and peripherals, as a core can through AIRCR. Memory is left alone. */
FLUFFY_API int fluffy_reset(fluffy_system* f);
/* Version 5: where an RV32 hart starts from the next reset on, such as the entry address of an
 * ELF that the caller has loaded. Follow it with fluffy_reset. A board file whose hart boots at
 * "elf-entry" needs it. FLUFFY_ERROR_UNSUPPORTED for Arm cores, which read a vector table. */
FLUFFY_API int fluffy_set_reset_pc(fluffy_system* f, uint32_t core, uint32_t address);
/* Version 3: holds a core in reset (held != 0) or releases it to start from its reset vector
 * (held == 0). Secondary Arm cores start held in reset, and RV32 harts if their board says so. */
FLUFFY_API int fluffy_core_set_reset(fluffy_system* f, uint32_t core, int held);

/* Makes `handler` coprocessor `number` of a core, which the core must have: see
 * fluffy_options.coprocessors, or a board file's [core] coprocessors and custom-instructions.
 * It replaces what was attached there before; a null handler leaves the number with nothing
 * attached, so that its instructions are UNDEFINSTR UsageFaults. */
FLUFFY_API int fluffy_coprocessor_attach(fluffy_system* f, uint32_t core, uint32_t number,
                                         fluffy_coprocessor_fn handler, void* user);

/* --- Memory map --- */

#define FLUFFY_PERM_READ 1u
#define FLUFFY_PERM_WRITE 2u
#define FLUFFY_PERM_EXEC 4u
#define FLUFFY_PERM_ALL 7u

/* Addresses and sizes must be multiples of 4, and ranges may not overlap what is mapped.
 * A size is a uint64_t so that the whole 4 GB can be given. Accesses that the permissions
 * forbid fault, or go to a problem hook. */

/* Memory owned by Fluffy, filled with zero. */
FLUFFY_API int fluffy_mem_map(fluffy_system* f, uint32_t address, uint64_t size, uint32_t perms);
/* Version 3: same as fluffy_mem_map, with explicit wait states (0 to 255). */
FLUFFY_API int fluffy_mem_map_ex(fluffy_system* f, uint32_t address, uint64_t size, uint32_t perms,
                                 uint32_t wait_states);
/* Memory owned by the caller, which must outlive the mapping. Fluffy reads and writes it
 * directly. Change it during a run only through fluffy_mem_write, so that cached
 * instructions are forgotten. */
FLUFFY_API int fluffy_mem_map_ptr(fluffy_system* f, uint32_t address, uint64_t size, uint32_t perms,
                                  void* memory);
/* Version 3: same as fluffy_mem_map_ptr, with explicit wait states (0 to 255). */
FLUFFY_API int fluffy_mem_map_ptr_ex(fluffy_system* f, uint32_t address, uint64_t size,
                                     uint32_t perms, void* memory, uint32_t wait_states);

/* Device registers made of two functions. `offset` is from `address`, and `bytes` is 1, 2 or
 * 4. Reads return the value in the low bits. Either function may be null: reads then return
 * zero, and writes are ignored. */
typedef uint32_t (*fluffy_mmio_read_fn)(fluffy_system* f, uint32_t offset, uint32_t bytes,
                                        void* user);
typedef void (*fluffy_mmio_write_fn)(fluffy_system* f, uint32_t offset, uint32_t bytes,
                                     uint32_t value, void* user);
FLUFFY_API int fluffy_mmio_map(fluffy_system* f, uint32_t address, uint64_t size,
                               fluffy_mmio_read_fn read, void* read_user,
                               fluffy_mmio_write_fn write, void* write_user);
/* Inside an MMIO read or write callback: makes this access fail with a bus error.
 * Returns FLUFFY_ERROR_STATE if called outside an MMIO callback. */
FLUFFY_API int fluffy_mmio_fault(fluffy_system* f);
/* Version 5: inside an MMIO read or write callback, makes this access take `cycles` more. The
 * core waits for it, and takes no interrupt meanwhile, as with a slow device, and another core's
 * access to the device waits too; all else, and the host's timer, go on. 0 undoes it.
 * Returns FLUFFY_ERROR_STATE if called outside an MMIO callback. */
FLUFFY_API int fluffy_mmio_wait(fluffy_system* f, uint32_t cycles);

/* Unmaps any part of the range that is mapped. */
FLUFFY_API int fluffy_mem_unmap(fluffy_system* f, uint32_t address, uint64_t size);
/* Changes the permissions of a mapped range, splitting regions if needed. */
FLUFFY_API int fluffy_mem_protect(fluffy_system* f, uint32_t address, uint64_t size,
                                  uint32_t perms);

/* Reads and writes memory as a debugger does: no side effects, no permissions, no time.
 * Device registers cannot be reached this way. */
FLUFFY_API int fluffy_mem_read(fluffy_system* f, uint32_t address, void* out, size_t size);
FLUFFY_API int fluffy_mem_write(fluffy_system* f, uint32_t address, const void* in, size_t size);
/* Side-effect-free read of a word-aligned register in a core's private system space
 * (0xE0000000 to 0xE00FFFFF: SCB, NVIC, SysTick, MPU, SAU, FPU). */
FLUFFY_API int fluffy_sysreg_read(fluffy_system* f, uint32_t core, uint32_t address,
                                  uint32_t* value);
/* Version 5: writes one as a privileged store of a word would. Between runs, in an MMIO callback
 * or in the timer's. */
FLUFFY_API int fluffy_sysreg_write(fluffy_system* f, uint32_t core, uint32_t address,
                                   uint32_t value);

/* --- Registers --- */

typedef enum fluffy_reg {
  FLUFFY_REG_R0 = 0, /* R0 to R12 are 0 to 12. */
  FLUFFY_REG_SP = 13,
  FLUFFY_REG_LR = 14,
  FLUFFY_REG_PC = 15,
  FLUFFY_REG_XPSR = 16, /* Writes change only the N, Z, C, V and Q flags. */
  FLUFFY_REG_MSP = 17,
  FLUFFY_REG_PSP = 18,
  FLUFFY_REG_PRIMASK = 19,
  FLUFFY_REG_CONTROL = 20,
  FLUFFY_REG_S0 = 32, /* S0 to S31 are 32 to 63, as raw bits. Only with an FPU. */
  FLUFFY_REG_FPSCR = 64,
  /* Version 5: x0 to x31 of an RV32 hart are 256 to 287. It has these, FLUFFY_REG_PC and its CSRs,
   * and none of the registers above. Writes to x0 are ignored. */
  FLUFFY_REG_X0 = 256,
} fluffy_reg;

/* Version 5: a CSR of an RV32 hart, by its number, 0 to 0xFFF. Reads have no side effects, and
 * writes change the bits that an instruction could. A CSR that the hart does not have, or a write
 * to a read-only one, is FLUFFY_ERROR_ARGUMENT. */
#define FLUFFY_REG_CSR(number) (0x1000u + (uint32_t)(number))

/* Reading FLUFFY_REG_PC inside a callback (MMIO, access, problem, fault or reset-request)
 * returns the PC of the instruction making the access or causing the event, and
 * FLUFFY_REG_XPSR has that instruction's IT state.
 * Writes are allowed between instructions: before or after a run, or in a code hook. */
FLUFFY_API int fluffy_reg_read(fluffy_system* f, uint32_t core, uint32_t reg, uint32_t* value);
FLUFFY_API int fluffy_reg_write(fluffy_system* f, uint32_t core, uint32_t reg, uint32_t value);

/* --- Hooks --- */

typedef uint64_t fluffy_hook;

/* Before each instruction in [begin, end) on any core. The hook may change registers,
 * including the PC to skip the instruction, and memory, or call fluffy_stop, in which case
 * the run ends after this instruction. Timing is unchanged. */
typedef void (*fluffy_code_fn)(fluffy_system* f, uint32_t core, uint32_t address, void* user);
FLUFFY_API int fluffy_hook_code(fluffy_system* f, uint32_t begin, uint64_t end, fluffy_code_fn hook,
                                void* user, fluffy_hook* out);

#define FLUFFY_ACCESS_READ 1u
#define FLUFFY_ACCESS_WRITE 2u
#define FLUFFY_ACCESS_FETCH 4u
/* Version 3: combine with READ/WRITE to also observe accesses to a core's private system
 * space (0xE0000000 and up, such as VTOR). */
#define FLUFFY_ACCESS_SYSTEM 8u

typedef struct fluffy_access {
  uint32_t size;
  uint32_t core;
  uint32_t kind; /* One FLUFFY_ACCESS_* */
  uint32_t address;
  uint32_t bytes;
  uint32_t value; /* Written or read. */
  uint32_t fault; /* Nonzero if it faulted. */
  uint64_t cycle; /* In which it was granted. */
  uint32_t pc;    /* Version 3: instruction that made the access. */
} fluffy_access;

/* Version 5: software reads or writes a register in the private space that Fluffy has no model of,
 * which otherwise reads as zero and ignores what is written. A read is of the whole word, whatever
 * its size, and the handler sets `access->value`; a write has its own size and address. There is
 * one handler: null takes it away. fluffy_sysreg_read does not call it. */
typedef void (*fluffy_system_register_fn)(fluffy_system* f, fluffy_access* access, void* user);
FLUFFY_API int fluffy_on_unmodelled_system_register(fluffy_system* f,
                                                    fluffy_system_register_fn handler, void* user);

/* After each access over the bus to [begin, end) of the given kinds, by any core. Add
 * FLUFFY_ACCESS_SYSTEM to `kinds` to also see accesses to private space (0xE0000000+). */
typedef void (*fluffy_access_fn)(fluffy_system* f, const fluffy_access* access, void* user);
FLUFFY_API int fluffy_hook_access(fluffy_system* f, uint32_t kinds, uint32_t begin, uint64_t end,
                                  fluffy_access_fn hook, void* user, fluffy_hook* out);

typedef enum fluffy_problem_kind {
  FLUFFY_PROBLEM_UNMAPPED = 0,
  FLUFFY_PROBLEM_FORBIDDEN = 1,  /* The permissions do not allow it. */
  FLUFFY_PROBLEM_UNMODELLED = 2, /* A register a peripheral does not model. */
} fluffy_problem_kind;

typedef struct fluffy_problem {
  uint32_t size;
  uint32_t kind; /* fluffy_problem_kind */
  uint32_t core;
  uint32_t access; /* One FLUFFY_ACCESS_* */
  uint32_t address;
  uint32_t bytes;
  uint32_t value;  /* Written, for writes. */
  uint32_t faults; /* Nonzero if it faults when left to the default. */
  uint64_t cycle;
  uint32_t pc; /* Version 3: instruction that made the access. */
} fluffy_problem;

typedef enum fluffy_resolution {
  FLUFFY_RESOLVE_DEFAULT = 0, /* Leave it to the next hook, then to the board's policy. */
  FLUFFY_RESOLVE_FAULT = 1,   /* A bus fault. */
  FLUFFY_RESOLVE_IGNORE = 2,  /* Reads return zero, and writes are dropped. */
  FLUFFY_RESOLVE_RETRY = 3,   /* Try again: the hook changed the map. */
} fluffy_resolution;

/* For unmapped, forbidden and unmodelled accesses. Hooks are asked in the order added. */
typedef int (*fluffy_problem_fn)(fluffy_system* f, const fluffy_problem* problem, void* user);
FLUFFY_API int fluffy_hook_problem(fluffy_system* f, fluffy_problem_fn hook, void* user,
                                   fluffy_hook* out);

/* On entry to each exception, with its number (11 for SVCall, 16 and up for interrupts),
 * before anything is stacked. */
typedef void (*fluffy_exception_fn)(fluffy_system* f, uint32_t core, uint32_t number, void* user);
FLUFFY_API int fluffy_hook_exception(fluffy_system* f, fluffy_exception_fn hook, void* user,
                                     fluffy_hook* out);

/* Version 3: called when software writes AIRCR.SYSRESETREQ or when a core enters Lockup.
 * While at least one reset-request hook is attached, Fluffy does not reset the system itself;
 * the core runs nothing more until the caller invokes fluffy_reset(). That cannot be done in
 * the hook: call fluffy_stop() there, or let the run end, then call fluffy_reset(). */
typedef enum fluffy_reset_cause {
  FLUFFY_RESET_SYSRESETREQ = 0,
  FLUFFY_RESET_LOCKUP = 1,
} fluffy_reset_cause;

typedef struct fluffy_reset_request {
  uint32_t size;
  uint32_t core;
  uint32_t cause; /* fluffy_reset_cause */
  uint32_t pc;    /* Instruction that requested the reset or caused lockup. */
  uint64_t cycle;
} fluffy_reset_request;

typedef void (*fluffy_reset_request_fn)(fluffy_system* f, const fluffy_reset_request* request,
                                        void* user);
FLUFFY_API int fluffy_hook_reset_request(fluffy_system* f, fluffy_reset_request_fn hook,
                                         void* user, fluffy_hook* out);

/* Version 3: called when a fault is raised on any core, before its exception is taken. */
typedef enum fluffy_fault_cause {
  FLUFFY_FAULT_UNDEFINED = 0,
  FLUFFY_FAULT_INVALID_STATE = 1,
  FLUFFY_FAULT_INVALID_PC = 2,
  FLUFFY_FAULT_NO_COPROCESSOR = 3,
  FLUFFY_FAULT_UNALIGNED = 4,
  FLUFFY_FAULT_DIVIDE_BY_ZERO = 5,
  FLUFFY_FAULT_INSTRUCTION_ACCESS = 6,
  FLUFFY_FAULT_DATA_ACCESS = 7,
  FLUFFY_FAULT_STACK_ACCESS = 8,
  FLUFFY_FAULT_UNSTACK_ACCESS = 9,
  FLUFFY_FAULT_INSTRUCTION_BUS = 10,
  FLUFFY_FAULT_DATA_BUS = 11,
  FLUFFY_FAULT_STACK_BUS = 12,
  FLUFFY_FAULT_UNSTACK_BUS = 13,
  FLUFFY_FAULT_LAZY_ACCESS = 14,
  FLUFFY_FAULT_LAZY_BUS = 15,
  FLUFFY_FAULT_BREAKPOINT = 16,
  FLUFFY_FAULT_STACK_OVERFLOW = 17,
  FLUFFY_FAULT_INVALID_ENTRY = 18,
  FLUFFY_FAULT_INVALID_INTEGRITY = 19,
  FLUFFY_FAULT_INVALID_RETURN = 20,
  FLUFFY_FAULT_ATTRIBUTION = 21,
  FLUFFY_FAULT_INVALID_TRANSITION = 22,
  FLUFFY_FAULT_LAZY_STATE = 23,
  FLUFFY_FAULT_SECURE_NO_COPROCESSOR = 24,
  FLUFFY_FAULT_VECTOR_BUS = 25,
  FLUFFY_FAULT_SVC_PRIORITY = 26,
} fluffy_fault_cause;

typedef struct fluffy_fault {
  uint32_t size;
  uint32_t core;
  uint32_t cause;   /* fluffy_fault_cause */
  uint32_t address; /* Bus/MPU/SAU fault address; what a handler returned to, if that is not
                     * a valid EXC_RETURN; or 0. */
  uint32_t pc;      /* Faulting instruction. */
  uint64_t cycle;
} fluffy_fault;

typedef void (*fluffy_fault_fn)(fluffy_system* f, const fluffy_fault* fault, void* user);
FLUFFY_API int fluffy_hook_fault(fluffy_system* f, fluffy_fault_fn hook, void* user,
                                 fluffy_hook* out);

/* Version 5: firmware on a Cortex-M7 does not maintain its caches around DMA, or around code that
 * it writes. It gets the right data in Fluffy, but on the chip it can get old data, or lose some.
 * DMA is what a board file's stm32-dma does, and what the host tells of with fluffy_note_dma. */
typedef enum fluffy_stale_kind {
  FLUFFY_STALE_CORE_READS = 0,  /* The core reads what DMA wrote after the core cached it. */
  FLUFFY_STALE_OTHER_READS = 1, /* DMA reads what the core wrote and has not cleaned. */
  FLUFFY_STALE_BOTH_WROTE = 2,  /* Both write to a cache line, so one can undo the other. */
  FLUFFY_STALE_DROPPED = 3,     /* One reads what the core wrote, invalidated and did not clean. */
  FLUFFY_STALE_OLD_CODE = 4,    /* The core runs what was written after the instruction cache had
                                 * the line. */
  FLUFFY_STALE_NEW_CODE = 5,    /* The core runs what it wrote and has not cleaned. */
} fluffy_stale_kind;

typedef struct fluffy_stale_data {
  uint32_t size;
  uint32_t kind;     /* A fluffy_stale_kind. */
  uint32_t address;  /* The first byte concerned. */
  uint32_t pc;       /* The core's load, or if DMA read or wrote, the core's last store. For code
                      * the store that wrote it, or 0 if DMA did. */
  const char* other; /* Such as "dma1 stream 0", or "" if only the core had a part. Valid in the
                      * hook. */
  uint64_t cycle;
} fluffy_stale_data;

/* Called once for each cache line and mistake, until the line is maintained or stored to again. */
typedef void (*fluffy_stale_fn)(fluffy_system* f, const fluffy_stale_data* stale, void* user);
FLUFFY_API int fluffy_hook_stale_data(fluffy_system* f, fluffy_stale_fn hook, void* user,
                                      fluffy_hook* out);
/* Version 5: tells that a bus master which the host models itself read or wrote memory, at an
 * address of core 0's. `name` is what fluffy_stale_data then has as `other`. This does not touch
 * the memory: use fluffy_mem_read or fluffy_mem_write too. Does nothing on a system without a
 * Cortex-M7's caches. Hooks can be called before it returns. */
FLUFFY_API int fluffy_note_dma(fluffy_system* f, uint32_t address, uint64_t size, int write,
                               const char* name);

/* Version 5: called as an RV32 hart takes each trap, an exception or an interrupt, before its
 * registers change. They cannot be written in the hook. */
typedef struct fluffy_trap {
  uint32_t size;
  uint32_t core;
  uint32_t cause;     /* As in mcause, without the interrupt bit. */
  uint32_t interrupt; /* Nonzero for an interrupt, and `cause` is then its line. */
  uint32_t pc;        /* The instruction that trapped, or that the interrupt came before. */
  uint32_t value;     /* As in mtval. */
  uint64_t cycle;
} fluffy_trap;

typedef void (*fluffy_trap_fn)(fluffy_system* f, const fluffy_trap* trap, void* user);
FLUFFY_API int fluffy_hook_trap(fluffy_system* f, fluffy_trap_fn hook, void* user,
                                fluffy_hook* out);

/* Version 5: for a device that watches an RV32 hart's stack, as the ESP32-C6's does. After the
 * first instruction with sp (x2) below `lowest` or above `highest`, the hooks of
 * fluffy_hook_stack are called with that instruction's address, and not again until this is
 * called again, which such a hook may do. 0 and 0xFFFFFFFF, as at first, allow everything. They
 * stay through a reset. */
FLUFFY_API int fluffy_stack_bounds(fluffy_system* f, uint32_t core, uint32_t lowest,
                                   uint32_t highest);
typedef void (*fluffy_stack_fn)(fluffy_system* f, uint32_t core, uint32_t pc, void* user);
FLUFFY_API int fluffy_hook_stack(fluffy_system* f, fluffy_stack_fn hook, void* user,
                                 fluffy_hook* out);

/* Allowed inside the hook being removed. */
FLUFFY_API int fluffy_hook_remove(fluffy_system* f, fluffy_hook hook);

/* --- Running --- */

typedef struct fluffy_run_options {
  uint32_t size;
  uint32_t flags;            /* FLUFFY_RUN_* */
  uint64_t max_cycles;       /* 0 for no limit. */
  uint64_t max_instructions; /* On any one core. 0 for no limit. On an RV32 hart, instructions
                              * that trap count too, though not in fluffy_stats. */
  uint64_t max_host_ns;      /* Wall-clock time, checked about every million cycles. */
  /* With FLUFFY_RUN_UNTIL: stop before running this address. A run that starts there stops
   * at once, unless the last run ended there because of it. */
  uint32_t until;
} fluffy_run_options;

#define FLUFFY_RUN_UNTIL 1u

typedef enum fluffy_stop_reason {
  FLUFFY_STOP_CYCLES = 0,
  FLUFFY_STOP_INSTRUCTIONS = 1,
  FLUFFY_STOP_HOST_TIME = 2,
  FLUFFY_STOP_UNTIL = 3,
  FLUFFY_STOP_REQUESTED = 4, /* fluffy_stop. */
  FLUFFY_STOP_ASLEEP = 5,    /* Every core is asleep, and nothing can wake them. The clock
                             * has reached the sleep cycle of the last core. */
} fluffy_stop_reason;

/* Runs until a limit is reached. Options may be null, to run until stopped. */
FLUFFY_API int fluffy_run(fluffy_system* f, const fluffy_run_options* options, uint32_t* reason);
/* From a callback: ends the run once the current instruction or access is done. */
FLUFFY_API int fluffy_stop(fluffy_system* f);

/* Version 5: the host's timer, for its own models' next event. `timer` is called once, when
 * the system reaches `cycle`, and before anything else in that cycle, as if a run had ended
 * there and another begun; but the run goes on. There is one timer: setting it again moves
 * it, and a null `timer` cancels it. A cycle that has passed means the present one, or the
 * next in the timer's own callback. A run
 * still ends with FLUFFY_STOP_ASLEEP when every core is asleep: the timer stays set, and the
 * host knows when it is due. With several cores, one that is ahead of the core whose access sets the timer sees a
 * cycle nearer than that late. It outlasts the run, and a reset. Set it between runs, in an MMIO callback or in the
 * timer's own; elsewhere in a run a core may already be past the cycle, so it is
 * FLUFFY_ERROR_STATE. */
typedef void (*fluffy_timer_fn)(fluffy_system* f, void* user);
FLUFFY_API int fluffy_set_timer(fluffy_system* f, uint64_t cycle, fluffy_timer_fn timer,
                                void* user);

typedef struct fluffy_stats {
  uint32_t size;
  uint64_t cycles;
  uint64_t instructions; /* On all cores. */
  uint64_t bus_accesses; /* Made over the bus, not directly to memory. */
  /* Of `instructions`, those run as translated blocks. 0 in a build without FLUFFY_DBT. */
  uint64_t translated_instructions;
} fluffy_stats;
FLUFFY_API int fluffy_get_stats(const fluffy_system* f, fluffy_stats* stats);
/* Version 5: `cycles` of fluffy_stats alone, for a host that asks the time at each access.
 * 0 if `f` is null. */
FLUFFY_API uint64_t fluffy_cycles(const fluffy_system* f);
/* In a FLUFFY_DBT_PROFILE build, prints the translator's counters so far to stderr, as the
   process's exit does: totals for the process, for a program that does not end by itself.
   Does nothing in any other build. */
FLUFFY_API void fluffy_dbt_profile_print(void);

/* --- Peripherals --- */

/* Drives an external interrupt line of a core. Version 5: for an RV32 hart, `irq` is a bit of
 * mip, 0 to 31, such as 11 for the external interrupt. For core 0 of a board with an ESP32-C6's
 * interrupt matrix it is one of the matrix's sources, 0 to 76, instead. */
FLUFFY_API int fluffy_irq_set(fluffy_system* f, uint32_t core, uint32_t irq, int level);
/* Version 5: drives an input of the board file's DMA request multiplexer (stm32h7-dmamux), 1 to 127
 * as in the chip's manual, for a peripheral that the host models. As long as it is 1 the DMA
 * controller serves it: set it to 0 in the access to the data register that uses up the last data
 * or room there is. */
FLUFFY_API int fluffy_dma_request(fluffy_system* f, uint32_t request, int level);

#ifdef __cplusplus
}
#endif

#endif /* FLUFFY_FLUFFY_H */
