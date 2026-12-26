# SPDX-License-Identifier: Apache-2.0
# An independent consumer. Build it against the unpacked installation.
cmake_minimum_required(VERSION 3.25)
project(check_fluffy_package LANGUAGES C CXX)
find_package(fluffy 1 CONFIG REQUIRED)
enable_testing()
foreach(api c c_static)
  add_executable(check_${api} ../c_api_test.c)
  target_link_libraries(check_${api} PRIVATE fluffy::${api})
  add_test(NAME check_${api} COMMAND check_${api}
    ${CMAKE_PREFIX_PATH}/share/fluffy/boards/generic.toml
    ${CMAKE_PREFIX_PATH}/share/fluffy/hw/stm32h723/board-dma.toml)
  add_executable(check_riscv_${api} ../c_api_riscv_test.c)
  target_link_libraries(check_riscv_${api} PRIVATE fluffy::${api})
  add_test(NAME check_riscv_${api} COMMAND check_riscv_${api}
    ${CMAKE_PREFIX_PATH}/share/fluffy/boards/esp32c6.toml
    ${CMAKE_PREFIX_PATH}/share/fluffy/tests/riscv_harts.toml)
endforeach()
