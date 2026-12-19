// SPDX-License-Identifier: Apache-2.0
#include "board/toml.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <limits>

namespace fluffy::toml {

const Value* Value::find(std::string_view key) const {
  const auto* table = std::get_if<Table>(&data);
  if (table == nullptr) return nullptr;
  const auto found =
      std::find_if(table->begin(), table->end(), [&](const Entry& e) { return e.key == key; });
  return found == table->end() ? nullptr : &found->value;
}

const char* Value::type_name() const {
  constexpr const char* kNames[] = {"a boolean", "an integer", "a string", "an array", "a table"};
  return kNames[data.index()];
}

namespace {

struct Failure {
  Error error;
};

class Parser {
 public:
  explicit Parser(std::string_view text) : text_(text) {}

  Value document() {
    Value root{Table{}, 1};
    // Tables defined by a header, which a later header may not define again. Each path records
    // both key segments and array-of-tables indices so [[array]] headers never reset unrelated
    // tables and quoted dotted keys never collide with nested tables.
    using Segment = std::variant<std::string, std::size_t>;
    std::vector<std::vector<Segment>> defined;
    Value* current = &root;
    for (;;) {
      skip_blank_lines();
      if (at_end()) break;
      if (peek() == '[') {
        const bool array = text_.substr(at_).starts_with("[[");
        at_ += array ? 2 : 1;
        skip_spaces();
        const int line = line_;
        const std::vector<std::string> path = key_path();
        skip_spaces();
        expect(array ? "]]" : "]");
        end_of_line();
        current = &root;
        std::vector<Segment> canonical;
        for (std::size_t i = 0; i + 1 < path.size(); ++i) {
          canonical.emplace_back(path[i]);
          Value* next = child(*current, path[i]);
          if (next != nullptr && std::holds_alternative<Array>(next->data)) {
            auto& items = std::get<Array>(next->data);
            if (!items.empty()) canonical.emplace_back(items.size() - 1);
          }
          current = &descend(*current, path[i]);
        }
        canonical.emplace_back(path.back());
        Value* last = child(*current, path.back());
        if (array) {
          if (last == nullptr) last = &add(*current, path.back(), Value{Array{}, line});
          auto* items = std::get_if<Array>(&last->data);
          if (items == nullptr) fail(line, "'" + path.back() + "' is not an array of tables");
          items->push_back(Value{Table{}, line});
          current = &items->back();
        } else {
          if (last == nullptr) last = &add(*current, path.back(), Value{Table{}, line});
          if (!std::holds_alternative<Table>(last->data) ||
              std::find(defined.begin(), defined.end(), canonical) != defined.end()) {
            fail(line, "table '" + path.back() + "' is defined twice");
          }
          defined.push_back(std::move(canonical));
          current = last;
        }
        continue;
      }
      key_value(*current);
      end_of_line();
    }
    return root;
  }

 private:
  [[nodiscard]] bool at_end() const { return at_ >= text_.size(); }
  [[nodiscard]] char peek() const { return at_end() ? '\0' : text_[at_]; }

  [[noreturn]] void fail(int line, std::string message) {
    throw Failure{{line, std::move(message)}};
  }
  [[noreturn]] void fail(std::string message) { fail(line_, std::move(message)); }

  void expect(std::string_view what) {
    if (!text_.substr(at_).starts_with(what)) fail("expected '" + std::string(what) + "'");
    at_ += what.size();
  }

  void skip_spaces() {
    while (peek() == ' ' || peek() == '\t') ++at_;
  }

  void skip_comment() {
    if (peek() != '#') return;
    while (!at_end() && peek() != '\n') ++at_;
  }

  bool newline() {
    if (peek() == '\r' && text_.substr(at_).starts_with("\r\n")) ++at_;
    if (peek() != '\n') return false;
    ++at_;
    ++line_;
    return true;
  }

  void skip_blank_lines() {
    for (;;) {
      skip_spaces();
      skip_comment();
      if (!newline()) return;
    }
  }

  // Spaces, comments and newlines, as allowed inside arrays.
  void skip_all() {
    for (;;) {
      skip_spaces();
      skip_comment();
      if (!newline()) return;
    }
  }

  void end_of_line() {
    skip_spaces();
    skip_comment();
    if (!at_end() && !newline()) fail("unexpected text after the value");
  }

  static bool bare_key_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '-';
  }

  std::string one_key() {
    if (peek() == '"' || peek() == '\'') return string();
    const std::size_t start = at_;
    while (bare_key_char(peek())) ++at_;
    if (at_ == start) fail("expected a key");
    return std::string(text_.substr(start, at_ - start));
  }

  std::vector<std::string> key_path() {
    std::vector<std::string> path{one_key()};
    for (;;) {
      skip_spaces();
      if (peek() != '.') return path;
      ++at_;
      skip_spaces();
      if (path.size() >= 64) fail("key nested too deeply");
      path.push_back(one_key());
    }
  }

  static Value* child(Value& table, std::string_view key) {
    auto& entries = std::get<Table>(table.data);
    const auto found =
        std::find_if(entries.begin(), entries.end(), [&](const Entry& e) { return e.key == key; });
    return found == entries.end() ? nullptr : &found->value;
  }

  static Value& add(Value& table, std::string key, Value value) {
    auto& entries = std::get<Table>(table.data);
    entries.push_back({std::move(key), std::move(value)});
    return entries.back().value;
  }

  // The table at `key`, made if needed. In an array of tables, the last one.
  Value& descend(Value& table, const std::string& key) {
    Value* next = child(table, key);
    if (next == nullptr) return add(table, key, Value{Table{}, line_});
    if (auto* items = std::get_if<Array>(&next->data);
        items != nullptr && !items->empty() && std::holds_alternative<Table>(items->back().data)) {
      return items->back();
    }
    if (!std::holds_alternative<Table>(next->data)) fail("'" + key + "' is not a table");
    return *next;
  }

  void key_value(Value& table) {
    const int line = line_;
    const std::vector<std::string> path = key_path();
    skip_spaces();
    expect("=");
    skip_spaces();
    Value* target = &table;
    for (std::size_t i = 0; i + 1 < path.size(); ++i) target = &descend(*target, path[i]);
    if (child(*target, path.back()) != nullptr) fail(line, "'" + path.back() + "' is set twice");
    add(*target, path.back(), value());
  }

  Value value() {
    const int line = line_;
    const char c = peek();
    if (c == '"' || c == '\'') return {string(), line};
    if (c == '[') return {array(), line};
    if (c == '{') return {inline_table(), line};
    if (text_.substr(at_).starts_with("true")) {
      at_ += 4;
      return {true, line};
    }
    if (text_.substr(at_).starts_with("false")) {
      at_ += 5;
      return {false, line};
    }
    return {integer(), line};
  }

  std::string string() {
    const char quote = peek();
    ++at_;
    std::string result;
    for (;;) {
      if (at_end() || peek() == '\n') fail("unterminated string");
      const char c = text_[at_++];
      if (c == quote) return result;
      if (c != '\\' || quote == '\'') {
        result.push_back(c);
        continue;
      }
      if (at_end()) fail("unterminated string");
      switch (text_[at_++]) {
        case 'n':
          result.push_back('\n');
          break;
        case 't':
          result.push_back('\t');
          break;
        case 'r':
          result.push_back('\r');
          break;
        case '"':
          result.push_back('"');
          break;
        case '\\':
          result.push_back('\\');
          break;
        default:
          fail("unsupported escape in string");
      }
    }
  }

  std::int64_t integer() {
    const std::size_t start = at_;
    bool negative = false;
    if (peek() == '+' || peek() == '-') negative = text_[at_++] == '-';
    int base = 10;
    if (text_.substr(at_).starts_with("0x")) base = 16;
    if (text_.substr(at_).starts_with("0o")) base = 8;
    if (text_.substr(at_).starts_with("0b")) base = 2;
    if (base != 10) at_ += 2;
    std::string digits;
    while (!at_end() && (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_')) {
      if (peek() != '_') digits.push_back(peek());
      ++at_;
    }
    std::uint64_t magnitude = 0;
    const auto [end, error] =
        std::from_chars(digits.data(), digits.data() + digits.size(), magnitude, base);
    if (digits.empty() || error != std::errc{} || end != digits.data() + digits.size() ||
        magnitude > std::uint64_t{std::numeric_limits<std::int64_t>::max()}) {
      at_ = start;
      fail("expected a value");
    }
    const auto value = static_cast<std::int64_t>(magnitude);
    return negative ? -value : value;
  }

  Array array() {
    if (++depth_ > 64) fail("nested too deeply");
    ++at_;
    Array items;
    for (;;) {
      skip_all();
      if (peek() == ']') {
        ++at_;
        --depth_;
        return items;
      }
      items.push_back(value());
      skip_all();
      if (peek() == ',') {
        ++at_;
      } else if (peek() != ']') {
        fail("expected ',' or ']' in an array");
      }
    }
  }

  Table inline_table() {
    if (++depth_ > 64) fail("nested too deeply");
    ++at_;
    Value table{Table{}, line_};
    skip_spaces();
    if (peek() == '}') {
      ++at_;
      --depth_;
      return {};
    }
    for (;;) {
      skip_spaces();
      key_value(table);
      skip_spaces();
      if (peek() == '}') {
        ++at_;
        --depth_;
        return std::get<Table>(std::move(table.data));
      }
      expect(",");
    }
  }

  std::string_view text_;
  std::size_t at_ = 0;
  int line_ = 1;
  int depth_ = 0;
};

}  // namespace

std::variant<Value, Error> parse(std::string_view text) {
  try {
    return Parser(text).document();
  } catch (const Failure& failure) {
    return failure.error;
  }
}

}  // namespace fluffy::toml
