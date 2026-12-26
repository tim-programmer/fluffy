// SPDX-License-Identifier: Apache-2.0
//
// USART1 sends to itself in half-duplex mode, by itself and then with DMA1. That takes its pin, as
// the receiver sees a low level without: PB14, open-drain with the chip's pull-up. On the WeAct board
// it only goes to the header, where nothing must be connected.
// It asks what the reference manual leaves open, and how long things take. The last part leaves out
// the data cache's maintenance, and then does it right. Called by probe.S, with the stack in DTCM.
#include <stdint.h>

#define REG(address) (*(volatile uint32_t*)(address))
#define CCR REG(0xE000ED14)
#define DCIMVAC REG(0xE000EF5C)
#define DCISW REG(0xE000EF60)
#define DCCMVAC REG(0xE000EF68)
#define DCCIMVAC REG(0xE000EF70)
#define DCCISW REG(0xE000EF74)
#define DC (1u << 16)
#define CYCCNT REG(0xE0001004)
#define AHB1ENR REG(0x580244D8)
#define AHB4ENR REG(0x580244E0)
#define APB2ENR REG(0x580244F0)
#define LISR REG(0x40020000)
#define LIFCR REG(0x40020008)
#define SCR(n) REG(0x40020010 + 0x18 * (n))
#define SNDTR(n) REG(0x40020014 + 0x18 * (n))
#define SPAR(n) REG(0x40020018 + 0x18 * (n))
#define SM0AR(n) REG(0x4002001C + 0x18 * (n))
#define SM1AR(n) REG(0x40020020 + 0x18 * (n))
#define SFCR(n) REG(0x40020024 + 0x18 * (n))
#define MUX(n) REG(0x40020800 + 4 * (n))
#define CR1 REG(0x40011000)
#define CR2 REG(0x40011004)
#define CR3 REG(0x40011008)
#define BRR REG(0x4001100C)
#define RTOR REG(0x40011014)
#define ISR REG(0x4001101C)
#define ICR REG(0x40011020)
#define RDR REG(0x40011024)
#define TDR REG(0x40011028)

#define MODER REG(0x58020400)
#define OTYPER REG(0x58020404)
#define PUPDR REG(0x5802040C)
#define AFRH REG(0x58020424)

#define UE (1u << 0)
#define RE (1u << 2)
#define TE (1u << 3)
#define FIFOEN (1u << 29)
#define HDSEL (1u << 3)
#define DMAR (1u << 6)
#define DMAT (1u << 7)
#define IDLE (1u << 4)
#define RXNE (1u << 5)
#define TC (1u << 6)
#define TXE (1u << 7)
#define RTOF (1u << 11)

#define TO_MEMORY (1u << 10)
#define TO_USART (1u << 6 | 1u << 10)
#define MWORDS (2u << 13)
#define CIRC (1u << 8)
#define DBM (1u << 18)

// Which case runs, for whoever watches: twice its number, and one more if it is done right.
#define STEP REG(0x20000000)

#define BARRIER() __asm volatile("dsb; isb" ::: "memory")

enum { kBytes = 32, kResults = 240, kDivider = 640, kReceive = 41, kTransmit = 42 };
static volatile uint8_t* const from = (volatile uint8_t*)0x24010000;
static volatile uint8_t* const to = (volatile uint8_t*)0x24011000;

static volatile uint32_t* out;

static void by_set_and_way(volatile uint32_t* operation) {
  BARRIER();
  for (uint32_t set = 0; set < 256; ++set) {
    for (uint32_t way = 0; way < 4; ++way) *operation = way << 30 | set << 5;
  }
  BARRIER();
}
static void to_buffer(volatile uint32_t* operation, const volatile void* start) {
  BARRIER();
  for (uint32_t at = 0; at < 64; at += 32) *operation = (uint32_t)(uintptr_t)start + at;
  BARRIER();
}
static void rest(uint32_t cycles) {
  const uint32_t before = CYCCNT;
  while (CYCCNT - before < cycles) {
  }
}
// Cycles until a flag is set, or 0 if it is not.
static uint32_t until(uint32_t flag) {
  const uint32_t before = CYCCNT;
  while ((ISR & flag) == 0) {
    if (CYCCNT - before > 100000) return 0;
  }
  return CYCCNT - before;
}

static void usart(uint32_t one, uint32_t three) {
  CR1 = 0;
  CR2 = 0;
  CR3 = HDSEL | three;
  BRR = kDivider;
  RTOR = 0;
  ICR = ~0u;
  CR1 = UE | TE | RE | one;
}
// With the idle frame that goes first behind it.
static void ready(uint32_t one, uint32_t three) {
  usart(one, three);
  rest(20 * 10 * kDivider);
  ICR = ~0u;
}
static void stop(uint32_t n) {
  SCR(n) = 0;
  while ((SCR(n) & 1) != 0) {
  }
  LIFCR = 0xF7D;
}
static void stream(uint32_t n, uint32_t request, volatile uint8_t* memory, uint32_t items,
                   uint32_t control, uint32_t fifo) {
  stop(n);
  MUX(n) = request;
  SPAR(n) = (control & TO_USART) == TO_USART ? 0x40011028 : 0x40011024;
  SM0AR(n) = (uint32_t)(uintptr_t)memory;
  SM1AR(n) = (uint32_t)(uintptr_t)memory + 32;
  SNDTR(n) = items;
  SFCR(n) = fifo;
  BARRIER();
  SCR(n) = control | 1;
}
static uint8_t value(uint32_t round, uint32_t n) { return (uint8_t)(round * 50 + n); }
static void fill(volatile uint8_t* at, uint32_t round) {
  for (uint32_t n = 0; n < 64; ++n) at[n] = value(round, n);
  to_buffer(&DCCIMVAC, at);
}
static uint32_t wrong(uint32_t round, uint32_t bytes) {
  uint32_t count = 0;
  for (uint32_t n = 0; n < bytes; ++n) count += to[n] != value(round, n);
  return count;
}
// Until a stream is done, or its time is up.
static uint32_t finish(uint32_t n) {
  const uint32_t before = CYCCNT;
  while ((SCR(n) & 1) != 0 && CYCCNT - before < 1000000) {
  }
  BARRIER();
  return CYCCNT - before;
}
static void transfer(void) {
  ready(0, DMAR | DMAT);
  stream(0, kReceive, to, kBytes, TO_MEMORY, 0);
  stream(1, kTransmit, from, kBytes, TO_USART, 0);
  finish(0);
}

static void alone(void) {
  usart(0, 0);
  *out++ = ISR;
  const uint32_t before = CYCCNT;
  TDR = 0x41;
  *out++ = ISR;
  until(TXE);
  *out++ = CYCCNT - before;
  until(RXNE);
  *out++ = CYCCNT - before;
  until(TC);
  *out++ = CYCCNT - before;
  *out++ = ISR;
  *out++ = RDR;
  *out++ = ISR;
  *out++ = until(IDLE);
  // One that has nothing in front of it, and then two.
  ICR = ~0u;
  uint32_t start = CYCCNT;
  TDR = 0x42;
  until(TC);
  *out++ = CYCCNT - start;
  start = CYCCNT;
  TDR = 0x43;
  until(TXE);
  TDR = 0x44;
  *out++ = ISR;
  until(TC);
  *out++ = CYCCNT - start;
  *out++ = ISR;  // Of three only the first is there.
  *out++ = RDR;
  *out++ = ISR;
  *out++ = RDR;
  // A timeout of 25 bits.
  ICR = ~0u;
  RTOR = 25;
  CR2 = 1u << 23;
  TDR = 0x45;
  until(RXNE);
  *out++ = until(RTOF);
  *out++ = ISR;
  (void)RDR;
  // The FIFOs, with one more than there is room for.
  ready(FIFOEN, 0);
  *out++ = ISR;
  for (uint32_t n = 0; n < 17; ++n) {
    TDR = n;
    if (n == 0) rest(100);
  }
  *out++ = ISR;
  until(TC);
  *out++ = ISR;
  *out++ = RDR;
  *out++ = ISR;
}

static void with_dma(void) {
  // Nothing asks yet, but what is to be sent is read ahead.
  static const uint8_t kFifos[] = {0, 4, 5, 6, 7};
  fill(from, 1);
  for (uint32_t n = 0; n < 5; ++n) {
    stream(1, 0, from, kBytes, TO_USART | (n != 0 ? MWORDS : 0), kFifos[n]);
    rest(1000);
    *out++ = SNDTR(1);
    *out++ = SFCR(1);
    *out++ = LISR;
    SCR(1) = 0;
    rest(1000);
    *out++ = SCR(1);
    *out++ = LISR;
    *out++ = SFCR(1);
  }

  fill(to, 0);
  ready(0, DMAR | DMAT);
  stream(0, kReceive, to, kBytes, TO_MEMORY, 0);
  stream(1, kTransmit, from, kBytes, TO_USART, 0);
  *out++ = finish(1);
  *out++ = LISR;
  *out++ = finish(0);
  *out++ = LISR;
  *out++ = wrong(1, kBytes);
  *out++ = ISR;
  *out++ = SNDTR(0);
  *out++ = SNDTR(1);

  // Words are put together in the FIFO, and what is left is written when the stream is stopped.
  fill(to, 0);
  ready(0, DMAR | DMAT);
  stream(0, kReceive, to, kBytes, TO_MEMORY | MWORDS, 7);
  stream(1, kTransmit, from, 22, TO_USART | MWORDS, 5);
  finish(1);
  until(TC);
  *out++ = SNDTR(0);
  *out++ = SFCR(0);
  *out++ = LISR;
  *out++ = wrong(1, 22);
  SCR(0) = 0;
  finish(0);
  *out++ = wrong(1, 22);
  *out++ = SNDTR(0);
  *out++ = LISR;

  // Round and round, 20 characters into 8 bytes.
  fill(to, 0);
  ready(0, DMAR | DMAT);
  stream(0, kReceive, to, 8, TO_MEMORY | CIRC, 0);
  stream(1, kTransmit, from, 20, TO_USART, 0);
  finish(1);
  until(TC);
  *out++ = SNDTR(0);
  *out++ = LISR;
  *out++ = SCR(0);
  for (uint32_t n = 0; n < 12; n += 4) *out++ = *(volatile uint32_t*)(uintptr_t)&to[n];
  // And in two buffers of 8, of which it is now in the first again.
  fill(to, 0);
  ready(0, DMAR | DMAT);
  stream(0, kReceive, to, 8, TO_MEMORY | DBM, 0);
  stream(1, kTransmit, from, 20, TO_USART, 0);
  finish(1);
  until(TC);
  *out++ = SNDTR(0);
  *out++ = SCR(0);
  *out++ = *(volatile uint32_t*)(uintptr_t)&to[0];
  *out++ = *(volatile uint32_t*)(uintptr_t)&to[4];
  *out++ = *(volatile uint32_t*)(uintptr_t)&to[32];
  // The other buffer's address can change, and that of this one not.
  LIFCR = 0x3F;
  SM1AR(0) = 0x24011080;
  *out++ = SM1AR(0);
  *out++ = SCR(0) & 1;
  SM0AR(0) = 0x24011080;
  *out++ = SM0AR(0);
  *out++ = SCR(0) & 1;
  *out++ = LISR;
  stop(0);
  // Without its enable bits the USART does not ask.
  ready(0, 0);
  stream(0, kReceive, to, 8, TO_MEMORY, 0);
  stream(1, kTransmit, from, 8, TO_USART, 0);
  rest(20 * 10 * kDivider);
  *out++ = SNDTR(0);
  *out++ = SNDTR(1);
  *out++ = LISR;
  stop(0);
  stop(1);
}

static uint32_t received(int right) {
  fill(from, 2);
  fill(to, 3);
  wrong(3, kBytes);
  transfer();
  if (right) to_buffer(&DCIMVAC, to);
  return wrong(2, kBytes);
}
static uint32_t sent(int right) {
  fill(from, 3);
  fill(to, 4);
  for (uint32_t n = 0; n < 64; ++n) (void)from[n];
  for (uint32_t n = 0; n < 64; ++n) from[n] = value(1, n);
  if (right) to_buffer(&DCCMVAC, from);
  transfer();
  return wrong(1, kBytes);
}

uint32_t batch(void);
uint32_t batch(void) {
  volatile uint32_t* const results = (volatile uint32_t*)0x20000100;
  for (uint32_t n = 0; n < kResults; ++n) results[n] = 0;
  out = results;
  STEP = 100;
  const uint32_t clocks = AHB1ENR;
  const uint32_t clocks2 = APB2ENR;
  AHB1ENR = clocks | 1;
  APB2ENR = clocks2 | 1u << 4;
  (void)APB2ENR;
  const uint32_t clocks4 = AHB4ENR;
  AHB4ENR = clocks4 | 1u << 1;
  (void)AHB4ENR;
  const uint32_t mode = MODER, type = OTYPER, pull = PUPDR, alternate = AFRH;
  AFRH = (alternate & ~(15u << 24)) | 4u << 24;
  OTYPER = type | 1u << 14;
  PUPDR = (pull & ~(3u << 28)) | 1u << 28;
  MODER = (mode & ~(3u << 28)) | 2u << 28;
  by_set_and_way(&DCISW);
  alone();
  with_dma();
  by_set_and_way(&DCISW);
  CCR |= DC;
  BARRIER();
  for (uint32_t n = 0; n < 2; ++n) {
    for (int right = 0; right < 2; ++right) {
      STEP = 2 * n + (uint32_t)right;
      *out++ = (n == 0 ? received : sent)(right);
      by_set_and_way(&DCCISW);
    }
  }
  STEP = 100;
  CCR &= ~DC;
  BARRIER();
  by_set_and_way(&DCCISW);
  CR1 = CR2 = CR3 = 0;
  for (uint32_t n = 0; n < 2; ++n) {
    stop(n);
    MUX(n) = 0;
    SFCR(n) = 0x21;
  }
  MODER = mode;
  PUPDR = pull;
  OTYPER = type;
  AFRH = alternate;
  AHB4ENR = clocks4;
  AHB1ENR = clocks;
  APB2ENR = clocks2;
  BARRIER();

  for (uint32_t n = 0; n < kResults; ++n) REG(0x24009040 + 4 * n) = results[n];
  REG(0x24009030) = 64 + 4 * kResults;
  return 0x24009028;
}
