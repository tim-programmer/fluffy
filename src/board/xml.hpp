// SPDX-License-Identifier: Apache-2.0
//
// Enough XML for SVD files: elements, attributes, text, comments, CDATA, the five named
// entities and numeric character references. Namespaces, DTDs and encodings other than
// UTF-8 are not handled.
#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace fluffy::xml {

struct Element {
  std::string name;
  std::vector<std::pair<std::string, std::string>> attributes;
  std::vector<Element> children;
  std::string text;  // All text directly inside, with surrounding white space trimmed.
  int line = 0;

  [[nodiscard]] const Element* child(std::string_view child_name) const;
  [[nodiscard]] const std::string* attribute(std::string_view attribute_name) const;
};

struct Error {
  int line;
  std::string message;
};

// The root element of a document.
[[nodiscard]] std::variant<Element, Error> parse(std::string_view text);

}  // namespace fluffy::xml
