# SPDX-License-Identifier: Apache-2.0
#
# Builds the sample coprocessor as a shared library that Fluffy loads. It needs only Fluffy's
# include directory, so it can be built on its own:
#
#   cmake -S . -B build -D FLUFFY_INCLUDE=<fluffy>/include
#   cmake --build build
#   <fluffy>/build/fluffy run --board build/board.toml <firmware.elf>
cmake_minimum_required(VERSION 3.25)
project(fluffy_sample_coprocessor LANGUAGES C)

set(FLUFFY_INCLUDE "" CACHE PATH "Fluffy's include directory")

add_library(sample_coprocessor MODULE sample.c)
target_include_directories(sample_coprocessor PRIVATE ${FLUFFY_INCLUDE})
set_target_properties(sample_coprocessor PROPERTIES PREFIX "lib" C_STANDARD 11
  C_VISIBILITY_PRESET hidden)
target_compile_options(sample_coprocessor PRIVATE -Wall -Wextra -Werror)

# The board file finds the library next to it.
configure_file(board.toml ${CMAKE_CURRENT_BINARY_DIR}/board.toml COPYONLY)
