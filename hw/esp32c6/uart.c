// SPDX-License-Identifier: Apache-2.0
// The UART0 probe for the ESP32-C6 HP CPU: its registers, FIFOs, status, interrupts and bit
// rate, with the transmitter looped back to the receiver inside the chip. It writes (tag, value)
// pairs to `signature`, and ends at `done`, as the CPU probe does. Waits are measured with the
// system timer, and values that vary are written as comparisons.
#include <stdint.h>

extern uint32_t signature[];
extern volatile uint32_t trap_record[4];
extern char vectors[];

#define REG(address) (*(volatile uint32_t*)(uintptr_t)(address))
#define UART(offset) REG(0x60000000u + (offset))
#define FIFO UART(0x00)
#define INT_RAW UART(0x04)
#define INT_ST UART(0x08)
#define INT_ENA UART(0x0C)
#define INT_CLR UART(0x10)
#define CLKDIV UART(0x14)
#define STATUS UART(0x1C)
#define CONF0 UART(0x20)
#define CONF1 UART(0x24)
#define TOUT_CONF UART(0x64)
#define UPDATE UART(0x98)
#define kLoopback (1u << 12)
#define kRxReset (1u << 22)
#define kTxReset (1u << 23)
#define kConf0 0x0010001Cu  // Eight bits, one stop bit, memory clock on.
#define kRxFull (1u << 0)
#define kTxEmpty (1u << 1)
#define kOverflow (1u << 4)
#define kTimeout (1u << 8)
#define kTxDone (1u << 14)
#define kSeen (kRxFull | kTxEmpty | kOverflow | kTimeout | kTxDone)
#define kSource 43u
#define MATRIX(source) REG(0x60010000u + 4u * (source))
#define MATRIX_STATUS1 REG(0x60010138u)
#define LINE_ENABLE REG(0x600C5000u)
#define LINE_PRIORITY(line) REG(0x600C500Cu + 4u * (line))
#define SYSTIMER(offset) REG(0x6000A000u + (offset))

#define CSR_READ(name)                                 \
  ({                                                   \
    uint32_t value_;                                   \
    __asm__ volatile("csrr %0, " #name : "=r"(value_)); \
    value_;                                            \
  })
#define CSR_WRITE(name, value) __asm__ volatile("csrw " #name ", %0" ::"r"(value))

static void put(uint32_t tag, uint32_t value) {
  uint32_t n = signature[0];
  signature[1 + 2 * n] = tag;
  signature[2 + 2 * n] = value;
  signature[0] = n + 1;
}

void fatal(void) {
  for (unsigned i = 0; i < 3; ++i) put(0x7FFFFFFE, trap_record[i]);
  for (;;) {
  }
}

// The low half of counter 0, which runs from reset at 16 MHz.
static uint32_t now(void) {
  SYSTIMER(0x04) = 1u << 30;
  while ((SYSTIMER(0x04) & 1u << 29) == 0) {
  }
  return SYSTIMER(0x44);
}

static void wait(uint32_t ticks) {
  const uint32_t start = now();
  while (now() - start < ticks) {
  }
}

static void update(void) {
  UPDATE = 1;
  while (UPDATE & 1) {
  }
}

static uint32_t received(void) { return STATUS & 0xFF; }
static uint32_t waiting(void) { return STATUS >> 16 & 0xFF; }

// Loopback, with both FIFOs empty and a bit of 20 system timer ticks. A frame is then 200.
#define kFrame 200u
static void quiesce(void) {
  INT_ENA = 0;
  CLKDIV = 50;
  CONF1 = 96 | 96 << 8;
  TOUT_CONF = 10 << 2;
  CONF0 = kConf0 | kLoopback | kRxReset | kTxReset;
  update();
  CONF0 = kConf0 | kLoopback;
  update();
  wait(4 * kFrame);
  INT_CLR = 0xFFFFFFFF;
}

static volatile uint32_t entries;
static volatile uint32_t seen[4];
static volatile uint32_t text;

void irq(uint32_t cause) {
  const uint32_t n = entries;
  if (n == 0) seen[0] = cause;
  if (n == 0) seen[1] = INT_ST;
  while (received()) text = text << 8 | FIFO;
  INT_CLR = INT_ST;
  (void)INT_ST;
  entries = n + 1;
  if (n >= 8) LINE_ENABLE = 0;
}

int main(void) {
  signature[0] = 0;
  CSR_WRITE(mtvec, (uint32_t)(uintptr_t)vectors);

  // 1: registers as a reset halt leaves them, but for STATUS, whose pins the board drives, and
  // the transmit FIFO's addresses, which it keeps.
  for (uint32_t offset = 0x04; offset <= 0x9C; offset += 4) {
    if (offset != 0x1C && offset != 0x68) put(0x55000000 | offset, UART(offset));
  }
  // What each of these holds after ones and then zeros.
  static const uint8_t held[] = {0x0C, 0x14, 0x24, 0x64};
  for (unsigned i = 0; i < sizeof held; ++i) {
    const uint32_t old = UART(held[i]);
    UART(held[i]) = 0xFFFFFFFF;
    put(0x55000100 | held[i], UART(held[i]));
    UART(held[i]) = 0;
    put(0x55000200 | held[i], UART(held[i]));
    UART(held[i]) = old;
  }
  quiesce();

  // 2: one byte. The bit rate is the last value: system timer ticks for 20 frames, over 20.
  put(0x55100000, received());
  put(0x55100001, FIFO);  // Empty.
  put(0x55100002, received());
  put(0x55100003, INT_RAW & kSeen);
  FIFO = 0x1A5;
  wait(kFrame / 2);
  put(0x55100004, received());
  put(0x55100005, INT_RAW & kSeen);
  wait(2 * kFrame);
  put(0x55100006, received());
  put(0x55100007, INT_RAW & kSeen);
  put(0x55100008, FIFO);
  put(0x55100009, received());
  put(0x5510000A, FIFO);  // Empty again.
  INT_CLR = 0xFFFFFFFF;
  put(0x5510000B, INT_RAW & kSeen);
  uint32_t start = now();
  for (unsigned i = 0; i < 20; ++i) FIFO = i;
  put(0x5510000C, waiting() >= 18);
  while (received() < 20) {
  }
  put(0x5510000D, (now() - start + 100) / 200);
  for (unsigned i = 0; i < 20; ++i) start = FIFO;
  put(0x5510000E, start);
  quiesce();
  // Half the rate, and with a fraction of a sixteenth, over 100 frames.
  static const uint32_t dividers[] = {100, 50 | 8u << 20};
  for (unsigned k = 0; k < 2; ++k) {
    CLKDIV = dividers[k];
    update();
    start = now();
    for (unsigned i = 0; i < 100; ++i) FIFO = i;
    while (received() < 100) {
    }
    put(0x55100010 | k, (now() - start + 50) / 100);
    quiesce();
  }

  // 3: the receive threshold. INT_RAW with 3, 4 and 5 bytes there, cleared each time, and as they
  // are read.
  CONF1 = 4 | 96 << 8;
  update();
  for (unsigned i = 0; i < 6; ++i) {
    FIFO = 0x40 + i;
    wait(2 * kFrame);
    put(0x55200000 | i, INT_RAW & (kRxFull | kOverflow));
    INT_CLR = kRxFull;
    put(0x55200010 | i, INT_RAW & kRxFull);
  }
  for (unsigned i = 0; i < 6; ++i) {
    put(0x55200020 | i, FIFO);
    INT_CLR = kRxFull;
    put(0x55200030 | i, INT_RAW & kRxFull);
  }
  CONF1 = 0 | 96 << 8;  // Threshold 0.
  wait(20);
  INT_CLR = kRxFull;
  put(0x55200040, INT_RAW & kRxFull);
  quiesce();

  // 4: the transmit threshold: bytes waiting, against 0, 1 and 4.
  static const uint8_t limits[] = {0, 1, 4};
  for (unsigned i = 0; i < 3; ++i) {
    const uint32_t tag = 0x55300000 | i << 8;
    CONF1 = 96 | (uint32_t)limits[i] << 8;
    wait(20);
    INT_CLR = kTxEmpty;
    put(tag, INT_RAW & kTxEmpty);
    for (unsigned k = 0; k < 10; ++k) FIFO = k;
    INT_CLR = kTxEmpty | kTxDone;
    put(tag | 1, INT_RAW & (kTxEmpty | kTxDone));
    while ((INT_RAW & kTxEmpty) == 0) {
    }
    put(tag | 2, waiting());
    put(tag | 3, INT_RAW & kTxDone);
    wait(12 * kFrame);
    put(tag | 4, INT_RAW & (kTxEmpty | kTxDone));
    INT_CLR = kTxEmpty | kTxDone;
    put(tag | 5, INT_RAW & (kTxEmpty | kTxDone));
    quiesce();
  }

  // 5: overflow. Bytes are sent one at a time and not read. Each FIFO holds 132.
  for (unsigned i = 1; i <= 140; ++i) {
    FIFO = i;
    wait(3 * kFrame / 2);
    if (i >= 131 && i <= 134) {
      put(0x55400000 | i, received());
      put(0x55400100 | i, INT_RAW & (kRxFull | kOverflow));
      INT_CLR = kOverflow;
      put(0x55400200 | i, INT_RAW & kOverflow);
    }
  }
  // The bytes that did not fit have taken the place of others: each run of successive bytes, as
  // its first byte, where that was in the FIFO, and the number in it.
  uint32_t at = 0;
  uint32_t first = 0;
  uint32_t length = 0;
  while (received()) {
    const uint32_t byte = FIFO;
    if (length != 0 && byte != first + length) {
      put(0x55400300 | (at - length), first | length << 8);
      length = 0;
    }
    if (length++ == 0) first = byte;
    ++at;
  }
  put(0x55400300 | (at - length), first | length << 8);
  // Then the next bytes, with no reset.
  for (unsigned i = 0; i < 10; ++i) {
    FIFO = 0xF0 + i;
    wait(3 * kFrame / 2);
    put(0x55400400 | i, FIFO);
    put(0x55400410 | i, received());
  }
  quiesce();
  // Many more bytes written at once than the transmit FIFO holds. All that fit are sent.
  for (unsigned i = 0; i < 200; ++i) FIFO = i;
  put(0x55400310, waiting());
  for (start = now(); now() - start < 140 * kFrame;) {
    if (received()) (void)FIFO;
  }
  put(0x55400311, waiting());
  quiesce();

  // 6: the receive timeout, of 20 bit times, in system timer ticks from the end of a byte.
  TOUT_CONF = 1 | 20 << 2;
  update();
  put(0x55500000, INT_RAW & kTimeout);
  wait(20 * kFrame);
  put(0x55500001, INT_RAW & kTimeout);  // Nothing was received.
  FIFO = 0x31;
  while (received() == 0) {
  }
  start = now();
  while ((INT_RAW & kTimeout) == 0) {
  }
  uint32_t took = now() - start;
  put(0x55500002, (took + 10) / 20);
  INT_CLR = kTimeout;
  put(0x55500003, INT_RAW & kTimeout);
  wait(20 * kFrame);
  put(0x55500004, INT_RAW & kTimeout);  // Again, with the byte still there.
  FIFO = 0x32;
  wait(8 * kFrame);
  put(0x55500005, INT_RAW & kTimeout);
  put(0x55500006, received());
  (void)FIFO;  // One of the two read, cleared a little later and then after the timeout again.
  wait(kFrame / 2);
  INT_CLR = kTimeout;
  put(0x55500008, INT_RAW & kTimeout);
  wait(4 * kFrame);
  put(0x55500009, INT_RAW & kTimeout);
  (void)FIFO;  // And both.
  wait(kFrame / 2);
  INT_CLR = kTimeout;
  put(0x5550000A, INT_RAW & kTimeout);
  wait(4 * kFrame);
  put(0x5550000B, INT_RAW & kTimeout);
  // Read before the timeout.
  INT_CLR = kTimeout;
  while (received()) (void)FIFO;
  wait(20);
  INT_CLR = kTimeout;
  FIFO = 0x33;
  while (received() == 0) {
  }
  (void)FIFO;
  wait(8 * kFrame);
  put(0x55500007, INT_RAW & kTimeout);
  quiesce();

  // 7: FIFO resets, with bytes in the receive FIFO, and loopback off.
  for (unsigned i = 0; i < 5; ++i) FIFO = i;
  wait(8 * kFrame);
  put(0x55600000, received());
  CONF0 = kConf0 | kLoopback | kRxReset;
  put(0x55600001, received());  // Not yet: only an update applies CONF0, or at once.
  update();
  put(0x55600002, received());
  CONF0 = kConf0 | kLoopback;
  update();
  put(0x55600003, received());
  put(0x55600004, UPDATE);
  quiesce();

  // 8: the interrupt, source 43, on line 9.
  MATRIX(kSource) = 9;
  LINE_PRIORITY(9) = 1;
  LINE_ENABLE = 1u << 9;
  CSR_WRITE(mie, 0xFFFFFFFF);
  CONF1 = 3 | 0 << 8;
  update();
  INT_CLR = 0xFFFFFFFF;
  FIFO = 'a';
  FIFO = 'b';
  wait(4 * kFrame);
  put(0x55700000, INT_ST);
  INT_ENA = kRxFull;
  wait(20);
  put(0x55700001, CSR_READ(mip));
  FIFO = 'c';
  wait(4 * kFrame);
  put(0x55700002, INT_ST);
  put(0x55700003, CSR_READ(mip));
  put(0x55700004, MATRIX_STATUS1);
  __asm__ volatile("csrsi mstatus, 8");
  wait(100);
  __asm__ volatile("csrci mstatus, 8");
  put(0x55700005, entries);
  put(0x55700006, seen[0]);
  put(0x55700007, seen[1]);
  put(0x55700008, text);
  put(0x55700009, INT_ST);
  // And woken from WFI by a byte count reached in the background.
  entries = 0;
  text = 0;
  for (unsigned i = 0; i < 3; ++i) FIFO = 'x' + i;
  __asm__ volatile("csrsi mstatus, 8");
  while (entries == 0) __asm__ volatile("wfi");
  __asm__ volatile("csrci mstatus, 8");
  put(0x55700010, entries);
  put(0x55700011, text);

  // Leaves the pins as they were.
  quiesce();
  put(0x7FFFFFFF, 0x600DF00D);
  return 0;
}
