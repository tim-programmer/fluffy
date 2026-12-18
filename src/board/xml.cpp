// SPDX-License-Identifier: Apache-2.0
#include "board/xml.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>

namespace fluffy::xml {

const Element* Element::child(std::string_view child_name) const {
  const auto found = std::find_if(children.begin(), children.end(),
                                  [&](const Element& e) { return e.name == child_name; });
  return found == children.end() ? nullptr : &*found;
}

const std::string* Element::attribute(std::string_view attribute_name) const {
  const auto found = std::find_if(attributes.begin(), attributes.end(),
                                  [&](const auto& a) { return a.first == attribute_name; });
  return found == attributes.end() ? nullptr : &found->second;
}

namespace {

struct Failure {
  Error error;
};

class Parser {
 public:
  explicit Parser(std::string_view text) : text_(text) {}

  Element document() {
    if (text_.starts_with("\xEF\xBB\xBF")) at_ = 3;  // Strip UTF-8 BOM.
    for (;;) {
      skip_space();
      if (starts("<?")) {
        advance(2);
        skip_past("?>");
      } else if (starts("<!--")) {
        advance(4);
        skip_past("-->");
      } else if (starts("<!DOCTYPE")) {
        advance(9);
        skip_past(">");
      } else {
        break;
      }
    }
    if (!starts("<")) fail("expected the root element");
    Element root = element();
    for (;;) {
      skip_space();
      if (at_ >= text_.size()) return root;
      if (starts("<!--")) {
        advance(4);
        skip_past("-->");
      } else if (starts("<?")) {
        advance(2);
        skip_past("?>");
      } else {
        fail("unexpected text after the root element");
      }
    }
  }

 private:
  [[noreturn]] void fail(std::string message) { throw Failure{{line_, std::move(message)}}; }

  [[nodiscard]] bool starts(std::string_view what) const {
    return text_.substr(at_).starts_with(what);
  }

  void advance(std::size_t count) {
    for (std::size_t i = 0; i < count && at_ < text_.size(); ++i) {
      if (text_[at_++] == '\n') ++line_;
    }
  }

  void skip_past(std::string_view end) {
    const std::size_t found = text_.find(end, at_);
    if (found == std::string_view::npos) fail("expected '" + std::string(end) + "'");
    advance(found + end.size() - at_);
  }

  static bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

  void skip_space() {
    while (at_ < text_.size() && space(text_[at_])) advance(1);
  }

  static bool name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '-' || c == '.' || c == ':';
  }

  std::string name() {
    const std::size_t start = at_;
    while (at_ < text_.size() && name_char(text_[at_])) ++at_;
    if (at_ == start) fail("expected a name");
    return std::string(text_.substr(start, at_ - start));
  }

  // Text up to `end`, with references replaced.
  std::string decoded(std::size_t end) {
    std::string out;
    while (at_ < end) {
      const char c = text_[at_];
      if (c != '&') {
        out.push_back(c);
        advance(1);
        continue;
      }
      const std::size_t semicolon = text_.find(';', at_);
      if (semicolon == std::string_view::npos || semicolon > end) fail("unterminated reference");
      const std::string_view ref = text_.substr(at_ + 1, semicolon - at_ - 1);
      if (ref == "lt") {
        out.push_back('<');
      } else if (ref == "gt") {
        out.push_back('>');
      } else if (ref == "amp") {
        out.push_back('&');
      } else if (ref == "quot") {
        out.push_back('"');
      } else if (ref == "apos") {
        out.push_back('\'');
      } else if (ref.starts_with('#')) {
        const bool hex = ref.size() > 1 && (ref[1] == 'x' || ref[1] == 'X');
        const std::string_view digits = ref.substr(hex ? 2 : 1);
        std::uint32_t code = 0;
        const auto [ptr, error] =
            std::from_chars(digits.data(), digits.data() + digits.size(), code, hex ? 16 : 10);
        if (error != std::errc{} || ptr != digits.data() + digits.size() || code == 0 ||
            code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) {
          fail("bad character reference");
        }
        utf8(out, code);
      } else {
        fail("unknown entity '&" + std::string(ref) + ";'");
      }
      advance(semicolon + 1 - at_);
    }
    return out;
  }

  static void utf8(std::string& out, std::uint32_t code) {
    const auto put = [&](std::uint32_t byte) { out.push_back(static_cast<char>(byte)); };
    if (code < 0x80) {
      put(code);
    } else if (code < 0x800) {
      put(0xC0 | (code >> 6));
      put(0x80 | (code & 0x3F));
    } else if (code < 0x10000) {
      put(0xE0 | (code >> 12));
      put(0x80 | ((code >> 6) & 0x3F));
      put(0x80 | (code & 0x3F));
    } else {
      put(0xF0 | (code >> 18));
      put(0x80 | ((code >> 12) & 0x3F));
      put(0x80 | ((code >> 6) & 0x3F));
      put(0x80 | (code & 0x3F));
    }
  }

  Element element() {
    if (++depth_ > 64) fail("elements nested too deeply");
    Element e;
    e.line = line_;
    advance(1);  // '<'
    e.name = name();
    for (;;) {
      skip_space();
      if (starts("/>")) {
        advance(2);
        --depth_;
        return e;
      }
      if (starts(">")) {
        advance(1);
        break;
      }
      std::string attribute = name();
      skip_space();
      if (!starts("=")) fail("expected '=' after an attribute name");
      advance(1);
      skip_space();
      const char quote = at_ < text_.size() ? text_[at_] : '\0';
      if (quote != '"' && quote != '\'') fail("expected a quoted attribute value");
      advance(1);
      const std::size_t end = text_.find(quote, at_);
      if (end == std::string_view::npos) fail("unterminated attribute value");
      std::string value = decoded(end);
      advance(1);
      e.attributes.emplace_back(std::move(attribute), std::move(value));
    }

    std::string text;
    for (;;) {
      if (at_ >= text_.size()) fail("element <" + e.name + "> is not closed");
      if (starts("</")) {
        advance(2);
        if (name() != e.name) fail("expected </" + e.name + ">");
        skip_space();
        if (!starts(">")) fail("expected '>'");
        advance(1);
        break;
      }
      if (starts("<!--")) {
        skip_past("-->");
      } else if (starts("<![CDATA[")) {
        advance(9);
        const std::size_t end = text_.find("]]>", at_);
        if (end == std::string_view::npos) fail("unterminated CDATA");
        text += text_.substr(at_, end - at_);
        advance(end + 3 - at_);
      } else if (starts("<?")) {
        skip_past("?>");
      } else if (starts("<")) {
        e.children.push_back(element());
      } else {
        const std::size_t end = std::min(text_.find('<', at_), text_.size());
        text += decoded(end);
      }
    }
    const auto first = std::find_if_not(text.begin(), text.end(), space);
    const auto last = std::find_if_not(text.rbegin(), text.rend(), space).base();
    if (first < last) e.text.assign(first, last);
    --depth_;
    return e;
  }

  std::string_view text_;
  std::size_t at_ = 0;
  int line_ = 1;
  int depth_ = 0;
};

}  // namespace

std::variant<Element, Error> parse(std::string_view text) {
  try {
    return Parser(text).document();
  } catch (const Failure& failure) {
    return failure.error;
  }
}

}  // namespace fluffy::xml
