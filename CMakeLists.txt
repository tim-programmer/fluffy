cmake_minimum_required(VERSION 3.25)
project(fluffy VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(FLUFFY_BUILD_FUZZERS "Build the Clang libFuzzer tests" OFF)
# Its callers need GCC's or Clang's sysv_abi attribute on Windows.
set(fluffy_dbt_supported OFF)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$" AND CMAKE_SIZEOF_VOID_P EQUAL 8
    AND (CMAKE_SYSTEM_NAME STREQUAL "Linux" OR (WIN32 AND NOT MSVC)))
  set(fluffy_dbt_supported ON)
endif()
option(FLUFFY_DBT "Translate Cortex-M0+, M4, M33 and RV32 code to the host's (x86-64 Linux, or Windows with MinGW-w64)" ${fluffy_dbt_supported})
option(FLUFFY_DBT_PROFILE "Count translated block shapes and exits (not for timed builds)" OFF)
option(FLUFFY_SANITIZE "Enable address and undefined-behaviour sanitizers" OFF)
option(FLUFFY_WERROR "Treat warnings as errors" OFF)
option(FLUFFY_BUILD_SHARED "Build the shared C library (fluffy_c)" ON)
option(FLUFFY_BUILD_STATIC "Build the static C library (fluffy_c_static)" ON)
option(FLUFFY_BUILD_MODELS "Support dynamically loaded vendor peripheral models" ON)
option(FLUFFY_BUILD_CLI "Build the fluffy command-line tool and GDB server" ${PROJECT_IS_TOP_LEVEL})
option(FLUFFY_BUILD_TESTS "Build Fluffy's test suite" ${PROJECT_IS_TOP_LEVEL})

# Worth about 40% more speed. Applied only to Fluffy's own C++ targets so mixed C/C++
# toolchains (e.g. GCC C + Clang C++) and parent projects do not hit LTO bitcode mismatches.
set(fluffy_ipo OFF)
if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug" AND NOT FLUFFY_BUILD_FUZZERS)
  include(CheckIPOSupported)
  check_ipo_supported(RESULT ipo_supported OUTPUT ipo_output LANGUAGES CXX)
  set(fluffy_ipo ${ipo_supported})
endif()

# The C interface can be built as a shared library, so everything is position-independent.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_library(fluffy_options INTERFACE)
if(NOT WIN32 AND NOT APPLE)
  # Without this, position-independent code is about 7% slower.
  target_compile_options(fluffy_options INTERFACE -fno-semantic-interposition)
endif()
target_compile_options(fluffy_options INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion
  $<$<BOOL:${FLUFFY_WERROR}>:-Werror>)
if(FLUFFY_SANITIZE)
  target_compile_options(fluffy_options INTERFACE
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  target_link_options(fluffy_options INTERFACE -fsanitize=address,undefined)
endif()

add_library(fluffy_core STATIC src/core/config.cpp src/core/cpu.cpp src/core/cpu_v7.cpp
  src/core/cpu_coprocessor.cpp src/core/cpu_fp.cpp src/core/cpu_security.cpp src/core/fpu.cpp
  src/core/thumb.cpp src/core/thumb2.cpp src/core/riscv/decode.cpp src/core/riscv/vendor.cpp
  src/core/riscv/direct.cpp src/core/riscv/hart.cpp src/core/riscv/lp_core.cpp)
if(FLUFFY_SANITIZE AND CMAKE_BUILD_TYPE STREQUAL "Debug")
  # The cores run every instruction of the comparisons, which take minutes each without it.
  # The checks stay.
  target_compile_options(fluffy_core PRIVATE -O1)
endif()
if(FLUFFY_DBT)
  # The profile build writes a map for Linux perf.
  if(NOT fluffy_dbt_supported
      OR (FLUFFY_DBT_PROFILE AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    message(FATAL_ERROR "FLUFFY_DBT requires x86-64 Linux, or x86-64 Windows with MinGW-w64; "
                        "FLUFFY_DBT_PROFILE requires Linux")
  endif()
  target_compile_definitions(fluffy_options INTERFACE FLUFFY_DBT)
  target_compile_definitions(fluffy_core PUBLIC FLUFFY_DBT)
  target_sources(fluffy_core PRIVATE src/core/dbt.cpp src/core/dbt_x64.cpp
                 src/core/riscv/translate.cpp)
  if(FLUFFY_DBT_PROFILE)
    # The static C library compiles the layers' sources again, with fluffy_options' definitions.
    target_compile_definitions(fluffy_options INTERFACE FLUFFY_DBT_PROFILE)
    target_compile_definitions(fluffy_core PUBLIC FLUFFY_DBT_PROFILE)
  endif()
endif()
set_target_properties(fluffy_core PROPERTIES INTERPROCEDURAL_OPTIMIZATION ${fluffy_ipo})
target_include_directories(fluffy_core PUBLIC src)
target_link_libraries(fluffy_core PRIVATE fluffy_options)

add_library(fluffy_system STATIC
  src/system/clocked_master.cpp src/system/event_queue.cpp src/system/memory.cpp src/system/peripheral.cpp src/system/system.cpp)
set_target_properties(fluffy_system PROPERTIES INTERPROCEDURAL_OPTIMIZATION ${fluffy_ipo})
target_link_libraries(fluffy_system PUBLIC fluffy_core PRIVATE fluffy_options)

add_library(fluffy_board STATIC
  src/board/board.cpp src/board/board_spec.cpp src/board/core_control.cpp src/board/esp32c6_clint.cpp src/board/esp32c6_clocks.cpp src/board/esp32c6_interrupts.cpp src/board/esp32c6_lp.cpp src/board/esp32c6_systimer.cpp src/board/esp32c6_uart.cpp src/board/mcxn_cpu_control.cpp src/board/svd.cpp src/board/toml.cpp
  src/board/model.cpp src/board/stm32_dma.cpp src/board/stm32h7_dmamux.cpp
  src/board/stm32h7_usart.cpp src/board/uart.cpp src/board/xml.cpp)
set_target_properties(fluffy_board PROPERTIES INTERPROCEDURAL_OPTIMIZATION ${fluffy_ipo})
target_include_directories(fluffy_board PUBLIC include)
target_compile_definitions(fluffy_board PRIVATE $<$<BOOL:${FLUFFY_BUILD_MODELS}>:FLUFFY_WITH_MODELS>)
target_link_libraries(fluffy_board PUBLIC fluffy_system PRIVATE fluffy_options)
if(FLUFFY_BUILD_MODELS AND NOT WIN32)
  target_link_libraries(fluffy_board PUBLIC ${CMAKE_DL_LIBS})
endif()

if(FLUFFY_BUILD_CLI OR FLUFFY_BUILD_FUZZERS OR (FLUFFY_BUILD_TESTS AND NOT WIN32))
  add_library(fluffy_host STATIC
    src/host/elf.cpp src/host/firmware.cpp src/host/gdb_registers.cpp src/host/gdb_server.cpp
    src/host/gdb_session.cpp src/host/semihosting.cpp src/host/bench.cpp src/host/suite.cpp)
  set_target_properties(fluffy_host PROPERTIES INTERPROCEDURAL_OPTIMIZATION ${fluffy_ipo})
  target_link_libraries(fluffy_host PUBLIC fluffy_board PRIVATE fluffy_options)
endif()

# The C interface: include/fluffy/fluffy.h.
if(FLUFFY_BUILD_SHARED)
  add_library(fluffy_c SHARED src/capi/fluffy.cpp)
  add_library(fluffy::c ALIAS fluffy_c)
  set_target_properties(fluffy_c PROPERTIES OUTPUT_NAME fluffy
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
    INTERPROCEDURAL_OPTIMIZATION ${fluffy_ipo}
    VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR} EXPORT_NAME c)
  target_compile_definitions(fluffy_c PRIVATE FLUFFY_BUILDING)
  target_include_directories(fluffy_c PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
  target_link_libraries(fluffy_c PRIVATE fluffy_board fluffy_options)
  # Only the C functions are exported, not the C++ inside.
  if(NOT APPLE)
    target_link_options(fluffy_c PRIVATE -Wl,--exclude-libs,ALL)
  endif()
endif()

if(FLUFFY_BUILD_STATIC)
  add_library(fluffy_c_static STATIC src/capi/fluffy.cpp)
  add_library(fluffy::c_static ALIAS fluffy_c_static)
  set_target_properties(fluffy_c_static PROPERTIES OUTPUT_NAME fluffy_static EXPORT_NAME c_static)
  target_compile_definitions(fluffy_c_static PUBLIC FLUFFY_STATIC)
  target_include_directories(fluffy_c_static PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
  target_link_libraries(fluffy_c_static PRIVATE "$<BUILD_INTERFACE:fluffy_options>")
  # Ship a self-contained native archive. Compiler-specific LTO objects would
  # require the downstream application to use the same compiler and linker.
  foreach(layer fluffy_core fluffy_system fluffy_board)
    if(fluffy_ipo)
      target_sources(fluffy_c_static PRIVATE $<TARGET_PROPERTY:${layer},SOURCES>)
    else()
      target_sources(fluffy_c_static PRIVATE $<TARGET_OBJECTS:${layer}>)
    endif()
  endforeach()
  target_include_directories(fluffy_c_static PRIVATE src)
  if(FLUFFY_BUILD_MODELS)
    target_compile_definitions(fluffy_c_static PRIVATE FLUFFY_WITH_MODELS)
    target_link_libraries(fluffy_c_static PUBLIC ${CMAKE_DL_LIBS})
  endif()
endif()

if(FLUFFY_BUILD_CLI)
  add_executable(fluffy src/cli/main.cpp)
  set_target_properties(fluffy PROPERTIES INTERPROCEDURAL_OPTIMIZATION ${fluffy_ipo})
  target_compile_definitions(fluffy PRIVATE FLUFFY_VERSION="${PROJECT_VERSION}")
  target_link_libraries(fluffy PRIVATE fluffy_board fluffy_host fluffy_options)
endif()

if(FLUFFY_BUILD_TESTS)
  include(CTest)
  if(BUILD_TESTING)
    add_subdirectory(tests)
  endif()
endif()

if(FLUFFY_BUILD_FUZZERS)
  add_subdirectory(tests/fuzz)
endif()

if(PROJECT_IS_TOP_LEVEL AND NOT FLUFFY_BUILD_FUZZERS)
  include(cmake/package.cmake)
endif()
