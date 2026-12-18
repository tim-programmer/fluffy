/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A sample coprocessor, loaded by Fluffy as a vendor model (include/fluffy/model.h). It shows
 * both kinds of coprocessor a Cortex-M33 can have:
 *
 * Coprocessor 3, on the coprocessor interface, has eight 32-bit registers, c0 to c7:
 *   MCR p3, 0, Rt, cN, c0, 0          cN = Rt
 *   MRC p3, 0, Rt, cN, c0, 0          Rt = cN (APSR_nzcv takes bits 31:28)
 *   MCRR p3, 0, Rt, Rt2, cN           cN = Rt, cN+1 = Rt2 (N even)
 *   MRRC p3, 0, Rt, Rt2, cN           the reverse
 *   CDP p3, 1, cD, cN, cM, 0          cD = cN * cM, taking 2 more cycles
 *   CDP p3, 2, cD, cN, cM, 0          cD = cN + cM
 * Anything else is refused, so is an UNDEFINSTR UsageFault.
 *
 * Coprocessor 4 has custom instructions (CDE):
 *   CX1 d = imm                       CX1A d += imm
 *   CX2 d = n * imm                   CX2A d += n * imm
 *   CX3 d = n * m + imm               CX3A d += n * m + imm
 *   with D, the same on 64-bit pairs, n and m widened unsigned.
 *   VCX1 Sd = imm, as a float
 *   VCX2 Sd = Sm * imm                VCX2A Sd += Sm * imm
 *   VCX3 Sd = Sn * Sm + imm           VCX3A Sd += Sn * Sm + imm
 *   on D registers, the same on each half, as two floats.
 *
 * Its one memory-mapped register, COUNT at offset 0, counts the instructions it has run.
 */
#include <fluffy/model.h>
#include <stdlib.h>
#include <string.h>

typedef struct sample {
  const fluffy_model_host* host;
  fluffy_register* count;
  uint32_t c[8];
} sample;

static void counted(sample* s) { s->host->set(s->count, s->host->get(s->count) + 1); }

static int interface(void* user, fluffy_coprocessor_call* call) {
  sample* s = user;
  const uint32_t n = call->crn;
  if ((call->flags & FLUFFY_CP_TWO) != 0) return FLUFFY_MODEL_ERROR_ARGUMENT;
  switch (call->kind) {
    case FLUFFY_CP_MCR:
    case FLUFFY_CP_MRC:
      if (call->opc1 != 0 || call->opc2 != 0 || call->crm != 0 || n > 7) break;
      if (call->kind == FLUFFY_CP_MCR) {
        s->c[n] = (uint32_t)call->n;
      } else {
        call->d = s->c[n];
      }
      counted(s);
      return FLUFFY_MODEL_OK;
    case FLUFFY_CP_MCRR:
    case FLUFFY_CP_MRRC:
      if (call->opc1 != 0 || call->crm % 2 != 0 || call->crm > 6) break;
      if (call->kind == FLUFFY_CP_MCRR) {
        s->c[call->crm] = (uint32_t)call->n;
        s->c[call->crm + 1] = (uint32_t)(call->n >> 32);
      } else {
        call->d = s->c[call->crm] | (uint64_t)s->c[call->crm + 1] << 32;
      }
      counted(s);
      return FLUFFY_MODEL_OK;
    case FLUFFY_CP_CDP:
      if (call->opc2 != 0 || call->crd > 7 || n > 7 || call->crm > 7) break;
      if (call->opc1 == 1) {
        s->c[call->crd] = s->c[n] * s->c[call->crm];
        call->stall = 2;
      } else if (call->opc1 == 2) {
        s->c[call->crd] = s->c[n] + s->c[call->crm];
      } else {
        break;
      }
      counted(s);
      return FLUFFY_MODEL_OK;
    default:
      break;
  }
  return FLUFFY_MODEL_ERROR_ARGUMENT;
}

static float to_float(uint32_t bits) {
  float f;
  memcpy(&f, &bits, sizeof f);
  return f;
}
static uint32_t from_float(float f) {
  uint32_t bits;
  memcpy(&bits, &f, sizeof bits);
  return bits;
}

/* One 32-bit lane of VCX. */
static uint32_t vector_lane(uint32_t kind, int accumulate, uint32_t imm, uint32_t d, uint32_t n,
                            uint32_t m) {
  float result;
  switch (kind) {
    case FLUFFY_CP_VCX1:
      result = (float)imm;
      break;
    case FLUFFY_CP_VCX2:
      result = to_float(m) * (float)imm;
      break;
    default:
      result = to_float(n) * to_float(m) + (float)imm;
      break;
  }
  if (accumulate) result += to_float(d);
  return from_float(result);
}

static int custom(void* user, fluffy_coprocessor_call* call) {
  sample* s = user;
  const int accumulate = (call->flags & FLUFFY_CP_TWO) != 0;
  const int dual = (call->flags & FLUFFY_CP_DUAL) != 0;
  uint64_t result;
  switch (call->kind) {
    case FLUFFY_CP_CX1:
      result = call->imm;
      break;
    case FLUFFY_CP_CX2:
      result = call->n * call->imm;
      break;
    case FLUFFY_CP_CX3:
      result = call->n * call->m + call->imm;
      break;
    case FLUFFY_CP_VCX1:
    case FLUFFY_CP_VCX2:
    case FLUFFY_CP_VCX3: {
      uint64_t lanes = 0;
      for (int lane = 0; lane < (dual ? 2 : 1); ++lane) {
        const unsigned shift = 32u * (unsigned)lane;
        lanes |= (uint64_t)vector_lane(call->kind, accumulate, call->imm,
                                       (uint32_t)(call->d >> shift), (uint32_t)(call->n >> shift),
                                       (uint32_t)(call->m >> shift))
                 << shift;
      }
      call->d = lanes;
      counted(s);
      return FLUFFY_MODEL_OK;
    }
    default:
      return FLUFFY_MODEL_ERROR_ARGUMENT;
  }
  if (accumulate) result += call->d;
  call->d = dual ? result : (uint32_t)result;
  counted(s);
  return FLUFFY_MODEL_OK;
}

static void reset(void* state) {
  sample* s = state;
  memset(s->c, 0, sizeof s->c);
}

static void destroy(void* state) { free(state); }

FLUFFY_MODEL_EXPORT int fluffy_model_create(const fluffy_model_host* host, fluffy_model* model,
                                            fluffy_model_instance* instance) {
  if (host->version < 2 || host->size < sizeof(fluffy_model_host)) {
    return FLUFFY_MODEL_ERROR_VERSION;
  }
  sample* s = calloc(1, sizeof *s);
  if (s == NULL) return FLUFFY_MODEL_ERROR_FAILED;
  s->host = host;
  const fluffy_register_spec count = {.size = sizeof count, .name = "COUNT", .bytes = 4};
  if (host->add_register(model, &count, &s->count) != FLUFFY_MODEL_OK ||
      host->add_coprocessor(model, 3, interface, s) != FLUFFY_MODEL_OK ||
      host->add_coprocessor(model, 4, custom, s) != FLUFFY_MODEL_OK) {
    free(s);
    return FLUFFY_MODEL_ERROR_FAILED;
  }
  instance->ops.reset = reset;
  instance->ops.destroy = destroy;
  instance->state = s;
  return FLUFFY_MODEL_OK;
}
