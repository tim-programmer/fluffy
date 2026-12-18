// SPDX-License-Identifier: Apache-2.0
//
// The part of TOML (https://toml.io) that board files use: comments, `key = value`,
// [tables], [[arrays of tables]], dotted keys, strings, integers, booleans, arrays and inline
// tables. Floats and dates are not supported.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace fluffy::toml {

struct Value;

struct Entry;
using Table = std::vector<Entry>;  // In the order written.
using Array = std::vector<Value>;

struct Value {
  std::variant<bool, std::int64_t, std::string, Array, Table> data;
  int line = 0;  // Where it was written, for messages.

  [[nodiscard]] const Value* find(std::string_view key) const;
  [[nodiscard]] const char* type_name() const;
};

struct Entry {
  std::string key;
  Value value;
};

struct Error {
  int line;
  std::string message;
};

// Parses a whole document into its root table.
[[nodiscard]] std::variant<Value, Error> parse(std::string_view text);

}  // namespace fluffy::toml
