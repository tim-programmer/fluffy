cmake_minimum_required(VERSION 3.25)
project(fluffy VERSION 0.0.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(FLUFFY_SANITIZE "Enable address and undefined-behaviour sanitizers" OFF)
option(FLUFFY_WERROR "Treat warnings as errors" OFF)

# Worth about 40% more speed.
if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
  include(CheckIPOSupported)
  check_ipo_supported(RESULT ipo_supported OUTPUT ipo_output LANGUAGES CXX)
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ${ipo_supported})
endif()

# The C interface is a shared library, so everything is built for one.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_library(fluffy_options INTERFACE)
target_compile_options(fluffy_options INTERFACE
  # Without this, position-independent code is about 7% slower.
  -fno-semantic-interposition
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion
  $<$<BOOL:${FLUFFY_WERROR}>:-Werror>)
if(FLUFFY_SANITIZE)
  target_compile_options(fluffy_options INTERFACE
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  target_link_options(fluffy_options INTERFACE -fsanitize=address,undefined)
endif()

add_library(fluffy_core STATIC src/core/config.cpp src/core/cpu.cpp src/core/cpu_v7.cpp
  src/core/cpu_coprocessor.cpp src/core/cpu_fp.cpp src/core/cpu_security.cpp src/core/fpu.cpp
  src/core/thumb.cpp src/core/thumb2.cpp)
target_include_directories(fluffy_core PUBLIC src)
target_link_libraries(fluffy_core PRIVATE fluffy_options)

add_library(fluffy_system STATIC
  src/system/event_queue.cpp src/system/memory.cpp src/system/peripheral.cpp src/system/system.cpp)
target_link_libraries(fluffy_system PUBLIC fluffy_core PRIVATE fluffy_options)

add_library(fluffy_board STATIC
  src/board/board.cpp src/board/board_spec.cpp src/board/core_control.cpp src/board/mcxn_cpu_control.cpp src/board/svd.cpp src/board/toml.cpp
  src/board/model.cpp src/board/uart.cpp src/board/xml.cpp)
target_include_directories(fluffy_board PUBLIC include)
target_link_libraries(fluffy_board PUBLIC fluffy_system ${CMAKE_DL_LIBS} PRIVATE fluffy_options)

add_library(fluffy_host STATIC 
  src/host/elf.cpp src/host/gdb_server.cpp src/host/gdb_session.cpp src/host/semihosting.cpp)
target_link_libraries(fluffy_host PUBLIC fluffy_system PRIVATE fluffy_options)

# The C interface: include/fluffy/fluffy.h.
add_library(fluffy_c SHARED src/capi/fluffy.cpp)
set_target_properties(fluffy_c PROPERTIES OUTPUT_NAME fluffy
  CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
  VERSION ${PROJECT_VERSION} SOVERSION 0)
target_compile_definitions(fluffy_c PRIVATE FLUFFY_BUILDING)
target_include_directories(fluffy_c PUBLIC include)
target_link_libraries(fluffy_c PRIVATE fluffy_board fluffy_options)
# Only the C functions are exported, not the C++ inside.
target_link_options(fluffy_c PRIVATE -Wl,--exclude-libs,ALL)

add_executable(fluffy src/cli/main.cpp)
target_compile_definitions(fluffy PRIVATE FLUFFY_VERSION="${PROJECT_VERSION}")
target_link_libraries(fluffy PRIVATE fluffy_board fluffy_host fluffy_options)

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
