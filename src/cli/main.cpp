// SPDX-License-Identifier: Apache-2.0
#include <cstdio>
#include <string_view>

int main(int argc, char** argv) {
  const std::string_view arg = argc == 2 ? argv[1] : "";
  if (arg == "--version") {
    std::puts("fluffy " FLUFFY_VERSION);
    return 0;
  }
  const bool help = arg == "--help";
  std::fputs("usage: fluffy --version | --help\n", help ? stdout : stderr);
  return help ? 0 : 2;
}
