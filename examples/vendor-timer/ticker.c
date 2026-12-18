/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Behaviour for the TICKER peripheral in ticker.svd. Its registers come from the header
 * that `fluffy svd ticker.svd TICKER` writes; only what they do is written here.
 */
#include <stdlib.h>

#include "ticker_registers.h"

enum { kEnable = 1u << 0, kInterruptEnable = 1u << 1, kExpired = 1u << 0 };

typedef struct ticker {
  const fluffy_model_host* host;
  fluffy_model* model;
  fluffy_register* ctrl;
  fluffy_register* load;
  fluffy_register* status;
  fluffy_register* expiries;
  fluffy_event* expiry;
  uint64_t started; /* The cycle at which the count was last LOAD. */
} ticker;

static uint32_t period(const ticker* t) { return t->host->get(t->load) + 1; }

static void update_interrupt(ticker* t) {
  const int level =
      (t->host->get(t->ctrl) & kInterruptEnable) != 0 && (t->host->get(t->status) & kExpired) != 0;
  t->host->set_irq(t->model, 0, level);
}

static void start(ticker* t) {
  t->started = t->host->now(t->model);
  t->host->event_schedule(t->expiry, period(t));
}

static void expired(void* user) {
  ticker* t = user;
  t->host->set(t->status, t->host->get(t->status) | kExpired);
  const uint32_t count = t->host->get(t->expiries);
  if (count < 0xFFFF) t->host->set(t->expiries, count + 1);
  update_interrupt(t);
  start(t);
}

static uint32_t read_count(void* user, uint32_t stored) {
  ticker* t = user;
  (void)stored;
  if ((t->host->get(t->ctrl) & kEnable) == 0) return 0;
  const uint64_t elapsed = t->host->now(t->model) - t->started;
  return (uint32_t)(period(t) - 1 - elapsed % period(t));
}

static void write_ctrl(void* user, uint32_t written, uint32_t previous) {
  ticker* t = user;
  (void)written;
  const uint32_t now_enabled = t->host->get(t->ctrl) & kEnable;
  if (now_enabled && !(previous & kEnable)) start(t);
  if (!now_enabled) t->host->event_cancel(t->expiry);
  update_interrupt(t);
}

static void write_status(void* user, uint32_t written, uint32_t previous) {
  (void)written;
  (void)previous;
  update_interrupt(user);
}

static void reset(void* state) {
  ticker* t = state;
  t->host->event_cancel(t->expiry);
  t->host->set_irq(t->model, 0, 0);
}

static void destroy(void* state) { free(state); }

FLUFFY_MODEL_EXPORT int fluffy_model_create(const fluffy_model_host* host, fluffy_model* model,
                                            fluffy_model_instance* instance) {
  if (host->version < 1) return FLUFFY_MODEL_ERROR_VERSION;
  ticker* t = calloc(1, sizeof *t);
  if (t == NULL) return FLUFFY_MODEL_ERROR_FAILED;
  t->host = host;
  t->model = model;
  for (uint32_t i = 0; i < TICKER_REGISTER_COUNT; ++i) {
    if (host->add_register(model, &TICKER_registers[i], NULL) != FLUFFY_MODEL_OK) {
      free(t);
      return FLUFFY_MODEL_ERROR_FAILED;
    }
  }
  fluffy_register* count = NULL;
  if (host->find_register(model, "CTRL", &t->ctrl) != FLUFFY_MODEL_OK ||
      host->find_register(model, "LOAD", &t->load) != FLUFFY_MODEL_OK ||
      host->find_register(model, "COUNT", &count) != FLUFFY_MODEL_OK ||
      host->find_register(model, "STATUS", &t->status) != FLUFFY_MODEL_OK ||
      host->find_register(model, "EXPIRIES", &t->expiries) != FLUFFY_MODEL_OK ||
      host->event_create(model, expired, t, &t->expiry) != FLUFFY_MODEL_OK) {
    free(t);
    return FLUFFY_MODEL_ERROR_FAILED;
  }
  host->on_read(count, read_count, t);
  host->on_write(t->ctrl, write_ctrl, t);
  host->on_write(t->status, write_status, t);
  instance->ops.reset = reset;
  instance->ops.destroy = destroy;
  instance->state = t;
  return FLUFFY_MODEL_OK;
}
