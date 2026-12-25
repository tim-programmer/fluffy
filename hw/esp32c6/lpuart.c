// SPDX-License-Identifier: Apache-2.0
// The probe for the ESP32-C6's LP UART: its registers, clocks, FIFOs, interrupts to either CPU, and
// how it wakes the LP core. line.c, built with `lpline`, has frames and flow control. The
// transmitter is looped back to the receiver inside the chip, so no pin matters. lpuart_core.c is
// the LP core's half. It writes (tag, value) pairs to `signature`, and ends at `done`, as the CPU
// probe does.
//
// Tags:
//   0x50pp_00oo  register oo: pp = 0 after a reset of the module, 1 after ones and 2 after zeros
//   are
//                written, 3 in reset, 4 with its bus clock off, 5 and 6 what is left of a write in
//                reset and with the clock off, and 7 the receiver with nothing on its pin
//   0x51         the time of 100 bits, in units of 50 system timer ticks, and the clocks' bits
//   0x52         one byte, and the receive threshold; 0x53 the transmit threshold
//   0x54         overflow; 0x55 the receive timeout; 0x56 FIFO resets; 0x57 the HP CPU's interrupt
//   0x58mm_nnff  wake mode mm, setting nn
//   0x60, 0x61   the LP core's interrupt, and WFI
//   0x62mm_000f  the LP core woken in mode mm
//   0x7FFF_FFFF  0x600DF00D, the end
#include "lpuart.h"

#include "lp_host.h"

#define LPPERI(offset) REG(0x600B2800u + (offset))
#define kUartBit (1u << 26)  // In LPPERI's CLK_EN and RESET_EN.
#define MEM_CTRL LPPERI(0x1C)
#define LP_CLK_CONF REG(0x600B0400u)
#define LP_CLK_LPPERI REG(0x600B0428u)
#define kSeen (kRxFull | kTxEmpty | kOverflow | kTimeout | kTxDone)
#define kLoopback (1u << 12)
#define kInvert (1u << 16)
#define kRxReset (1u << 22)
#define kTxReset (1u << 23)
#define kConf0 0x0010001Cu
#define kFrame 200u  // Ten bits of 25 clocks at 20 MHz, in system timer ticks.
#define kSource 16u
#define MATRIX(source) REG(0x60010000u + 4u * (source))
#define MATRIX_STATUS REG(0x60010134u)

static void wait(uint32_t ticks) {
  const uint32_t start = now();
  while (now() - start < ticks) {
  }
}

// 0 if it did not finish, as with no clock.
static uint32_t update(void) {
  UPDATE = 1;
  const uint32_t start = now();
  while (UPDATE & 1) {
    if (now() - start > 1600) return 0;
  }
  return 1;
}

static void reset_module(void) {
  LPPERI(0x04) = LPPERI(0x04) | kUartBit;
  wait(16);
  LPPERI(0x04) = LPPERI(0x04) & ~kUartBit;
  wait(16);
}

static void quiesce(void) {
  INT_ENA = 0;
  CLKDIV = 25;
  CONF1 = LIMITS(12, 12);
  TOUT_CONF = 10 << 2;
  CONF0 = kConf0 | kLoopback;  // First, as the pin may be low, which is a break.
  update();
  wait(8 * kFrame);
  CONF0 = kConf0 | kLoopback | kRxReset | kTxReset;
  update();
  CONF0 = kConf0 | kLoopback;
  update();
  wait(4 * kFrame);
  INT_CLR = 0xFFFFFFFF;
}

static const uint8_t offsets[] = {0x04, 0x08, 0x0C, 0x10, 0x14, 0x18, 0x20, 0x24, 0x28, 0x2C,
                                  0x30, 0x34, 0x38, 0x3C, 0x40, 0x44, 0x48, 0x4C, 0x50, 0x54,
                                  0x58, 0x5C, 0x60, 0x64, 0x68, 0x6C, 0x70, 0x74, 0x78, 0x7C,
                                  0x80, 0x84, 0x88, 0x8C, 0x90, 0x94, 0x98, 0x9C};

static void registers(void) {
  reset_module();
  for (uint32_t i = 0; i < sizeof offsets; ++i) put(0x50000000 | offsets[i], UART(offsets[i]));
  // The pin, which nothing holds, reads low without its input buffer: a break, once it is applied?
  put(0x50070000, update());
  wait(40 * 1000);
  put(0x50070001, INT_RAW);
  put(0x50070002, received());
  put(0x50070003, STATUS >> 13 & 7);
  // Not those that act: the interrupts' and CONF0, whose break and resets would.
  for (uint32_t i = 0; i < sizeof offsets; ++i) {
    const uint32_t offset = offsets[i];
    if (offset == 0x04 || offset == 0x10 || offset == 0x20 || offset == 0x98) continue;
    const uint32_t old = UART(offset);
    UART(offset) = 0xFFFFFFFF;
    put(0x50010000 | offset, UART(offset));
    UART(offset) = 0;
    put(0x50020000 | offset, UART(offset));
    UART(offset) = old;
  }
  static const uint8_t few[] = {0x04, 0x14, 0x24, 0x8C};
  reset_module();
  CLKDIV = 100;
  LPPERI(0x04) = LPPERI(0x04) | kUartBit;
  for (uint32_t i = 0; i < sizeof few; ++i) put(0x50030000 | few[i], UART(few[i]));
  CLKDIV = 50;
  LPPERI(0x04) = LPPERI(0x04) & ~kUartBit;
  put(0x50050014, CLKDIV);
  LPPERI(0x00) = LPPERI(0x00) & ~kUartBit;
  for (uint32_t i = 0; i < sizeof few; ++i) put(0x50040000 | few[i], UART(few[i]));
  CLKDIV = 60;
  LPPERI(0x00) = LPPERI(0x00) | kUartBit;
  put(0x50060014, CLKDIV);
  reset_module();
}

static uint32_t hundred_bits(void) {
  const uint32_t from = now();
  for (uint32_t i = 0; i < 10; ++i) FIFO = 0x55;
  while (received() < 10) {
    if (now() - from > 160000) return 0;
  }
  const uint32_t took = now() - from;
  for (uint32_t i = 0; i < 10; ++i) (void)FIFO;
  return took;
}

static void rates(void) {
  const uint32_t clocks = LP_CLK_CONF, select = LP_CLK_LPPERI;
  put(0x510F0000, select);
  // Bit 0 of the setting is the UART's own choice, and bit 1 the other fast clock of the LP domain.
  // Only the crystal's rates are exact, so ticks are given to the nearest 50 of about 8000.
  for (uint32_t how = 0; how < 4; ++how) {
    LP_CLK_CONF = clocks ^ (how & 2) << 1;
    LP_CLK_LPPERI = (select & ~(1u << 31)) | (how & 1) << 31;
    wait_us(100);
    static const uint32_t dividers[] = {100, 200, 100 | 8u << 20};
    for (uint32_t i = 0; i < 3; ++i) {
      quiesce();
      CLKDIV = dividers[i];
      update();
      wait(kFrame);
      put(0x51000000 | how << 16 | i, (hundred_bits() + 25) / 50);
      put(0x51000010 | how << 16 | i, received());
    }
  }
  LP_CLK_CONF = clocks;
  LP_CLK_LPPERI = select;
  // The LP peripherals' divider, bits 3 to 10 of LP_CLK_CONF: whether the UART sees it.
  LP_CLK_CONF = clocks | 1u << 3;
  wait_us(100);
  quiesce();
  CLKDIV = 100;
  update();
  put(0x51040000, (hundred_bits() + 25) / 50);
  LP_CLK_CONF = clocks;
  // CLK_CONF: its divider, choice and enable, which other chips' UARTs have, and then the
  // transmitter's and the receiver's clocks off, bits 24 and 25.
  static const uint32_t confs[] = {0x03701000, 0x03703000, 0x03501000, 0x03301000, 0x03000000};
  for (uint32_t i = 0; i < sizeof confs / sizeof confs[0]; ++i) {
    reset_module();
    UART(0x88) = confs[i];
    quiesce();
    CLKDIV = 100;
    update();
    put(0x51050000 | i, (hundred_bits() + 25) / 50);
  }
  for (uint32_t bit = 24; bit < 26; ++bit) {
    const uint32_t tag = 0x51060000 | bit << 8;
    reset_module();
    quiesce();
    UART(0x88) = 0x03701000 & ~(1u << bit);
    wait(16);
    FIFO = 'x';
    FIFO = 'y';
    wait(6 * kFrame);
    put(tag, received());
    put(tag | 1, waiting());
    put(tag | 2, update());
    UART(0x88) = 0x03701000;
    wait(6 * kFrame);
    put(tag | 3, received());
    put(tag | 4, waiting());
    put(tag | 5, UPDATE);
    FIFO = 'z';
    wait(6 * kFrame);
    put(tag | 6, received());
    put(tag | 7, FIFO);
  }
  reset_module();
  // The memory clock's bit in CONF0.
  quiesce();
  CONF0 = 0x1C | kLoopback;
  update();
  FIFO = 'y';
  wait(4 * kFrame);
  put(0x51070000, received());
  put(0x51070001, FIFO);
  quiesce();
}

static void fifos(void) {
  put(0x52000000, received());
  put(0x52000001, FIFO);
  put(0x52000002, INT_RAW & kSeen);
  FIFO = 0x1A5;
  wait(kFrame / 2);
  put(0x52000003, received());
  wait(2 * kFrame);
  put(0x52000004, received());
  put(0x52000005, INT_RAW & kSeen);
  put(0x52000006, FIFO);
  quiesce();
  CONF1 = LIMITS(4, 12);
  for (uint32_t i = 0; i < 6; ++i) {
    FIFO = 0x40 + i;
    wait(2 * kFrame);
    put(0x52010000 | i, INT_RAW & kRxFull);
    INT_CLR = kRxFull;
    put(0x52010010 | i, INT_RAW & kRxFull);
  }
  for (uint32_t i = 0; i < 6; ++i) {
    put(0x52010020 | i, FIFO);
    INT_CLR = kRxFull;
    put(0x52010030 | i, INT_RAW & kRxFull);
  }
  CONF1 = LIMITS(0, 12);
  wait(20);
  INT_CLR = kRxFull;
  put(0x52010040, INT_RAW & kRxFull);
  // The low three bits of a limit, which its field leaves out.
  CONF1 = LIMITS(0, 12) | 7;
  put(0x52010041, CONF1);
  quiesce();

  static const uint8_t limits[] = {0, 1, 4};
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t tag = 0x53000000 | i << 8;
    CONF1 = LIMITS(12, (uint32_t)limits[i]);
    wait(20);
    INT_CLR = kTxEmpty;
    put(tag, INT_RAW & kTxEmpty);
    for (uint32_t k = 0; k < 10; ++k) FIFO = k;
    INT_CLR = kTxEmpty | kTxDone;
    put(tag | 1, INT_RAW & (kTxEmpty | kTxDone));
    while ((INT_RAW & kTxEmpty) == 0) {
    }
    put(tag | 2, waiting());
    wait(12 * kFrame);
    put(tag | 4, INT_RAW & (kTxEmpty | kTxDone));
    INT_CLR = kTxEmpty | kTxDone;
    put(tag | 5, INT_RAW & (kTxEmpty | kTxDone));
    quiesce();
  }
}

static void runs(uint32_t tag) {
  uint32_t at = 0, first = 0, length = 0;
  while (received()) {
    const uint32_t byte = FIFO;
    if (length != 0 && byte != first + length) {
      put(tag | (at - length), first | length << 8);
      length = 0;
    }
    if (length++ == 0) first = byte;
    if (++at == 64) break;
  }
  put(tag | (at - length), first | length << 8);
}

static void overflow(void) {
  for (uint32_t i = 1; i <= 28; ++i) {
    FIFO = i;
    wait(3 * kFrame / 2);
    if (i >= 14 && i <= 23) {
      put(0x54000000 | i, received());
      put(0x54000100 | i, INT_RAW & (kRxFull | kOverflow));
      INT_CLR = kOverflow;
      put(0x54000200 | i, INT_RAW & kOverflow);
      put(0x54000300 | i, UART(0x6C));
    }
  }
  runs(0x54010000);
  for (uint32_t i = 0; i < 24; ++i) {
    FIFO = 0xC0 + i;
    wait(3 * kFrame / 2);
    put(0x54020000 | i, FIFO);
    put(0x54020100 | i, received());
  }
  quiesce();
  // Written faster than it can send. How many are waiting, and what comes out.
  CONF1 = LIMITS(12, 12);
  for (uint32_t i = 0; i < 40; ++i) FIFO = i;
  put(0x54030000, waiting());
  uint32_t count = 0;
  uint32_t last = 0;
  for (const uint32_t start = now(); now() - start < 30 * kFrame;) {
    if (received()) last = FIFO, ++count;
  }
  put(0x54030001, count);
  put(0x54030002, last);
  put(0x54030003, waiting());
  quiesce();
}

static void timeouts(void) {
  TOUT_CONF = 1 | 20 << 2;
  update();
  wait(20 * kFrame);
  put(0x55000000, INT_RAW & kTimeout);
  FIFO = 0x31;
  while (received() == 0) {
  }
  const uint32_t start = now();
  while ((INT_RAW & kTimeout) == 0) {
  }
  put(0x55000001, (now() - start + 10) / 20);
  INT_CLR = kTimeout;
  put(0x55000002, INT_RAW & kTimeout);
  wait(20 * kFrame);
  put(0x55000003, INT_RAW & kTimeout);
  (void)FIFO;
  wait(kFrame / 2);
  INT_CLR = kTimeout;
  put(0x55000004, INT_RAW & kTimeout);
  quiesce();

  for (uint32_t i = 0; i < 5; ++i) FIFO = i;
  wait(8 * kFrame);
  put(0x56000000, received());
  CONF0 = kConf0 | kLoopback | kRxReset;
  put(0x56000001, received());
  update();
  put(0x56000002, received());
  put(0x56000003, UART(0x68));
  put(0x56000004, UART(0x6C));
  CONF0 = kConf0 | kLoopback | kTxReset;
  update();
  put(0x56000005, UART(0x68));
  put(0x56000006, UART(0x6C));
  quiesce();
}

static void hp_interrupt(void) {
  MATRIX(kSource) = 5;
  REG(0x600C5000) = 1u << 5;
  REG(0x600C5004) = 0;
  REG(0x600C500C + 4 * 5) = 1;
  __asm__ volatile("csrw mie, %0" ::"r"(1u << 5));
  CONF1 = LIMITS(3, 0);
  INT_CLR = 0xFFFFFFFF;
  INT_ENA = kRxFull;
  wait(20);
  put(0x57000000, MATRIX_STATUS);
  for (uint32_t i = 0; i < 3; ++i) FIFO = i;
  __asm__ volatile("wfi");  // MIE is clear, so it goes on here.
  uint32_t mip;
  __asm__ volatile("csrr %0, mip" : "=r"(mip));
  put(0x57000001, mip);
  put(0x57000002, MATRIX_STATUS);
  put(0x57000003, received());
  while (received()) (void)FIFO;
  wait(20);
  put(0x57000004, MATRIX_STATUS);  // It stays until it is cleared.
  INT_CLR = kRxFull;
  wait(20);
  put(0x57000005, MATRIX_STATUS);
  __asm__ volatile("csrw mie, zero");
  MATRIX(kSource) = 0;
  REG(0x600C5000) = 0;
  quiesce();
}

// The wake conditions. Each sets a bit of INT_RAW, LPPERI's flag, both or neither.
static void wake_state(uint32_t tag) {
  put(tag, (INT_RAW & kWakeup) | (MEM_CTRL & 3) | received() << 8);
}
static void clear_wake(void) {
  INT_CLR = 0xFFFFFFFF;
  MEM_CTRL = MEM_CTRL | 1;
  wait(16);
}
// Off and on again forgets a condition that was met.
static void rearm(void) {
  const uint32_t enable = MEM_CTRL & 1u << 29;
  MEM_CTRL = MEM_CTRL & ~(1u << 29);
  wait(100);
  INT_CLR = 0xFFFFFFFF;
  MEM_CTRL = MEM_CTRL | enable;
  wait(100);
}
// GPIO4, the receiver's pin, as an input held by its weak pull-up or pull-down.
#define PAD REG(0x600B2058u)
#define PAD_MUX REG(0x600B1028u)
static void pin(uint32_t level) {
  PAD = 1u << 12 | 1u << 9 | (level ? 1u << 8 : 1u << 7);
  wait(160);
}
static void set_wake(uint32_t mode, uint32_t edges, uint32_t bytes, uint32_t number, uint32_t mask,
                     uint32_t enable) {
  MEM_CTRL = (MEM_CTRL & ~(1u << 29)) | enable << 29;
  MEM_CTRL = MEM_CTRL & ~(1u << 29);
  SLEEP2 = edges | bytes << 13 | number << 18 | mask << 21 | mode << 26;
  update();
  wait(100);
  INT_CLR = 0xFFFFFFFF;
  MEM_CTRL = MEM_CTRL | enable << 29;
  wait(100);
}

static void wake_modes(void) {
  put(0x58FF0000, MEM_CTRL);
  // 0: rising edges of the pin. Those of the loopback, and RXD_INV's, are counted by themselves.
  const uint32_t pad = PAD, mux = PAD_MUX;
  PAD_MUX = mux | 1u << 4;
  static const uint8_t edges[] = {0, 1, 2, 5};
  for (uint32_t i = 0; i < sizeof edges; ++i) {
    for (uint32_t how = 0; how < 4; ++how) {
      const uint32_t tag = 0x58000000 | i << 8 | how << 12;
      quiesce();
      pin(how != 1);
      if (how != 0) CONF0 = kConf0, update();
      wait(4 * kFrame);
      set_wake(0, edges[i], 1, 5, 0, how != 3);
      put(tag, INT_RAW & kWakeup);
      uint32_t first = 0;
      for (uint32_t n = 1; n <= 12; ++n) {
        if (how == 0) {
          FIFO = 0xFF;
          wait(2 * kFrame);
        } else if (how == 1) {
          CONF0 = kConf0 | 1u << 15;
          update();
          wait(100);
          CONF0 = kConf0;
          update();
          wait(100);
        } else {
          pin(0);
          pin(1);
        }
        if (first == 0 && (INT_RAW & kWakeup) != 0) first = n;
      }
      put(tag | 1, first);
      put(tag | 2, STATUS & 0x8000);
      INT_CLR = kWakeup;
      wait(100);
      put(tag | 3, INT_RAW & kWakeup);
      rearm();
      put(tag | 4, INT_RAW & kWakeup);
      if (how == 2) {
        // Whether the count starts again: this many more edges, and then with half before a rearm.
        for (uint32_t part = 0; part < 2; ++part) {
          rearm();
          if (part == 1) pin(0), pin(1), rearm();
          uint32_t n = 0;
          while ((INT_RAW & kWakeup) == 0 && n < 12) pin(0), pin(1), ++n;
          put(tag | (5 + part), n);
        }
      }
      quiesce();
    }
  }
  PAD = pad;
  PAD_MUX = mux;
  // 1: bytes received.
  for (uint32_t bytes = 0; bytes < 4; ++bytes) {
    quiesce();
    set_wake(1, 240, bytes, 5, 0, 1);
    const uint32_t tag = 0x58010000 | bytes << 8;
    wake_state(tag);
    for (uint32_t n = 1; n <= 5; ++n) {
      FIFO = 0xFF;
      wait(2 * kFrame);
      wake_state(tag | n);
    }
    clear_wake();
    wake_state(tag | 6);
    rearm();
    wake_state(tag | 8);  // With the bytes still there.
    while (received()) (void)FIFO;
    clear_wake();
    wake_state(tag | 7);
    rearm();
    wake_state(tag | 9);
    FIFO = 0xFF;
    wait(2 * kFrame);
    wake_state(tag | 10);
  }
  // 2: a start bit, looked at in its frame too.
  quiesce();
  set_wake(2, 240, 1, 5, 0, 1);
  wake_state(0x58020000);
  FIFO = 0xFF;
  wait(kFrame / 2);
  wake_state(0x58020001);
  wait(2 * kFrame);
  wake_state(0x58020002);
  clear_wake();
  wake_state(0x58020003);
  rearm();
  wake_state(0x58020004);
  // 3: characters, one more than the number says, those of the mask not compared.
  static const struct {
    uint8_t number, mask;
    char text[9];
  } words[] = {
      {4, 0, "wakeu"}, {4, 0, "xwakeu"}, {4, 0, "wakex"},  {4, 0, "wawakeu"},  {4, 16, "wakex"},
      {4, 1, "xakeu"}, {4, 4, "waxeu"},  {3, 0, "wake"},   {3, 0, "akeu"},     {2, 0, "waku"},
      {1, 0, "wawa"},  {0, 0, "xwxw"},   {5, 0, "wakeuw"}, {4, 0, "wakwakeu"}, {4, 0, "wwakeu"},
      {4, 8, "wakxu"}, {4, 3, "xxkeu"},  {7, 0, "wakeuw"},
  };
  for (uint32_t i = 0; i < sizeof words / sizeof words[0]; ++i) {
    quiesce();
    SLEEP1 = 'w';
    SLEEP0 = 'a' | 'k' << 8 | 'e' << 16 | (uint32_t)'u' << 24;
    set_wake(3, 240, 1, words[i].number, words[i].mask, 1);
    uint32_t seen = 0;
    for (uint32_t n = 0; words[i].text[n] != 0; ++n) {
      FIFO = (uint8_t)words[i].text[n];
      wait(3 * kFrame / 2);
      if ((INT_RAW & kWakeup) != 0) seen |= 1u << n;
    }
    put(0x58030000 | i, seen);
    wake_state(0x58030100 | i);
  }
  // What is received while a mode waits for something else, and with the enable off.
  for (uint32_t mode = 0; mode < 4; ++mode) {
    for (uint32_t enable = 0; enable < 2; ++enable) {
      quiesce();
      set_wake(mode, 240, 12, 4, 0, enable);
      for (uint32_t i = 0; i < 3; ++i) FIFO = 'a' + i;
      wait(5 * kFrame);
      put(0x58040000 | mode << 8 | enable << 4, received() << 24 | (INT_RAW & 0xFFFFF));
      rearm();
      MEM_CTRL = MEM_CTRL & ~(1u << 29);
      FIFO = 'd';
      wait(3 * kFrame);
      put(0x58040001 | mode << 8 | enable << 4, received());
    }
  }
  quiesce();
  set_wake(0, 240, 1, 5, 0, 0);
}

static void end_stage(uint32_t us) {
  const uint32_t start = now();
  while (MAIL->done == 0 && now() - start < 16 * us) {
  }
  const uint32_t how = MAIL->done;
  LP_CPU_PWR1 = SLEEP_REQUEST;
  wait_us(50);
  if (how != 1) put(0x7FFF0000 | MAIL->stage, how << 16 | MAIL->step);
  for (uint32_t i = 0; i < MAIL->count; ++i) put(MAIL->pairs[2 * i], MAIL->pairs[2 * i + 1]);
}

static void lp_stages(void) {
  quiesce();
  start_stage(kUartInterrupt);
  end_stage(5000);
  quiesce();
  start_stage(kUartWfi);
  const uint32_t start = now();
  while (MAIL->step != 1 && now() - start < 16000) {
  }
  for (uint32_t i = 0; i < 4; ++i) {
    wait_us(200);
    FIFO = 'p' + i;
  }
  end_stage(2000);
  // Woken by the UART alone, from sleep with a reset.
  for (uint32_t mode = 0; mode < 4; ++mode) {
    const uint32_t tag = 0x62000000 | mode << 16;
    quiesce();
    SLEEP1 = 'w';
    SLEEP0 = 'a' | 'k' << 8 | 'e' << 16 | (uint32_t)'u' << 24;
    set_wake(mode, 0, 2, 4, 0, 1);
    PMU(0x178) = 0xFFFFFFFF;
    MAIL->stage = kUartWake;
    MAIL->boots = MAIL->done = MAIL->count = 0;
    LP_CPU_PWR0 = LP_CPU_PWR0 | 3u << 29;
    LP_CPU_PWR1 = 1u << 1;
    wait_us(200);
    put(tag, MAIL->boots);
    static const char text[] = "wakeu";
    for (uint32_t i = 0; i < 5; ++i) {
      FIFO = (uint8_t)text[i];
      wait_us(100);
      put(tag | (1 + i), MAIL->boots != 0);
    }
    put(tag | 6, MAIL->boots > 1);  // Again and again.
    put(tag | 7, PMU(0x16C));
    INT_CLR = kWakeup;
    wait_us(100);
    uint32_t boots = MAIL->boots;
    wait_us(200);
    put(tag | 8, MAIL->boots != boots);  // After the UART's own bit is cleared, and
    MEM_CTRL = MEM_CTRL | 1;
    wait_us(100);
    boots = MAIL->boots;
    wait_us(200);
    put(tag | 9, MAIL->boots != boots);  // LPPERI's flag, and
    MEM_CTRL = MEM_CTRL & ~(1u << 29);
    wait_us(100);
    INT_CLR = kWakeup;
    wait_us(100);
    boots = MAIL->boots;
    wait_us(200);
    put(tag | 10, MAIL->boots != boots);  // its enable.
    put(tag | 11, INT_RAW & kWakeup);
    LP_CPU_PWR1 = SLEEP_REQUEST;
    wait_us(100);
  }
}

int main(void) {
  signature[0] = 0;
  const uint32_t memory = MEM_CTRL;
  registers();
  rates();
  quiesce();
  fifos();
  overflow();
  timeouts();
  hp_interrupt();
  wake_modes();
  load();
  allow(0);
  PMU(0x178) = 0xFFFFFFFF;
  lp_stages();
  put_back();
  MEM_CTRL = memory;
  reset_module();
  put(0x7FFFFFFF, 0x600DF00D);
  return 0;
}
