# SPDX-License-Identifier: Apache-2.0
#
# Builds the TICKER model as a shared library that Fluffy loads. It needs only Fluffy's
# include directory and the fluffy program, so it can be built on its own:
#
#   cmake -S . -B build -D FLUFFY_INCLUDE=<fluffy>/include -D FLUFFY_PROGRAM=<fluffy>/build/fluffy
#   cmake --build build
#   <fluffy>/build/fluffy run --board build/board.toml <firmware.elf>
cmake_minimum_required(VERSION 3.25)
project(fluffy_ticker LANGUAGES C)

set(FLUFFY_INCLUDE "" CACHE PATH "Fluffy's include directory")
set(FLUFFY_PROGRAM "" CACHE FILEPATH "The fluffy program, which turns the SVD file into C")

set(header ${CMAKE_CURRENT_BINARY_DIR}/ticker_registers.h)
add_custom_command(OUTPUT ${header}
  COMMAND ${FLUFFY_PROGRAM} svd ${CMAKE_CURRENT_SOURCE_DIR}/ticker.svd TICKER -o ${header}
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/ticker.svd ${FLUFFY_PROGRAM} VERBATIM)

add_library(ticker MODULE ticker.c ${header})
target_include_directories(ticker PRIVATE ${FLUFFY_INCLUDE} ${CMAKE_CURRENT_BINARY_DIR})
set_target_properties(ticker PROPERTIES PREFIX "lib" C_STANDARD 11 C_VISIBILITY_PRESET hidden)
target_compile_options(ticker PRIVATE -Wall -Wextra -Werror)

# The board file finds the library next to it.
configure_file(board.toml ${CMAKE_CURRENT_BINARY_DIR}/board.toml COPYONLY)
