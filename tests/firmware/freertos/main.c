// SPDX-License-Identifier: Apache-2.0
//
// FreeRTOS on a Cortex-M33: tasks at several priorities that hand work to each other
// through a queue, a mutex, a semaphore given by an interrupt, a stream buffer, task
// notifications, an event group and a software timer, while keeping floating-point values
// in registers across every switch. Tasks wait only on each other, never on time, so what
// it prints does not depend on how fast the core is: an MCXN947, QEMU's AN505 and Fluffy's
// boards for both print the same.
//
// Built with TZ (see build_tz.sh), the kernel runs in Non-secure state, and three more tasks
// each keep a Secure context and call Secure functions in secure_main.c, which the tick
// preempts.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "event_groups.h"
#include "queue.h"
#include "semphr.h"
#include "stream_buffer.h"
#include "task.h"
#include "timers.h"
#ifdef TZ
#include "secure_api.h"
#endif

#define REG(address) (*(volatile uint32_t*)(address))
#define NVIC_ISER0 REG(0xE000E100)
#define NVIC_ICER0 REG(0xE000E180)
#define NVIC_ISPR0 REG(0xE000E200)
#define NVIC_IPR0 REG(0xE000E400)

#define ITEMS 500
#define INTERRUPTS 100
#define INCREMENTS 200
#define BYTES 2000
#define TIMER_RUNS 10
#define DELAYS 10

// Bits of `done`, one for each part.
#define DONE_QUEUE (1u << 0)
#define DONE_INTERRUPT (1u << 1)
#define DONE_MUTEX (1u << 2)
#define DONE_STREAM (1u << 3)
#define DONE_TIMER (1u << 4)
#define DONE_DELAY (1u << 5)
#define DONE_SECURE (1u << 6)
#ifdef TZ
#define DONE_ALL 0x7Fu
#else
#define DONE_ALL 0x3Fu
#endif

static EventGroupHandle_t done;

void test_assert(const char* file, int line) {
  taskDISABLE_INTERRUPTS();
  printf("assert %s:%d\n", file, line);
  exit(1);
}
void vApplicationMallocFailedHook(void) {
  printf("malloc failed\n");
  exit(1);
}
void vApplicationStackOverflowHook(TaskHandle_t task, char* name) {
  (void)task;
  printf("stack overflow in %s\n", name);
  exit(1);
}

// Faults print what they can and end the test.
void fault_c(uint32_t exc_return, uint32_t ipsr, uint32_t* msp) {
  uint32_t* frame = msp;
  if (exc_return & 4) __asm volatile("mrs %0, psp" : "=r"(frame));
  printf("fault: exception %lu, EXC_RETURN %08lx, CFSR %08lx, HFSR %08lx, PC %08lx\n",
         (unsigned long)ipsr, (unsigned long)exc_return, (unsigned long)REG(0xE000ED28),
         (unsigned long)REG(0xE000ED2C), (unsigned long)frame[6]);
  exit(1);
}
__attribute__((naked)) void hard_fault_handler(void) {
  __asm volatile("mov r0, lr\n mrs r1, ipsr\n mrs r2, msp\n b fault_c\n");
}

static uint32_t float_bits(float f) {
  uint32_t bits;
  memcpy(&bits, &f, sizeof bits);
  return bits;
}

// --- A queue between two tasks, each keeping a float across its waits ---

static QueueHandle_t queue;
static uint32_t queue_sum;
static float producer_float, consumer_float;

static void producer(void* unused) {
  (void)unused;
  float f = 1.0f;
  for (uint32_t i = 0; i < ITEMS; ++i) {
    xQueueSend(queue, &i, portMAX_DELAY);
    f = f * 1.001f + 0.5f;
  }
  producer_float = f;
  vTaskDelete(NULL);
}

static void consumer(void* unused) {
  (void)unused;
  float f = 2.0f;
  for (uint32_t n = 0; n < ITEMS; ++n) {
    uint32_t item;
    xQueueReceive(queue, &item, portMAX_DELAY);
    queue_sum += item;
    f = f * 0.999f + (float)item;
  }
  consumer_float = f;
  xEventGroupSetBits(done, DONE_QUEUE);
  vTaskDelete(NULL);
}

// --- An interrupt that gives a semaphore and sends to a queue ---

static SemaphoreHandle_t given;
static QueueHandle_t from_interrupt;
static uint32_t interrupt_count, interrupt_sum;

void irq0_handler(void) {
  BaseType_t woken = pdFALSE;
  ++interrupt_count;
  xQueueSendFromISR(from_interrupt, (const void*)&interrupt_count, &woken);
  xSemaphoreGiveFromISR(given, &woken);
  portYIELD_FROM_ISR(woken);
}

static void interrupted(void* unused) {
  (void)unused;
  NVIC_IPR0 = 0x80;  // Below configMAX_SYSCALL_INTERRUPT_PRIORITY, so it may use the API.
  NVIC_ISER0 = 1;
  for (uint32_t n = 0; n < INTERRUPTS; ++n) {
    NVIC_ISPR0 = 1;
    xSemaphoreTake(given, portMAX_DELAY);
    uint32_t value;
    xQueueReceive(from_interrupt, &value, portMAX_DELAY);
    interrupt_sum += value;
  }
  NVIC_ICER0 = 1;
  xEventGroupSetBits(done, DONE_INTERRUPT);
  vTaskDelete(NULL);
}

// --- Two tasks that take turns inside a mutex ---

static SemaphoreHandle_t mutex;
static volatile uint32_t shared;
static uint32_t mutex_finished;

static void incrementer(void* unused) {
  (void)unused;
  for (uint32_t n = 0; n < INCREMENTS; ++n) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    const uint32_t value = shared;
    taskYIELD();  // The other may run, but must wait for the mutex.
    shared = value + 1;
    xSemaphoreGive(mutex);
    taskYIELD();
  }
  taskENTER_CRITICAL();
  const uint32_t finished = ++mutex_finished;
  taskEXIT_CRITICAL();
  if (finished == 2) xEventGroupSetBits(done, DONE_MUTEX);
  vTaskDelete(NULL);
}

// --- A stream buffer, then a task notification back ---

static StreamBufferHandle_t stream;
static TaskHandle_t stream_reader_task;
static uint32_t stream_sum, stream_received;

static void stream_writer(void* unused) {
  (void)unused;
  uint8_t chunk[37];
  uint32_t sent = 0;
  while (sent < BYTES) {
    size_t size = sizeof chunk;
    if (size > BYTES - sent) size = BYTES - sent;
    for (size_t i = 0; i < size; ++i) chunk[i] = (uint8_t)((sent + i) * 7);
    sent += xStreamBufferSend(stream, chunk, size, portMAX_DELAY);
  }
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY);  // From the reader, once it has everything.
  xEventGroupSetBits(done, DONE_STREAM);
  vTaskDelete(NULL);
}
static TaskHandle_t stream_writer_task;

static void stream_reader(void* unused) {
  (void)unused;
  uint8_t chunk[23];
  while (stream_received < BYTES) {
    const size_t got = xStreamBufferReceive(stream, chunk, sizeof chunk, portMAX_DELAY);
    for (size_t i = 0; i < got; ++i) stream_sum = stream_sum * 31 + chunk[i];
    stream_received += got;
  }
  xTaskNotifyGive(stream_writer_task);
  vTaskDelete(NULL);
}

// --- A software timer, and delays ---

static uint32_t timer_runs;

static void timer_callback(TimerHandle_t timer) {
  if (++timer_runs == TIMER_RUNS) {
    xTimerStop(timer, 0);
    xEventGroupSetBits(done, DONE_TIMER);
  }
}

static uint32_t delayed_ticks;

static void delayer(void* unused) {
  (void)unused;
  const TickType_t start = xTaskGetTickCount();
  for (int n = 0; n < DELAYS; ++n) vTaskDelay(3);
  delayed_ticks = xTaskGetTickCount() - start;
  xEventGroupSetBits(done, DONE_DELAY);
  vTaskDelete(NULL);
}

#ifdef TZ
// --- Tasks in Secure code, preempted there ---

#define SECURE_TASKS 3
#define SECURE_CALLS 20
static uint32_t secure_results[SECURE_TASKS];
static uint32_t secure_finished;

static void secure_caller(void* parameter) {
  const uint32_t index = (uint32_t)parameter;
  portALLOCATE_SECURE_CONTEXT(configMINIMAL_SECURE_STACK_SIZE);
  uint32_t result = 0;
  for (uint32_t n = 0; n < SECURE_CALLS; ++n) {
    result = result * 31 + secure_work(index * 1000 + n, 200);
    secure_count(1);
    taskYIELD();
  }
  secure_results[index] = result;
  taskENTER_CRITICAL();
  const uint32_t finished = ++secure_finished;
  taskEXIT_CRITICAL();
  if (finished == SECURE_TASKS) xEventGroupSetBits(done, DONE_SECURE);
  vTaskDelete(NULL);
}
#endif

// --- Waits for everything, then prints ---

static void checker(void* unused) {
  (void)unused;
  const EventBits_t bits = xEventGroupWaitBits(done, DONE_ALL, pdFALSE, pdTRUE, portMAX_DELAY);
  printf("parts done: %02lx\n", (unsigned long)bits);
  printf("queue: sum %lu, floats %08lx %08lx\n", (unsigned long)queue_sum,
         (unsigned long)float_bits(producer_float), (unsigned long)float_bits(consumer_float));
  printf("interrupt: %lu taken, sum %lu\n", (unsigned long)interrupt_count,
         (unsigned long)interrupt_sum);
  printf("mutex: %lu\n", (unsigned long)shared);
  printf("stream: %lu bytes, hash %08lx\n", (unsigned long)stream_received,
         (unsigned long)stream_sum);
  printf("timer: %lu runs\n", (unsigned long)timer_runs);
  printf("delays: %s\n", delayed_ticks >= 3 * DELAYS ? "at least 30 ticks" : "too short");
  int secure_ok = 1;
#ifdef TZ
  portALLOCATE_SECURE_CONTEXT(configMINIMAL_SECURE_STACK_SIZE);  // Before any Secure call.
  const uint32_t calls = secure_count(0);
  printf("secure: %lu calls, results %08lx %08lx %08lx\n", (unsigned long)calls,
         (unsigned long)secure_results[0], (unsigned long)secure_results[1],
         (unsigned long)secure_results[2]);
  secure_ok = calls == SECURE_TASKS * SECURE_CALLS;
#endif
  const int ok = secure_ok && queue_sum == ITEMS * (ITEMS - 1) / 2 && interrupt_count == INTERRUPTS &&
                 interrupt_sum == INTERRUPTS * (INTERRUPTS + 1) / 2 &&
                 shared == 2 * INCREMENTS && stream_received == BYTES &&
                 timer_runs == TIMER_RUNS && delayed_ticks >= 3 * DELAYS;
  printf("%s\n", ok ? "ok" : "FAILED");
  exit(ok ? 0 : 1);
}

int main(void) {
  done = xEventGroupCreate();
  queue = xQueueCreate(4, sizeof(uint32_t));
  given = xSemaphoreCreateBinary();
  from_interrupt = xQueueCreate(2, sizeof(uint32_t));
  mutex = xSemaphoreCreateMutex();
  stream = xStreamBufferCreate(64, 1);
  TimerHandle_t timer = xTimerCreate("timer", 2, pdTRUE, NULL, timer_callback);
  configASSERT(done && queue && given && from_interrupt && mutex && stream && timer);
  xTimerStart(timer, 0);

  const uint16_t stack = 512;
  xTaskCreate(checker, "checker", 2048, NULL, 1, NULL);  // printf needs room.
  xTaskCreate(producer, "producer", stack, NULL, 2, NULL);
  xTaskCreate(consumer, "consumer", stack, NULL, 3, NULL);
  xTaskCreate(interrupted, "interrupted", stack, NULL, 4, NULL);
  xTaskCreate(incrementer, "inc1", stack, NULL, 2, NULL);
  xTaskCreate(incrementer, "inc2", stack, NULL, 2, NULL);
  xTaskCreate(stream_writer, "writer", stack, NULL, 2, &stream_writer_task);
  xTaskCreate(stream_reader, "reader", stack, NULL, 3, &stream_reader_task);
  xTaskCreate(delayer, "delayer", stack, NULL, 3, NULL);
#ifdef TZ
  for (uint32_t i = 0; i < SECURE_TASKS; ++i) {
    xTaskCreate(secure_caller, "secure", stack, (void*)i, 2, NULL);
  }
#endif
  vTaskStartScheduler();
  printf("the scheduler returned\n");
  return 1;
}
