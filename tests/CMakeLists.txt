find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(fluffy_tests
  config_test.cpp cpu_test.cpp elf_test.cpp gdb_test.cpp peripheral_test.cpp system_test.cpp)
target_link_libraries(fluffy_tests PRIVATE fluffy_board fluffy_host fluffy_options GTest::gtest_main)

# Firmware tests need the Arm GNU toolchain and are left out without it.
find_program(ARM_GCC arm-none-eabi-gcc)
if(ARM_GCC)
  set(common ${CMAKE_CURRENT_SOURCE_DIR}/firmware/common)
  add_custom_target(test_firmware)
  # Builds an image for the generic board and checks its exit code. Further arguments go to
  # fluffy run.
  function(add_firmware source exit_code)
    cmake_path(GET source STEM name)
    set(elf ${CMAKE_CURRENT_BINARY_DIR}/${name}.elf)
    add_custom_command(OUTPUT ${elf}
      COMMAND ${ARM_GCC} -mcpu=cortex-m0plus -O2 -g -Wall -Werror -masm-syntax-unified --specs=rdimon.specs
              -nostartfiles -T ${common}/generic.ld -Wl,--no-warn-rwx-segments
              -o ${elf} ${common}/startup.S ${source}
              ${crt_files}
      DEPENDS ${source} ${common}/startup.S ${common}/generic.ld VERBATIM)
    add_custom_target(firmware_${name} DEPENDS ${elf})
    add_dependencies(test_firmware firmware_${name})
    add_test(NAME firmware_${name} COMMAND ${CMAKE_COMMAND}
      -D COMMAND=$<TARGET_FILE:fluffy> -D ELF=${elf} -D EXPECTED=${exit_code} "-D OPTIONS=${ARGN}"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/run_firmware.cmake)
  endfunction()
  foreach(file rdimon-crt0.o crti.o crtbegin.o crtend.o crtn.o)
    execute_process(COMMAND ${ARM_GCC} -mcpu=cortex-m0plus -print-file-name=${file}
      OUTPUT_VARIABLE path OUTPUT_STRIP_TRAILING_WHITESPACE)
    list(APPEND crt_files ${path})
  endforeach()

  add_firmware(${CMAKE_CURRENT_SOURCE_DIR}/firmware/hello.c 42)
  # Output through newlib and semihosting. The exit code is checked above.
  add_test(NAME firmware_hello_prints COMMAND fluffy run ${CMAKE_CURRENT_BINARY_DIR}/hello.elf)
  set_tests_properties(firmware_hello_prints PROPERTIES
    PASS_REGULAR_EXPRESSION "^hello from fluffy: -8/76923077/ok/3.143\n$")
  add_firmware(${CMAKE_CURRENT_SOURCE_DIR}/firmware/exceptions.c 0)
  add_firmware(${CMAKE_CURRENT_SOURCE_DIR}/firmware/cores.c 0 --cores 3)
  add_firmware(${PROJECT_SOURCE_DIR}/bench/firmware/mixed.c 0)

  # Prints the speed of the emulator. Use an optimised build.
  add_custom_target(bench
    COMMAND fluffy run --stats ${CMAKE_CURRENT_BINARY_DIR}/mixed.elf
    DEPENDS firmware_mixed USES_TERMINAL VERBATIM)

  set(minimal ${CMAKE_CURRENT_BINARY_DIR}/minimal.elf)
  add_custom_command(OUTPUT ${minimal}
    COMMAND ${ARM_GCC} -mcpu=cortex-m0plus -nostdlib -Wl,-Ttext=0,-e,reset
            -o ${minimal} ${CMAKE_CURRENT_SOURCE_DIR}/firmware/minimal.S
    DEPENDS firmware/minimal.S VERBATIM)
  add_custom_target(firmware_minimal DEPENDS ${minimal})
  add_dependencies(test_firmware firmware_minimal)

  # Programs that have also run on real boards.
  set(hw ${PROJECT_SOURCE_DIR}/hw)
  function(add_hw_program name program)
    set(elf ${CMAKE_CURRENT_BINARY_DIR}/${name}.elf)
    file(GLOB sources CONFIGURE_DEPENDS ${hw}/${program}/*.[cS] ${hw}/common/*.h)
    add_custom_command(OUTPUT ${elf}
      COMMAND ${CMAKE_COMMAND} -E env ARM_GCC=${ARM_GCC} ${hw}/build.sh ${program} ${elf} ${ARGN}
      DEPENDS ${sources} ${hw}/build.sh ${hw}/common/ram.ld VERBATIM)
    add_custom_target(firmware_${name} DEPENDS ${elf})
    add_dependencies(test_firmware firmware_${name})
  endfunction()
  foreach(seed 1 2 3)
    add_hw_program(compare${seed} compare -DSEED=${seed})
  endforeach()
  foreach(seed 2 3 4)
    add_hw_program(dual${seed} dual -DSEED=${seed})
  endforeach()
  add_hw_program(timing timing)
  target_sources(fluffy_tests PRIVATE compare_test.cpp)
  add_dependencies(fluffy_tests test_firmware)
  target_compile_definitions(fluffy_tests PRIVATE
    FLUFFY_TEST_FIRMWARE="${CMAKE_CURRENT_BINARY_DIR}"
    FLUFFY_CAPTURES="${PROJECT_SOURCE_DIR}/hw/captures")
  if(FLUFFY_SANITIZE)
    target_compile_definitions(fluffy_tests PRIVATE FLUFFY_SANITIZE=1)
  endif()
else()
  message(STATUS "arm-none-eabi-gcc not found: firmware tests are disabled")
endif()

gtest_discover_tests(fluffy_tests PROPERTIES TIMEOUT 300)

add_test(NAME cli_version COMMAND fluffy --version)
set_tests_properties(cli_version PROPERTIES
  PASS_REGULAR_EXPRESSION "fluffy ${PROJECT_VERSION}")
add_test(NAME cli_rejects_unknown_option COMMAND fluffy --bogus)
set_tests_properties(cli_rejects_unknown_option PROPERTIES WILL_FAIL TRUE)
