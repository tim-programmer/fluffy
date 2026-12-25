// SPDX-License-Identifier: Apache-2.0
#include "board/esp32c6_clocks.hpp"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "system/system.hpp"

namespace fluffy::esp32c6 {
namespace {

constexpr std::uint32_t kClockOn = 1U << 0;
constexpr std::uint32_t kInReset = 1U << 1;
constexpr std::uint32_t kFunctionClockOn = 1U << 22;
constexpr std::uint32_t kForce120 = 1U << 16;

// The registers that are not modelled, which hold what is written: names, reset values and
// writable bits as in Espressif's SVD file.
struct Held {
  const char* name;
  std::uint32_t offset;
  std::uint32_t reset;
  std::uint32_t writable;
};
constexpr Held kHeld[] = {
    {"UART1_CONF", 0x00C, 0x00000001, 0x00000003},
    {"UART1_SCLK_CONF", 0x010, 0x00700000, 0x007FFFFF},
    {"UART1_PD_CTRL", 0x014, 0x00000002, 0x00000006},
    {"MSPI_CONF", 0x018, 0x00000005, 0x00000007},
    {"MSPI_CLK_CONF", 0x01C, 0x00000300, 0x0000FFFF},
    {"I2C0_CONF", 0x020, 0x00000001, 0x00000003},
    {"I2C_SCLK_CONF", 0x024, 0x00400000, 0x005FFFFF},
    {"UHCI_CONF", 0x028, 0x00000001, 0x00000003},
    {"RMT_CONF", 0x02C, 0x00000001, 0x00000003},
    {"RMT_SCLK_CONF", 0x030, 0x00501000, 0x007FFFFF},
    {"LEDC_CONF", 0x034, 0x00000001, 0x00000003},
    {"LEDC_SCLK_CONF", 0x038, 0x00400000, 0x00700000},
    {"TIMERGROUP0_CONF", 0x03C, 0x00000001, 0x00000003},
    {"TIMERGROUP0_TIMER_CLK_CONF", 0x040, 0x00400000, 0x00700000},
    {"TIMERGROUP0_WDT_CLK_CONF", 0x044, 0x00400000, 0x00700000},
    {"TIMERGROUP1_CONF", 0x048, 0x00000001, 0x00000003},
    {"TIMERGROUP1_TIMER_CLK_CONF", 0x04C, 0x00400000, 0x00700000},
    {"TIMERGROUP1_WDT_CLK_CONF", 0x050, 0x00400000, 0x00700000},
    {"TWAI0_CONF", 0x05C, 0x00000001, 0x00000003},
    {"TWAI0_FUNC_CLK_CONF", 0x060, 0x00400000, 0x00500000},
    {"TWAI1_CONF", 0x064, 0x00000001, 0x00000003},
    {"TWAI1_FUNC_CLK_CONF", 0x068, 0x00400000, 0x00500000},
    {"I2S_CONF", 0x06C, 0x00000001, 0x00000003},
    {"I2S_TX_CLKM_CONF", 0x070, 0x00402000, 0x007FF000},
    {"I2S_TX_CLKM_DIV_CONF", 0x074, 0x00000200, 0x0FFFFFFF},
    {"I2S_RX_CLKM_CONF", 0x078, 0x00402000, 0x00FFF000},
    {"I2S_RX_CLKM_DIV_CONF", 0x07C, 0x00000200, 0x0FFFFFFF},
    {"SARADC_CONF", 0x080, 0x00000005, 0x0000000F},
    {"SARADC_CLKM_CONF", 0x084, 0x00404000, 0x007FFFFF},
    {"TSENS_CLK_CONF", 0x088, 0x00400000, 0x00D00000},
    {"USB_DEVICE_CONF", 0x08C, 0x00000001, 0x00000003},
    {"PCNT_CONF", 0x094, 0x00000001, 0x00000003},
    {"ETM_CONF", 0x098, 0x00000001, 0x00000003},
    {"PWM_CONF", 0x09C, 0x00000001, 0x00000003},
    {"PWM_CLK_CONF", 0x0A0, 0x00404000, 0x007FF000},
    {"PARL_IO_CONF", 0x0A4, 0x00000001, 0x00000003},
    {"PARL_CLK_RX_CONF", 0x0A8, 0x00040000, 0x000FFFFF},
    {"PARL_CLK_TX_CONF", 0x0AC, 0x00040000, 0x000FFFFF},
    {"SDIO_SLAVE_CONF", 0x0B0, 0x00000001, 0x00000003},
    {"PVT_MONITOR_CONF", 0x0B4, 0x0000001D, 0x0000001F},
    {"PVT_MONITOR_FUNC_CLK_CONF", 0x0B8, 0x00400000, 0x0050000F},
    {"GDMA_CONF", 0x0BC, 0x00000001, 0x00000003},
    {"SPI2_CONF", 0x0C0, 0x00000001, 0x00000003},
    {"SPI2_CLKM_CONF", 0x0C4, 0x00400000, 0x00700000},
    {"AES_CONF", 0x0C8, 0x00000001, 0x00000003},
    {"SHA_CONF", 0x0CC, 0x00000001, 0x00000003},
    {"RSA_CONF", 0x0D0, 0x00000001, 0x00000003},
    {"RSA_PD_CTRL", 0x0D4, 0x00000002, 0x00000007},
    {"ECC_CONF", 0x0D8, 0x00000001, 0x00000003},
    {"ECC_PD_CTRL", 0x0DC, 0x00000002, 0x00000007},
    {"DS_CONF", 0x0E0, 0x00000001, 0x00000003},
    {"HMAC_CONF", 0x0E4, 0x00000001, 0x00000003},
    {"IOMUX_CONF", 0x0E8, 0x00000001, 0x00000003},
    {"IOMUX_CLK_CONF", 0x0EC, 0x00700000, 0x00700000},
    {"MEM_MONITOR_CONF", 0x0F0, 0x00000001, 0x00000003},
    {"REGDMA_CONF", 0x0F4, 0x00000000, 0x00000003},
    {"RETENTION_CONF", 0x0F8, 0x00000000, 0x00000003},
    {"TRACE_CONF", 0x0FC, 0x00000001, 0x00000003},
    {"ASSIST_CONF", 0x100, 0x00000001, 0x00000003},
    {"CACHE_CONF", 0x104, 0x00000001, 0x00000003},
    {"MODEM_APB_CONF", 0x108, 0x00000001, 0x00000003},
    {"TIMEOUT_CONF", 0x10C, 0x00000000, 0x00000006},
    {"CPU_WAITI_CONF", 0x114, 0x0000000D, 0x000000F8},
    {"CTRL_CLK_OUT_EN", 0x12C, 0x000007FF, 0x000007FF},
    {"SRAM_POWER_CONF", 0x138, 0x0000700F, 0x001FFFFF},
    {"RESET_EVENT_BYPASS", 0xFF0, 0x00000002, 0x00000003},
    {"FPGA_DEBUG", 0xFF4, 0xFFFFFFFF, 0xFFFFFFFF},
    {"CLOCK_GATE", 0xFF8, 0x00000000, 0x00000001},
    {"DATE", 0xFFC, 0x02206150, 0x0FFFFFFF},
};

}  // namespace

std::uint64_t Clock::now() const { return base_ + (system_.now() - since_) * period_; }

void Clock::set_cpu_period(std::uint64_t period) {
  if (period == period_) return;
  base_ = now();
  since_ = system_.now();
  period_ = period;
  std::erase_if(deadlines_, [](const Deadline& d) { return !d.event->pending(); });
  for (const Deadline& deadline : deadlines_) place(deadline);
  if (on_cpu_period) on_cpu_period();
}

void Clock::schedule(Event& event, std::uint64_t time) {
  const auto found = std::find_if(deadlines_.begin(), deadlines_.end(),
                                  [&](const Deadline& d) { return d.event == &event; });
  if (found == deadlines_.end()) {
    deadlines_.push_back({&event, time});
  } else {
    found->time = time;
  }
  place({&event, time});
}

void Clock::place(const Deadline& deadline) {
  const std::uint64_t at = now();
  const std::uint64_t left = deadline.time > at ? deadline.time - at : 0;
  system_.schedule(*deadline.event, (left + period_ - 1) / period_);
}

Pcr::Pcr(Clock& clock, std::uint32_t wait_states) : Peripheral(wait_states), clock_(clock) {
  add_module("UART0", 0x00, uart0);
  uart_clock_ = &add_register(
      {.name = "UART0_SCLK_CONF", .offset = 0x04, .reset = 0x0070'0000, .fields = {{.width = 23}}});
  uart_clock_->on_write([this](std::uint32_t, std::uint32_t) { update_devices(); });
  add_register({.name = "UART0_PD_CTRL", .offset = 0x08, .reset = 2, .fields = {{1, 2}}});
  add_module("SYSTIMER", 0x54, timer);
  timer_clock_ = &add_register({.name = "SYSTIMER_FUNC_CLK_CONF",
                                .offset = 0x58,
                                .reset = kFunctionClockOn,
                                .fields = {{20, 1}, {22, 1}}});
  timer_clock_->on_write([this](std::uint32_t, std::uint32_t) { update_devices(); });
  add_module("INTMTX", 0x90, matrix);
  source_ = &add_register(
      {.name = "SYSCLK_CONF", .offset = 0x110, .reset = 0x2801'0200, .fields = {{16, 2}}});
  cpu_ = &add_register(
      {.name = "CPU_FREQ_CONF", .offset = 0x118, .reset = 0x100, .fields = {{0, 17}}});
  bus_ = &add_register(
      {.name = "AHB_FREQ_CONF", .offset = 0x11C, .reset = 0x300, .fields = {{0, 16}}});
  for (Register* reg : {source_, cpu_, bus_}) {
    reg->on_write([this](std::uint32_t, std::uint32_t) { update_cpu(); });
  }
  add_register({.name = "APB_FREQ_CONF", .offset = 0x120, .fields = {{0, 16}}});
  add_register({.name = "SYSCLK_FREQ_QUERY_0",
                .offset = 0x124,
                .reset = 0x1'E014,
                .fields = {{.width = 32, .access = FieldAccess::ReadOnly}}});
  add_register({.name = "PLL_DIV_CLK_EN", .offset = 0x128, .reset = 0x7F, .fields = {{0, 7}}});
  add_register({.name = "CTRL_TICK_CONF", .offset = 0x130, .reset = 0x1'0727, .fields = {{0, 18}}});
  add_register({.name = "CTRL_32K_CONF", .offset = 0x134, .fields = {{0, 2}}});
  for (const Held& held : kHeld) {
    std::vector<Field> fields;
    for (unsigned bit = 0; bit < 32; ++bit) {
      const bool writable = (held.writable >> bit & 1) != 0;
      fields.push_back(
          {.lsb = bit, .access = writable ? FieldAccess::ReadWrite : FieldAccess::ReadOnly});
    }
    add_register({.name = held.name,
                  .offset = held.offset,
                  .reset = held.reset,
                  .fields = std::move(fields)});
  }
}

// While its bus clock is off or it is held in reset, a device's registers read as zero and ignore
// writes. The chip gives whatever was last on the bus.
void Pcr::add_module(const std::string& name, std::uint32_t offset, Module& module) {
  Register& conf = add_register(
      {.name = name + "_CONF", .offset = offset, .reset = kClockOn, .fields = {{0, 2}}});
  conf.on_write([&conf, &module](std::uint32_t, std::uint32_t previous) {
    if (module.device == nullptr) return;
    const std::uint32_t now = conf.value();
    if ((now & kInReset) != 0 && (previous & kInReset) == 0) module.reset();
    module.device->set_silent((now & (kClockOn | kInReset)) != kClockOn);
  });
}

void Pcr::on_reset() {
  for (const Module* module : {&uart0, &timer, &matrix}) {
    if (module->device != nullptr) module->device->set_silent(false);
  }
  update_cpu();
  update_devices();
}

void Pcr::update_cpu() {
  const std::uint32_t source = source_->value() >> 16 & 3;
  if (source == 1) {
    const std::uint32_t divider = cpu_->value() >> 8 & 0xFF;
    const std::uint64_t mhz = (cpu_->value() & kForce120) != 0 ? 120
                              : divider == 1                   ? 80
                              : divider == 3                   ? 40
                                                               : 160;
    clock_.set_cpu_period(Clock::kMhz / mhz);
    return;
  }
  // The crystal, or the oscillator. The CPU cannot be slower than the bus.
  const std::uint32_t divider = cpu_->value() & 0xFF;
  const bool divides = (divider == 1 || divider == 3) && (bus_->value() & 0xFF) >= divider;
  clock_.set_cpu_period(Clock::kMhz / (source == 2 ? 20 : 40) * (divides ? divider + 1 : 1));
}

void Pcr::update_devices() {
  const std::uint32_t uart = uart_clock_->value();
  Clock::Period period{.numerator = 0};
  const std::uint32_t source = uart >> 20 & 3;
  if (source != 0 && (uart & kFunctionClockOn) != 0) {
    // The divider is a whole number, plus a fraction of at most 1.
    const std::uint64_t whole = (uart >> 12 & 0xFF) + 1;
    const std::uint64_t over = (uart >> 6 & 0x3F) == 0 ? 64 : uart >> 6 & 0x3F;
    const std::uint64_t part = std::min<std::uint64_t>(uart & 0x3F, over);
    const std::uint64_t mhz = source == 1 ? 80 : source == 2 ? 20 : 40;
    period = {.numerator = Clock::kMhz / mhz * (whole * over + part), .denominator = over};
  }
  const bool timer_runs = (timer_clock_->value() & kFunctionClockOn) != 0;
  if (period != clock_.uart0) {
    clock_.uart0 = period;
    if (uart0.clock_changed) uart0.clock_changed();
  }
  if (timer_runs != clock_.timer_runs) {
    clock_.timer_runs = timer_runs;
    if (timer.clock_changed) timer.clock_changed();
  }
}

}  // namespace fluffy::esp32c6
