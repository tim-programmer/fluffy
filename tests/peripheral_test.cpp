// SPDX-License-Identifier: Apache-2.0
#include "system/peripheral.hpp"

#include <gtest/gtest.h>

#include <stdexcept>

namespace fluffy {
namespace {

class Block final : public Peripheral {
 public:
  Block() : Peripheral(1) {}
  using Peripheral::add_register;

  std::uint32_t read(std::uint32_t offset, AccessSize size = AccessSize::Word) {
    const DeviceResponse r = access({.addr = offset, .size = size});
    EXPECT_FALSE(r.fault);
    EXPECT_EQ(r.wait_states, 1U);
    return r.data;
  }
  void write(std::uint32_t offset, std::uint32_t data, AccessSize size = AccessSize::Word) {
    EXPECT_FALSE(access({.addr = offset, .data = data, .size = size, .write = true}).fault);
  }
  bool faults(const BusRequest& request) { return access(request).fault; }
};

TEST(Peripheral, AppliesEachAccessType) {
  Block block;
  Register& reg = block.add_register({.name = "R",
                                      .reset = 0xA5FF'FF0F,
                                      .fields = {{0, 4, FieldAccess::ReadWrite},
                                                 {4, 4, FieldAccess::ReadOnly},
                                                 {8, 4, FieldAccess::WriteOnly},
                                                 {12, 4, FieldAccess::WriteOneToClear},
                                                 {16, 4, FieldAccess::WriteOneToSet},
                                                 {20, 4, FieldAccess::ReadToClear}}});
  reg.set(0xA5F0'FF0F);
  EXPECT_EQ(block.read(0), 0xA5F0'F00FU);  // Write-only bits read as zero.
  EXPECT_EQ(block.read(0), 0xA500'F00FU);  // Read-to-clear bits are now gone.
  block.write(0, 0x0005'35F2);
  EXPECT_EQ(reg.value(), 0xA505'C502U);
  block.reset();
  EXPECT_EQ(reg.value(), 0xA5FF'FF0FU);
}

TEST(Peripheral, NarrowAccessesTouchOnlyTheirBytes) {
  Block block;
  Register& reg = block.add_register({.name = "R",
                                      .reset = 0xFFFF'0000,
                                      .fields = {{0, 16}, {16, 16, FieldAccess::WriteOneToClear}}});
  block.write(1, 0xAB, AccessSize::Byte);
  EXPECT_EQ(reg.value(), 0xFFFF'AB00U);
  block.write(2, 0x00F0, AccessSize::Half);
  EXPECT_EQ(reg.value(), 0xFF0F'AB00U);
  EXPECT_EQ(block.read(1, AccessSize::Byte), 0xABU);
  EXPECT_EQ(block.read(2, AccessSize::Half), 0xFF0FU);
}

TEST(Peripheral, HandlersSeeTheRightValues) {
  Block block;
  std::uint32_t written = 0;
  std::uint32_t previous = 0;
  block.add_register({.name = "R", .reset = 7})
      .on_read([](std::uint32_t stored) { return stored + 1; })
      .on_write([&](std::uint32_t w, std::uint32_t p) {
        written = w;
        previous = p;
      });
  EXPECT_EQ(block.read(0), 8U);
  block.write(0, 20);
  EXPECT_EQ(written, 20U);
  EXPECT_EQ(previous, 7U);
  EXPECT_EQ(block.read(0), 21U);
}

TEST(Peripheral, FaultsWhereItShould) {
  Block block;
  block.add_register({.name = "BYTE", .offset = 4, .size = AccessSize::Byte});
  block.add_register({.name = "PRIV", .offset = 8, .privileged_only = true});
  block.add_register({.name = "SEC", .offset = 12, .secure_only = true});
  EXPECT_TRUE(block.faults({.addr = 0}));
  EXPECT_TRUE(block.faults({.addr = 4}));
  EXPECT_FALSE(block.faults({.addr = 4, .size = AccessSize::Byte}));
  EXPECT_TRUE(block.faults({.addr = 8, .privileged = false}));
  EXPECT_FALSE(block.faults({.addr = 8}));
  EXPECT_TRUE(block.faults({.addr = 12}));
  EXPECT_FALSE(block.faults({.addr = 12, .secure = true}));
  EXPECT_TRUE(block.faults({.addr = 16}));
}

TEST(Peripheral, UnmodelledRegisters) {
  Block block;
  block.add_register({.name = "R", .offset = 4, .reset = 7});
  const BusRequest read_gap{.addr = 8};
  const BusRequest write_gap{.addr = 0, .data = 0x1234, .write = true};

  DeviceResponse r = block.access(read_gap);  // Faults by default.
  EXPECT_TRUE(r.fault);
  EXPECT_TRUE(r.unmodelled);

  block.set_unmodelled(Unmodelled::Warn);
  r = block.access(write_gap);
  EXPECT_FALSE(r.fault);
  EXPECT_TRUE(r.unmodelled);
  EXPECT_EQ(block.access(BusRequest{.addr = 0}).data, 0U);

  block.set_unmodelled(Unmodelled::Storage, 0x10);
  r = block.access(write_gap);
  EXPECT_FALSE(r.fault);
  EXPECT_FALSE(r.unmodelled);
  EXPECT_EQ(block.read(0), 0x1234U);
  EXPECT_EQ(block.read(1, AccessSize::Byte), 0x12U);
  EXPECT_EQ(block.read(4), 7U);                               // The register still works.
  EXPECT_TRUE(block.access(BusRequest{.addr = 0x10}).fault);  // Beyond the storage.
  block.reset();
  EXPECT_EQ(block.read(0), 0U);
}

TEST(Peripheral, RejectsMalformedRegisters) {
  Block block;
  block.add_register({.name = "A", .offset = 4});
  EXPECT_THROW(block.add_register({.name = "B", .offset = 6, .size = AccessSize::Half}),
               std::invalid_argument);
  EXPECT_THROW(block.add_register({.name = "C", .offset = 2}), std::invalid_argument);
  EXPECT_THROW(block.add_register({.name = "D", .offset = 8, .fields = {{30, 3}}}),
               std::invalid_argument);
  EXPECT_THROW(block.add_register({.name = "E", .offset = 8, .fields = {{0, 2}, {1, 2}}}),
               std::invalid_argument);
  EXPECT_THROW(
      block.add_register({.name = "F", .offset = 8, .reset = 256, .size = AccessSize::Byte}),
      std::invalid_argument);
}

TEST(Peripheral, WideAccessStartingInGapAndCrossingRegisterFaults) {
  Block block;
  block.add_register({.name = "HALF", .offset = 2, .size = AccessSize::Half});
  block.set_unmodelled(Unmodelled::Storage, 0x10);
  const DeviceResponse r = block.access(BusRequest{.addr = 0, .size = AccessSize::Word});
  EXPECT_TRUE(r.fault);
  EXPECT_FALSE(r.unmodelled);
}

}  // namespace
}  // namespace fluffy
