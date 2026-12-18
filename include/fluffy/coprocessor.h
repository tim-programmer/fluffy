/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Coprocessors and custom instructions for a Cortex-M33, shared by the C interface
 * (fluffy.h) and the interface for vendor models (model.h).
 */
#ifndef FLUFFY_COPROCESSOR_H
#define FLUFFY_COPROCESSOR_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* An instruction for a coprocessor, from 0 to 7, on a Cortex-M33's coprocessor interface, or
 * one of its custom instructions (CDE). The core has checked that the code may use the
 * coprocessor, and read the operands. */
typedef enum fluffy_coprocessor_kind {
  FLUFFY_CP_MCR = 0,  /* Writes n (Rt). */
  FLUFFY_CP_MRC = 1,  /* Reads d, into Rt, or with FLUFFY_CP_TO_FLAGS bits 31:28 into NZCV. */
  FLUFFY_CP_MCRR = 2, /* Writes n: Rt low, Rt2 high. */
  FLUFFY_CP_MRRC = 3, /* Reads d, the same way round. */
  FLUFFY_CP_CDP = 4,
  /* Custom instructions: d is the destination before (used by the accumulating forms) and
   * the result after, a core register or with FLUFFY_CP_DUAL a pair, Rd low. */
  FLUFFY_CP_CX1 = 5, /* d from imm */
  FLUFFY_CP_CX2 = 6, /* d from n and imm */
  FLUFFY_CP_CX3 = 7, /* d from n, m and imm */
  /* Vector custom instructions on S registers, or with FLUFFY_CP_DUAL D registers.
   * Note: VCX2 takes its source register in m (matching ARM VCX2 Sd, Sm, #imm). */
  FLUFFY_CP_VCX1 = 8, /* d from imm */
  FLUFFY_CP_VCX2 = 9, /* d from m and imm */
  FLUFFY_CP_VCX3 = 10, /* d from n, m and imm */
} fluffy_coprocessor_kind;

#define FLUFFY_CP_TWO 1u        /* MCR2 to CDP2; for CDE, the accumulating forms. */
#define FLUFFY_CP_DUAL 2u       /* CX1D to CX3D, or VCX on D registers. */
#define FLUFFY_CP_TO_FLAGS 4u   /* The destination is APSR_nzcv. */
#define FLUFFY_CP_SECURE 8u     /* Run by Secure code. */
#define FLUFFY_CP_PRIVILEGED 16u /* Run by privileged code. */

typedef struct fluffy_coprocessor_call {
  uint32_t size;
  uint32_t kind; /* A fluffy_coprocessor_kind. */
  uint32_t coprocessor;
  uint32_t flags; /* FLUFFY_CP_* */
  /* The fields of MCR to CDP as the instruction has them, and CDE's immediate. */
  uint8_t opc1, opc2, crd, crn, crm;
  uint32_t imm;
  uint64_t d, n, m;
  uint32_t stall; /* Set by the coprocessor: cycles it holds the core for, after the first. */
} fluffy_coprocessor_call;

/* Return 0 (FLUFFY_OK, FLUFFY_MODEL_OK) if the coprocessor accepts the instruction, or
 * anything else for an UNDEFINSTR UsageFault. */
typedef int (*fluffy_coprocessor_fn)(void* user, fluffy_coprocessor_call* call);

#ifdef __cplusplus
}
#endif

#endif /* FLUFFY_COPROCESSOR_H */
