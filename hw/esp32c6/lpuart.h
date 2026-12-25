// SPDX-License-Identifier: Apache-2.0
// What the two halves of the LP UART probe share.
#pragma once
#include "lp.h"
#define UART(offset) REG(0x600B1400u + (offset))
#define FIFO UART(0x00)
#define INT_RAW UART(0x04)
#define INT_ST UART(0x08)
#define INT_ENA UART(0x0C)
#define INT_CLR UART(0x10)
#define CLKDIV UART(0x14)
#define STATUS UART(0x1C)
#define CONF0 UART(0x20)
#define CONF1 UART(0x24)
#define SLEEP0 UART(0x30)
#define SLEEP1 UART(0x34)
#define SLEEP2 UART(0x38)
#define TOUT_CONF UART(0x64)
#define UPDATE UART(0x98)
#define kRxFull (1u << 0)
#define kTxEmpty (1u << 1)
#define kOverflow (1u << 4)
#define kTimeout (1u << 8)
#define kTxDone (1u << 14)
#define kWakeup (1u << 19)
#define LIMITS(low, high) ((low) << 3 | (high) << 11)
static inline uint32_t received(void) { return STATUS >> 3 & 0x1F; }
static inline uint32_t waiting(void) { return STATUS >> 19 & 0x1F; }

enum { kUartInterrupt, kUartWfi, kUartWake };
