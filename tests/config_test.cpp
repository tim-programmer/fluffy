// SPDX-License-Identifier: Apache-2.0
#include "core/config.hpp"

#include <gtest/gtest.h>

#include <utility>

namespace fluffy {
namespace {

TEST(CoreConfig, AcceptsRp2040Core) {
  EXPECT_EQ(validate({.type = CoreType::CortexM0Plus, .mpu = true}), "");
}

TEST(CoreConfig, AcceptsM4WithFpu) {
  EXPECT_EQ(validate({.type = CoreType::CortexM4, .mpu = true, .fpu = true, .dsp = true}), "");
}

TEST(CoreConfig, M7Options) {
  CoreConfig c{.type = CoreType::CortexM7, .mpu = true, .fpu = true, .dsp = true};
  c.irq_count = 240;
  EXPECT_EQ(validate(c), "");
  c.irq_count = 241;
  EXPECT_NE(validate(c), "");
  EXPECT_NE(validate({.type = CoreType::CortexM7}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM7, .dsp = true, .bitband = true}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM7, .dsp = true, .trustzone = true}), "");
}

TEST(CoreConfig, OnlyM7HasSixteenRegions) {
  EXPECT_EQ(validate({.type = CoreType::CortexM7, .mpu = true, .dsp = true, .mpu_regions = 16}),
            "");
  EXPECT_NE(validate({.type = CoreType::CortexM7, .mpu = true, .dsp = true, .mpu_regions = 12}),
            "");
  EXPECT_NE(validate({.type = CoreType::CortexM7, .dsp = true, .mpu_regions = 16}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM4, .mpu = true, .dsp = true, .mpu_regions = 16}),
            "");
}

TEST(CoreConfig, OnlyM7HasCaches) {
  CoreConfig c{.type = CoreType::CortexM7, .dsp = true};
  for (const std::uint32_t size : {0U, 0x1000U, 0x2000U, 0x4000U, 0x8000U, 0x1'0000U}) {
    c.instruction_cache = c.data_cache = size;
    EXPECT_EQ(validate(c), "") << size;
  }
  for (const std::uint32_t size : {1U, 0x800U, 0x3000U, 0x2'0000U}) {
    c.instruction_cache = size;
    c.data_cache = 0;
    EXPECT_NE(validate(c), "") << size;
    std::swap(c.instruction_cache, c.data_cache);
    EXPECT_NE(validate(c), "") << size;
  }
  EXPECT_NE(validate({.type = CoreType::CortexM4, .dsp = true, .data_cache = 0x1000}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM33, .instruction_cache = 0x1000}), "");
}

TEST(CoreConfig, AcceptsFullAndMinimalM33) {
  EXPECT_EQ(validate({.type = CoreType::CortexM33,
                      .mpu = true,
                      .fpu = true,
                      .dsp = true,
                      .trustzone = true,
                      .coprocessors = 0x19,
                      .custom_instructions = 0x10}),
            "");
  EXPECT_EQ(validate({.type = CoreType::CortexM33}), "");
}

TEST(CoreConfig, RejectsOptionsTheCoreCannotHave) {
  EXPECT_NE(validate({.type = CoreType::CortexM0Plus, .fpu = true}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM0Plus, .dsp = true}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM4}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM4, .dsp = true, .trustzone = true}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM4, .dsp = true, .coprocessors = 1}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM4, .dsp = true, .custom_instructions = 1}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM33, .coprocessors = 1, .custom_instructions = 2}),
            "");
  EXPECT_NE(validate({.type = CoreType::CortexM33, .slow_multiplier = true}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM33, .io_port_size = 0x1000}), "");
}

TEST(CoreConfig, PriorityBits) {
  EXPECT_EQ(priority_bits({.type = CoreType::CortexM0Plus}), 2U);
  EXPECT_EQ(priority_bits({.type = CoreType::CortexM4, .dsp = true}), 4U);
  EXPECT_EQ(priority_bits({.type = CoreType::CortexM4, .dsp = true, .priority_bits = 3}), 3U);
  EXPECT_EQ(validate({.type = CoreType::CortexM0Plus, .priority_bits = 2}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM0Plus, .priority_bits = 3}), "");
  EXPECT_EQ(validate({.type = CoreType::CortexM4, .dsp = true, .priority_bits = 8}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM4, .dsp = true, .priority_bits = 2}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM33, .priority_bits = 9}), "");
}

TEST(CoreConfig, BitBandingIsForM4) {
  EXPECT_EQ(validate({.type = CoreType::CortexM4, .dsp = true, .bitband = true}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM0Plus, .bitband = true}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM33, .bitband = true}), "");
}

}  // namespace
}  // namespace fluffy
