// SPDX-License-Identifier: Apache-2.0
//
// A coprocessor that is a C function, as fluffy/coprocessor.h describes: for vendor models and
// for the C interface.
#pragma once

#include <fluffy/coprocessor.h>

#include "core/coprocessor.hpp"

namespace fluffy {

class CallbackCoprocessor final : public Coprocessor {
 public:
  CallbackCoprocessor(fluffy_coprocessor_fn handler, void* user)
      : handler_(handler), user_(user) {}

  bool execute(CoprocessorCall& call) override {
    fluffy_coprocessor_call out{
        .size = sizeof(fluffy_coprocessor_call),
        .kind = static_cast<std::uint32_t>(call.kind),
        .coprocessor = call.number,
        .flags = (call.two ? FLUFFY_CP_TWO : 0U) | (call.dual ? FLUFFY_CP_DUAL : 0U) |
                 (call.to_flags ? FLUFFY_CP_TO_FLAGS : 0U) |
                 (call.secure ? FLUFFY_CP_SECURE : 0U) |
                 (call.privileged ? FLUFFY_CP_PRIVILEGED : 0U),
        .opc1 = call.opc1,
        .opc2 = call.opc2,
        .crd = call.crd,
        .crn = call.crn,
        .crm = call.crm,
        .imm = call.imm,
        .d = call.d,
        .n = call.n,
        .m = call.m,
        .stall = 0,
    };
    if (handler_(user_, &out) != 0) return false;
    call.d = out.d;
    call.stall = out.stall;
    return true;
  }

 private:
  fluffy_coprocessor_fn handler_;
  void* user_;
};

}  // namespace fluffy
