/* SPDX-License-Identifier: Apache-2.0 */
/* FreeRTOS's configuration for tests/firmware/freertos, on a Cortex-M33 with the FPU. Built
 * with TZ, the kernel runs in Non-secure state with the ARM_CM33 port; otherwise in Secure
 * state alone with the ARM_CM33_NTZ port. */
#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

#define configCPU_CLOCK_HZ 25000000
#define configTICK_RATE_HZ 1000
#define configUSE_PREEMPTION 1
#define configUSE_TIME_SLICING 1
#define configUSE_IDLE_HOOK 0
#define configUSE_TICK_HOOK 0
#define configMAX_PRIORITIES 6
#define configMINIMAL_STACK_SIZE 256
#define configTOTAL_HEAP_SIZE (64 * 1024)
#define configUSE_16_BIT_TICKS 0
#define configUSE_MUTEXES 1
#define configUSE_COUNTING_SEMAPHORES 1
#define configUSE_TASK_NOTIFICATIONS 1
#define configUSE_TIMERS 1
#define configTIMER_TASK_PRIORITY 5
#define configTIMER_QUEUE_LENGTH 8
#define configTIMER_TASK_STACK_DEPTH 512
#define configSUPPORT_DYNAMIC_ALLOCATION 1
#define configSUPPORT_STATIC_ALLOCATION 0
#define configCHECK_FOR_STACK_OVERFLOW 2
#define configUSE_MALLOC_FAILED_HOOK 1

#define INCLUDE_vTaskDelay 1
#define INCLUDE_vTaskDelete 1
#define INCLUDE_xTaskGetTickCount 1

/* Cortex-M33. 3 priority bits on the MCXN947; the AN505 has more, and the same values
 * work. Interrupts at 0x40 and below in number may use the API from their handlers. */
#define configENABLE_FPU 1
#define configENABLE_MPU 0
#define configENABLE_MVE 0
#define configPRIO_BITS 3
#define configLIBRARY_LOWEST_INTERRUPT_PRIORITY 7
#define configKERNEL_INTERRUPT_PRIORITY (configLIBRARY_LOWEST_INTERRUPT_PRIORITY << (8 - configPRIO_BITS))
#define configMAX_SYSCALL_INTERRUPT_PRIORITY 0x40
#ifdef TZ
#define configENABLE_TRUSTZONE 1
#define configRUN_FREERTOS_SECURE_ONLY 0
#define secureconfigMAX_SECURE_CONTEXTS 8
#define configMINIMAL_SECURE_STACK_SIZE 1024
#else
#define configENABLE_TRUSTZONE 0
#define configRUN_FREERTOS_SECURE_ONLY 1
#endif

/* The handler names of tests/firmware/common/startup.S. */
#define SVC_Handler svc_handler
#define PendSV_Handler pendsv_handler
#define SysTick_Handler systick_handler

void test_assert(const char* file, int line);
#define configASSERT(x) \
  do {                  \
    if (!(x)) test_assert(__FILE__, __LINE__); \
  } while (0)

#endif
