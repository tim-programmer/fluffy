/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The interface for vendor peripheral models loaded as shared libraries. A model may also be
 * a coprocessor, or a set of custom instructions, for the cores it is wired to.
 *
 * A model library exports one function, fluffy_model_create, with C linkage. Fluffy calls
 * it once for each [[peripheral]] of type "model" in a board file, with a table of
 * functions for the model to call. The model adds registers, attaches behaviour to them,
 * and fills in its own table of functions for Fluffy to call.
 *
 * Every structure passed in starts with its size in bytes, so that both sides can grow
 * them: a field past the end that the other side gave is taken as zero. Calls return
 * FLUFFY_MODEL_OK or an error code; nothing is thrown across this interface. All calls are
 * made on the thread running the system, at the exact cycle of the access or event.
 */
#ifndef FLUFFY_MODEL_H
#define FLUFFY_MODEL_H

#include <stdint.h>

#include "coprocessor.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The version of this interface. Fluffy refuses models built for a newer one. Version 2 adds
 * coprocessors. */
#define FLUFFY_MODEL_VERSION 2u

enum {
  FLUFFY_MODEL_OK = 0,
  FLUFFY_MODEL_ERROR_ARGUMENT = 1, /* Malformed, or overlapping another register. */
  FLUFFY_MODEL_ERROR_NOT_FOUND = 2,
  FLUFFY_MODEL_ERROR_VERSION = 3,
  FLUFFY_MODEL_ERROR_FAILED = 4, /* The model could not start. */
};

/* How each field of a register behaves on reads and writes. */
typedef enum fluffy_field_access {
  FLUFFY_FIELD_READ_WRITE = 0,
  FLUFFY_FIELD_READ_ONLY = 1,  /* Writes are ignored. */
  FLUFFY_FIELD_WRITE_ONLY = 2, /* Reads as zero. Handlers still see the value. */
  FLUFFY_FIELD_WRITE_ONE_TO_CLEAR = 3,
  FLUFFY_FIELD_WRITE_ONE_TO_SET = 4,
  FLUFFY_FIELD_READ_TO_CLEAR = 5, /* Writes are ignored. */
} fluffy_field_access;

typedef struct fluffy_field {
  uint8_t lsb;
  uint8_t width;
  uint8_t access; /* A fluffy_field_access. */
} fluffy_field;

#define FLUFFY_REGISTER_PRIVILEGED 1u /* Unprivileged accesses fault. */
#define FLUFFY_REGISTER_SECURE 2u     /* Non-secure accesses fault. */

/* `fluffy svd` writes tables of these from an SVD file. */
typedef struct fluffy_register_spec {
  uint32_t size; /* sizeof(fluffy_register_spec) */
  const char* name;
  uint32_t offset;
  uint32_t reset;
  uint32_t bytes; /* 1, 2 or 4. */
  uint32_t flags; /* FLUFFY_REGISTER_* */
  /* Bits outside every field keep their reset value. With no fields at all, the whole
   * register is read-write. */
  const fluffy_field* fields;
  uint32_t field_count;
} fluffy_register_spec;

typedef struct fluffy_model fluffy_model;       /* One peripheral, owned by Fluffy. */
typedef struct fluffy_register fluffy_register; /* Valid for the model's life. */
typedef struct fluffy_event fluffy_event;       /* Valid until the model is destroyed. */

/* What the master reads, given the stored value. */
typedef uint32_t (*fluffy_read_fn)(void* user, uint32_t stored);
/* Runs after the stored value is updated. `written` is the raw data in register position,
 * with zero in bytes that were not written. */
typedef void (*fluffy_write_fn)(void* user, uint32_t written, uint32_t previous);
typedef void (*fluffy_event_fn)(void* user);

/* Coprocessors and custom instructions are described in fluffy/coprocessor.h. */

/* Functions Fluffy gives the model. */
typedef struct fluffy_model_host {
  uint32_t size;
  uint32_t version; /* FLUFFY_MODEL_VERSION of the Fluffy that loaded the model. */

  /* Registers the board file's svd key gave are already added. */
  int (*add_register)(fluffy_model* model, const fluffy_register_spec* spec, fluffy_register** out);
  int (*find_register)(fluffy_model* model, const char* name, fluffy_register** out);
  /* One handler of each kind per register; a later one replaces it. Null removes it. */
  int (*on_read)(fluffy_register* reg, fluffy_read_fn handler, void* user);
  int (*on_write)(fluffy_register* reg, fluffy_write_fn handler, void* user);
  /* The stored value, without side effects. */
  uint32_t (*get)(const fluffy_register* reg);
  void (*set)(fluffy_register* reg, uint32_t value);

  /* The peripheral's interrupt outputs, numbered as the board file's irqs key lists them. */
  int (*set_irq)(fluffy_model* model, uint32_t output, int level);

  /* The current cycle. */
  uint64_t (*now)(const fluffy_model* model);
  /* Events run at a later cycle. One event is pending at most once: scheduling it again
   * moves it. */
  int (*event_create)(fluffy_model* model, fluffy_event_fn callback, void* user,
                      fluffy_event** out);
  int (*event_schedule)(fluffy_event* event, uint64_t delay_cycles); /* At least 1. */
  void (*event_cancel)(fluffy_event* event);

  /* The board file's options string, or "". */
  const char* (*options)(const fluffy_model* model);
  /* The peripheral's name in the board file. */
  const char* (*name)(const fluffy_model* model);
  /* A message for the person running Fluffy. */
  void (*log)(fluffy_model* model, const char* message);

  /* Version 2. Makes the model coprocessor `number` of each core it is wired to; the board
   * file's [core] must list the number in coprocessors, or custom-instructions for CDE. */
  int (*add_coprocessor)(fluffy_model* model, uint32_t number, fluffy_coprocessor_fn handler,
                         void* user);
} fluffy_model_host;

/* Functions the model gives Fluffy. Any may be null. */
typedef struct fluffy_model_ops {
  uint32_t size;
  /* After registers are back at their reset values. */
  void (*reset)(void* state);
  /* Before the model's registers and events are freed. */
  void (*destroy)(void* state);
} fluffy_model_ops;

/* What fluffy_model_create fills in. */
typedef struct fluffy_model_instance {
  uint32_t size;
  fluffy_model_ops ops;
  void* state; /* Passed to every op. */
} fluffy_model_instance;

#if defined(_WIN32)
#define FLUFFY_MODEL_EXPORT __declspec(dllexport)
#else
#define FLUFFY_MODEL_EXPORT __attribute__((visibility("default")))
#endif

/* The function a model library exports. Return FLUFFY_MODEL_OK, or an error to stop the
 * board from being built. `host` stays valid for the model's life. */
typedef int (*fluffy_model_create_fn)(const fluffy_model_host* host, fluffy_model* model,
                                      fluffy_model_instance* instance);
#define FLUFFY_MODEL_ENTRY "fluffy_model_create"

#ifdef __cplusplus
}
#endif

#endif /* FLUFFY_MODEL_H */
