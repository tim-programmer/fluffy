/* SPDX-License-Identifier: Apache-2.0 */
/* Secure functions that the Non-secure FreeRTOS tasks call, through gateways. */
#ifndef SECURE_API_H
#define SECURE_API_H
#include <stdint.h>

/* A long computation on the Secure stack, in integers and floating point, which Non-secure
 * interrupts preempt. Returns a hash of it. */
uint32_t secure_work(uint32_t seed, uint32_t rounds);
/* Adds to a count kept in Secure memory, and returns it. */
uint32_t secure_count(uint32_t add);
#endif
