// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>

namespace fluffy {

struct SuiteOptions {
  std::string suite;
  std::string junit;
  std::string trace;
  std::string coverage;
  std::string profile;
  unsigned hz = 0;
};

int run_suite(const SuiteOptions& options);

}  // namespace fluffy
