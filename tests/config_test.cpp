// SPDX-License-Identifier: Apache-2.0
#include "core/config.hpp"

#include <gtest/gtest.h>

namespace fluffy {
namespace {

TEST(CoreConfig, AcceptsRp2040Core) {
  EXPECT_EQ(validate({.type = CoreType::CortexM0Plus, .mpu = true}), "");
}

TEST(CoreConfig, AcceptsM4WithFpu) {
  EXPECT_EQ(validate({.type = CoreType::CortexM4, .mpu = true, .fpu = true, .dsp = true}), "");
}

TEST(CoreConfig, AcceptsFullAndMinimalM33) {
  EXPECT_EQ(validate({.type = CoreType::CortexM33,
                      .mpu = true,
                      .fpu = true,
                      .dsp = true,
                      .trustzone = true,
                      .coprocessors = true,
                      .custom_instructions = true}),
            "");
  EXPECT_EQ(validate({.type = CoreType::CortexM33}), "");
}

TEST(CoreConfig, RejectsOptionsTheCoreCannotHave) {
  EXPECT_NE(validate({.type = CoreType::CortexM0Plus, .fpu = true}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM0Plus, .dsp = true}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM4}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM4, .dsp = true, .trustzone = true}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM4, .dsp = true, .coprocessors = true}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM4, .dsp = true, .custom_instructions = true}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM33, .slow_multiplier = true}), "");
  EXPECT_NE(validate({.type = CoreType::CortexM33, .io_port_size = 0x1000}), "");
}

}  // namespace
}  // namespace fluffy
