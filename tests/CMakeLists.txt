find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(fluffy_tests
  config_test.cpp elf_test.cpp peripheral_test.cpp system_test.cpp)
target_link_libraries(fluffy_tests PRIVATE fluffy_host fluffy_options GTest::gtest_main)

# Firmware tests need the Arm GNU toolchain and are left out without it.
find_program(ARM_GCC arm-none-eabi-gcc)
if(ARM_GCC)
  set(firmware ${CMAKE_CURRENT_BINARY_DIR}/minimal.elf)
  add_custom_command(OUTPUT ${firmware}
    COMMAND ${ARM_GCC} -mcpu=cortex-m0plus -nostdlib -Wl,-Ttext=0,-e,reset
            -o ${firmware} ${CMAKE_CURRENT_SOURCE_DIR}/firmware/minimal.S
    DEPENDS firmware/minimal.S VERBATIM)
  add_custom_target(test_firmware DEPENDS ${firmware})
  add_dependencies(fluffy_tests test_firmware)
  target_compile_definitions(fluffy_tests PRIVATE FLUFFY_TEST_FIRMWARE="${firmware}")
else()
  message(STATUS "arm-none-eabi-gcc not found: firmware tests are disabled")
endif()

gtest_discover_tests(fluffy_tests)

add_test(NAME cli_version COMMAND fluffy --version)
set_tests_properties(cli_version PROPERTIES
  PASS_REGULAR_EXPRESSION "fluffy ${PROJECT_VERSION}")
add_test(NAME cli_rejects_unknown_option COMMAND fluffy --bogus)
set_tests_properties(cli_rejects_unknown_option PROPERTIES WILL_FAIL TRUE)
