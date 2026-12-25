// SPDX-License-Identifier: Apache-2.0
// The second UART0 probe for the ESP32-C6: frame formats, parity and framing errors, breaks,
// flow control, command characters and RS-485. The transmitter is looped back to the receiver
// inside the chip, so no pin matters. It writes (tag, value) pairs to `signature`, and ends at
// `done`, as the CPU probe does.
//
// Each test nn gives 0x10nn_00ff: ff = 0 INT_RAW, 1 the number of bytes received, 2 to 4 the first
// twelve of them, 5 bytes still to be sent, 6 STATUS's pins, and 0x10 + n when bit n of INT_RAW
// was first seen set, in UNIT.
//
// With LP_UART it runs the same tests on the LP UART, at the same bit rate. Its FIFOs hold fewer
// bytes, and its counts and limits are three bits further up. Those read are moved to UART0's places.
#include <stdint.h>

extern uint32_t signature[];
extern volatile uint32_t trap_record[4];

#define REG(address) (*(volatile uint32_t*)(uintptr_t)(address))
#ifdef LP_UART
#define UART(offset) REG(0x600B1400u + (offset))
#define STATUS line_status()
#define LIMITS(low, high) ((low) << 3 | (high) << 11)  // As fields of CONF1 and of SWFC_CONF1.
#define kFar 12u                                       // A limit that no test reaches.
#define kClocks 200u                                   // In a bit.
#else
#define UART(offset) REG(0x60000000u + (offset))
#define STATUS UART(0x1C)
#define LIMITS(low, high) ((low) | (high) << 8)
#define kFar 96u
#define kClocks 400u
#endif
#define FIFO UART(0x00)
#define INT_RAW UART(0x04)
#define INT_ENA UART(0x0C)
#define INT_CLR UART(0x10)
#define CLKDIV UART(0x14)
#define CONF0 UART(0x20)
#define CONF1 UART(0x24)
#define HWFC UART(0x2C)
#define SWFC0 UART(0x3C)
#define SWFC1 UART(0x40)
#define TXBRK UART(0x44)
#define IDLE UART(0x48)
#define RS485 UART(0x4C)
#define AT_PRE UART(0x50)
#define AT_POST UART(0x54)
#define AT_GAP UART(0x58)
#define AT_CHAR UART(0x5C)
#define TOUT UART(0x64)
#define UPDATE UART(0x98)
#define SYSTIMER(offset) REG(0x6000A000u + (offset))

#ifndef UNIT
#define UNIT(ticks) ((ticks) / (kBit / 2))  // Whole half bits.
#endif
#define kLoop (0x00100000u | 1u << 12)
#define k8N1 (kLoop | 0x1Cu)
#define k8E1 (k8N1 | 2u)
#define kBreak (1u << 6)
#define kFlow (1u << 13)
#define kInvert (1u << 16)  // Of the transmitter's output, which loopback carries.
#define kKeepOut (1u << 18)
#define kRts (1u << 21)
#define kTxDone (1u << 14)
#define kBit 160u  // System timer ticks.

#ifdef LP_UART
static uint32_t line_status(void) {
  const uint32_t status = UART(0x1C);
  return (status & 0xE000E000) | (status >> 3 & 0x001F001F);
}
#endif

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

static uint32_t now(void) {
  SYSTIMER(0x04) = 1u << 30;
  while ((SYSTIMER(0x04) & 1u << 29) == 0) {
  }
  return SYSTIMER(0x44);
}
static void update(void) {
  UPDATE = 1;
  while (UPDATE & 1) {
  }
}

static uint32_t test;
static uint32_t start;
static uint32_t known;
static uint32_t when[20];

static void look(void) {
  uint32_t fresh = INT_RAW & 0xFFFFF & ~known;
  if (fresh == 0) return;
  const uint32_t at = now() - start;
  known |= fresh;
  for (uint32_t i = 0; i < 20; ++i, fresh >>= 1) {
    if (fresh & 1) when[i] = at;
  }
}
static void begin(void) {
  known = INT_RAW & 0xFFFFF;
  start = now();
}
// Until a number of half bits after the test began.
static void until(uint32_t halves) {
  while (now() - start < halves * kBit / 2) look();
}
static void wait(uint32_t bits) {
  const uint32_t from = now();
  while (now() - from < bits * kBit) {
  }
}

static void configure(uint32_t conf0) {
  INT_ENA = 0;
  CLKDIV = kClocks;
  CONF1 = LIMITS(kFar, kFar);
  HWFC = 0;
  SWFC0 = 0x1311;
  SWFC1 = LIMITS(0, kFar == 96 ? 0xE0u : kFar);
  TXBRK = 10;
  IDLE = 0x100 | 20 << 10;
  RS485 = 0;
  AT_PRE = AT_POST = 0x901;
  AT_GAP = 11;
  AT_CHAR = 0x32B;
  TOUT = 0;
  CONF0 = k8N1 | 3u << 22;
  update();
  CONF0 = k8N1;
  update();
  wait(30);
  CONF0 = conf0;
  update();
  wait(3);
  INT_CLR = 0xFFFFFFFF;
}

static void finish(uint32_t halves) {
  until(halves);
  const uint32_t tag = 0x10000000 | test++ << 16;
  const uint32_t status = STATUS;
  put(tag, INT_RAW & 0xFFFFF);
  put(tag | 1, status & 0xFF);
  uint32_t text[3] = {0, 0, 0};
  for (uint32_t i = 0; i < (status & 0xFF); ++i) {
    const uint32_t byte = FIFO;
    if (i < 12) text[i / 4] = text[i / 4] << 8 | byte;
  }
  for (uint32_t i = 0; i < 3; ++i) put(tag | (2 + i), text[i]);
  put(tag | 5, status >> 16 & 0xFF);
  put(tag | 6, status & 0xE000E000);
  for (uint32_t i = 2; i < 20; ++i) {
    if (known >> i & 1) put(tag | (0x10 + i), UNIT(when[i]));
    when[i] = 0;
  }
}

static void write(const char* text) {
  while (*text) FIFO = (uint8_t)*text++;
}
static void send(const char* text, uint32_t halves) {
  begin();
  write(text);
  finish(halves);
}

// Gives the receiver a waveform: `count` levels of a bit each, low bit first, then high again.
static void draw(uint32_t conf0, uint32_t levels, uint32_t count, uint32_t halves) {
  configure(conf0);
  begin();
  uint32_t last = 1;
  for (uint32_t i = 0; i <= count; ++i) {
    const uint32_t level = i == count ? 1 : levels >> i & 1;
    if (level != last) {
      CONF0 = conf0 | (level ? 0 : kInvert);
      UPDATE = 1;
    }
    last = level;
    if (i != count) until(2 * (i + 1));
  }
  finish(halves);
}

int main(void) {
  signature[0] = 0;
#ifdef LP_UART
  REG(0x600B2804) = REG(0x600B2804) | 1u << 26;  // LPPERI's reset of it.
  REG(0x600B2804) = REG(0x600B2804) & ~(1u << 26);
#endif
  // 00: each length, with no parity, even and odd, eight bytes each. 0C: each number of stop bits.
  for (uint32_t length = 0; length < 4; ++length) {
    for (uint32_t parity = 0; parity < 4; ++parity) {
      if (parity == 1) continue;
      configure(kLoop | length << 2 | parity | 1u << 4);
      send("\xA5\x5A\x01\xFF\xFE\x7F\x80\x33", 200);
    }
  }
  for (uint32_t stop = 0; stop < 4; ++stop) {
    configure(kLoop | 3u << 2 | stop << 4);
    send("\xA5\x5A\x01\xFF\xFE\x7F\x80\x33", 200);
  }

  // 10: drawn frames. A good one of 0xA5, then one with a low stop bit, kept and not.
  draw(k8N1, 0x34A, 10, 40);
  draw(k8N1, 0x14A, 10, 40);
  draw(k8N1 | kKeepOut, 0x14A, 10, 40);
  // 13: even parity: good, wrong, wrong and not kept, and wrong with a low stop bit.
  draw(k8E1, 0x54A, 11, 40);
  draw(k8E1, 0x74A, 11, 40);
  draw(k8E1 | kKeepOut, 0x74A, 11, 40);
  draw(k8E1, 0x34A, 11, 40);
  // 17: a low stop bit and straight on with a good frame, then two stop bits of which the
  // second is low.
  draw(k8N1, 0x14A | 0x34Au << 11 | 1u << 10, 21, 60);
  draw(kLoop | 0x3C, 0x34A, 11, 60);
  // 19: low for a number of bits.
  static const uint8_t lows[] = {1, 9, 10, 11, 12, 20, 30};
  for (unsigned i = 0; i < sizeof lows; ++i) draw(k8N1, 0, lows[i], 100);
  // 20: a low stop bit, and then low for longer.
  draw(k8N1, 0x14A, 30, 100);
  draw(k8E1, 0, 11, 100);

  // 22: breaks after the last byte, and a byte written later, while the bit is still set.
  static const uint8_t breaks[] = {10, 5, 20, 1, 0};
  for (unsigned i = 0; i < sizeof breaks; ++i) {
    configure(k8N1 | kBreak);
    TXBRK = breaks[i];
    update();
    begin();
    write("ab");
    until(82 + 2 * breaks[i]);
    write("c");
    finish(260);
  }
  // 27: nothing to send. 28: no break, but a long idle time. 29: the idle time shortened when more
  // has passed, and then nothing for 1024 bits.
  configure(k8N1 | kBreak);
  begin();
  finish(60);
  configure(k8N1);
  IDLE = 0x100 | 100 << 10;
  update();
  send("ab", 60);
  configure(k8N1 | kBreak);
  IDLE = 0x100 | 100 << 10;
  update();
  begin();
  write("a");
  until(120);
  IDLE = 0x100 | 5 << 10;
  update();
  write("b");
  finish(2400);

  // 2A: hardware flow control. The transmitter obeys CTS, with software's RTS off and then on.
  for (uint32_t i = 0; i < 2; ++i) {
    configure(k8N1 | kFlow | i * kRts);
    send("abc", 100);
  }
  // 2C: RTS off during the first byte, or the second, and on again at 80.
  for (uint32_t at = 10; at <= 30; at += 20) {
    configure(k8N1 | kFlow | kRts);
    begin();
    write("abc");
    until(at);
    CONF0 = k8N1 | kFlow;
    update();
    until(79);
    put(0x20000000 | test, STATUS & 0xE0FFE0FF);
    until(80);
    CONF0 = k8N1 | kFlow | kRts;
    update();
    finish(160);
  }
  // 2E: the receiver's own RTS, off at four bytes, and at none. Then the bytes are read.
  for (uint32_t limit = 0; limit < 5; limit += 4) {
    configure(k8N1 | kFlow);
    HWFC = 1u << 8 | LIMITS(limit, 0);
    update();
    send("abcdefgh", 200);
    begin();
    finish(100);
  }
  // 32: DTR.
  configure(k8N1);
  begin();
  CONF1 = LIMITS(kFar, kFar) | 1u << 20;
  finish(20);

  // 33: software flow control. Forced off, and then on.
  configure(k8N1);
  SWFC0 = 0x1311 | 1u << 17 | 1u << 20;
  update();
  send("abc", 80);
  SWFC0 = 0x1311 | 1u << 17 | 1u << 19;
  update();
  begin();
  finish(80);
  // 35: XON and XOFF sent by hand with bytes waiting, kept in what is received and deleted.
  for (uint32_t delete = 0; delete < 2; ++delete) {
    for (uint32_t bit = 21; bit <= 22; ++bit) {
      const uint32_t on = 0x1311 | 1u << 17 | delete << 18;
      configure(k8N1);
      SWFC0 = on;
      update();
      begin();
      write("ab");
      until(5);
      SWFC0 = on | 1u << bit;
      update();
      finish(120);
      put(0x20000000 | test, SWFC0);
    }
  }
  // 39: whether a stop outlasts the FIFO resets, and what else may still be sent.
  configure(k8N1);
  SWFC0 = 0x1311 | 1u << 17;
  update();
  send("cd", 80);
  begin();
  SWFC0 = 0x1311 | 1u << 17 | 1u << 21;
  update();
  finish(120);
  // 3B: XOFF by itself at five bytes, and XON below two.
  configure(k8N1);
  SWFC1 = LIMITS(2, 5u);
  SWFC0 = 0x1311 | 1u << 17;
  begin();
  update();
  write("abcdefgh");
  finish(280);
  begin();
  finish(280);
  begin();
  finish(280);
  // 3E: the characters as data, with flow control off.
  configure(k8N1);
  send("a\x13\x11z", 100);

  // 3F: command characters: number, idle time before, idle time after, and time between.
  static const struct {
    uint8_t before, after, gap, wait_before, wait_after, wait_between, count, number;
  } commands[] = {
      {20, 20, 11, 60, 60, 0, 3, 3},  {20, 20, 11, 60, 60, 0, 2, 3}, {20, 20, 11, 60, 60, 0, 4, 3},
      {40, 20, 11, 25, 60, 0, 3, 3},  {40, 20, 11, 45, 60, 0, 3, 3}, {20, 40, 11, 60, 25, 0, 3, 3},
      {20, 40, 11, 60, 45, 0, 3, 3},  {20, 20, 11, 60, 60, 8, 3, 3}, {20, 20, 11, 60, 60, 14, 3, 3},
      {20, 20, 30, 60, 60, 14, 3, 3}, {20, 20, 11, 60, 60, 0, 1, 1}, {0, 0, 11, 60, 60, 0, 3, 3},
  };
  for (unsigned i = 0; i < sizeof commands / sizeof commands[0]; ++i) {
    configure(k8N1);
    AT_PRE = commands[i].before;
    AT_POST = commands[i].after;
    AT_GAP = commands[i].gap;
    AT_CHAR = '+' | (uint32_t)commands[i].number << 8;
    update();
    // A byte, idle time, the characters, idle time and another byte.
    begin();
    write("a");
    uint32_t at = 20 + 2u * commands[i].wait_before;
    for (uint32_t n = 0; n < commands[i].count; ++n) {
      until(at);
      write("+");
      at += 20 + 2u * commands[i].wait_between;
    }
    until(at - 2u * commands[i].wait_between + 2u * commands[i].wait_after);
    write("z");
    finish(at + 200);
  }

  // 4B: RS-485, each option, with the pins during the second byte.
  static const uint32_t modes[] = {1,         1 | 8,      1 | 2,           1 | 4,
                                   1 | 2 | 4, 1 | 8 | 16, 1 | 8 | 3u << 6, 1 | 8 | 1u << 5};
  for (unsigned i = 0; i < sizeof modes / sizeof modes[0]; ++i) {
    configure(k8N1);
    RS485 = modes[i];
    update();
    begin();
    write("abcd");
    until(33);
    put(0x20000000 | test, STATUS & 0x6000E000);
    finish(160);
  }
  // 53: errors in RS-485 mode: a low stop bit, wrong parity, and a break.
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t conf0 = i == 1 ? k8E1 : k8N1;
    configure(conf0);
    RS485 = 1 | 8;
    update();
    begin();
    CONF0 = conf0 | kInvert;
    UPDATE = 1;
    until(2);
    if (i != 2) {
      CONF0 = conf0;
      UPDATE = 1;
    }
    until(4);
    CONF0 = conf0 | kInvert;
    UPDATE = 1;
    until(i == 1 ? 20 : 22);
    CONF0 = conf0;
    UPDATE = 1;
    finish(60);
  }
  // 56: the receiver seeing something other than what is sent, for one bit, in RS-485 mode.
  configure(k8N1);
  RS485 = 1 | 8;
  update();
  begin();
  write("a");
  until(11);
  CONF0 = k8N1 | kInvert;
  UPDATE = 1;
  until(13);
  CONF0 = k8N1;
  UPDATE = 1;
  finish(60);

  // 57: a break while bad bytes are not kept.
  draw(k8N1 | kKeepOut, 0, 12, 60);
  // 58: no idle time after a break.
  configure(k8N1 | kBreak);
  IDLE = 0x100;
  update();
  send("ab", 100);
  begin();
  write("c");
  finish(100);
  // 5A: the pins, with each output or input inverted in turn, then software's RTS while the
  // receiver controls it.
  for (uint32_t bit = 16; bit < 20; ++bit) {
    configure(k8N1);
    begin();
    CONF1 = LIMITS(kFar, kFar) | 1u << bit;
    finish(20);
  }
  configure(k8N1 | kRts | kFlow);
  HWFC = 1u << 8;
  update();
  send("a", 60);
  configure(k8N1 | kFlow);
  HWFC = 1u << 8 | LIMITS(4, 0);
  update();
  send("a", 60);
  // 60: XON sent by hand with flow control off, and then with it on, with nothing else to send.
  for (uint32_t on = 0; on < 2; ++on) {
    configure(k8N1);
    SWFC0 = 0x1311 | on << 17;
    update();
    begin();
    SWFC0 = 0x1311 | on << 17 | 1u << 21;
    update();
    finish(60);
  }
  // 62: while stopped by XOFF, whether XON and XOFF themselves can be sent, without
  // XON_XOFF_STILL_SEND and with it.
  for (uint32_t still = 0; still < 2; ++still) {
    const uint32_t on = 0x1311 | 1u << 17 | still << 16;
    configure(k8N1);
    SWFC0 = on;
    update();
    begin();
    write("ab");
    until(5);
    SWFC0 = on | 1u << 22;
    update();
    finish(80);
    begin();
    SWFC0 = on | 1u << 22;
    update();
    finish(80);
    begin();
    SWFC0 = on | 1u << 21;
    update();
    finish(80);
    put(0x20000000 | test, SWFC0);
  }
  configure(k8N1);
#ifdef LP_UART
  REG(0x600B2804) = REG(0x600B2804) | 1u << 26;
  REG(0x600B2804) = REG(0x600B2804) & ~(1u << 26);
#endif
  put(0x7FFFFFFF, 0x600DF00D);
  return 0;
}
