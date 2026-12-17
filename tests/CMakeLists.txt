find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(fluffy_tests config_test.cpp)
target_link_libraries(fluffy_tests PRIVATE fluffy_core fluffy_options GTest::gtest_main)
gtest_discover_tests(fluffy_tests)

add_test(NAME cli_version COMMAND fluffy --version)
set_tests_properties(cli_version PROPERTIES
  PASS_REGULAR_EXPRESSION "fluffy ${PROJECT_VERSION}")
add_test(NAME cli_rejects_unknown_option COMMAND fluffy --bogus)
set_tests_properties(cli_rejects_unknown_option PROPERTIES WILL_FAIL TRUE)
