cmake_minimum_required(VERSION 3.25)
project(fluffy VERSION 0.0.1 LANGUAGES CXX)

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

add_library(fluffy_options INTERFACE)
target_compile_options(fluffy_options INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion
  $<$<BOOL:${FLUFFY_WERROR}>:-Werror>)
if(FLUFFY_SANITIZE)
  target_compile_options(fluffy_options INTERFACE
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  target_link_options(fluffy_options INTERFACE -fsanitize=address,undefined)
endif()

add_library(fluffy_core STATIC src/core/config.cpp src/core/cpu.cpp src/core/thumb.cpp)
target_include_directories(fluffy_core PUBLIC src)
target_link_libraries(fluffy_core PRIVATE fluffy_options)

add_library(fluffy_system STATIC
  src/system/event_queue.cpp src/system/memory.cpp src/system/peripheral.cpp src/system/system.cpp)
target_link_libraries(fluffy_system PUBLIC fluffy_core PRIVATE fluffy_options)

add_library(fluffy_board STATIC src/board/core_control.cpp src/board/generic_board.cpp src/board/uart.cpp)
target_link_libraries(fluffy_board PUBLIC fluffy_system PRIVATE fluffy_options)

add_library(fluffy_host STATIC 
  src/host/elf.cpp src/host/gdb_server.cpp src/host/gdb_session.cpp src/host/semihosting.cpp)
target_link_libraries(fluffy_host PUBLIC fluffy_system PRIVATE fluffy_options)

add_executable(fluffy src/cli/main.cpp)
target_compile_definitions(fluffy PRIVATE FLUFFY_VERSION="${PROJECT_VERSION}")
target_link_libraries(fluffy PRIVATE fluffy_board fluffy_host fluffy_options)

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
