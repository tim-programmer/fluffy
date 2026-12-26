# SPDX-License-Identifier: Apache-2.0
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

if(TARGET fluffy)
  install(TARGETS fluffy RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
if(TARGET fluffy_c OR TARGET fluffy_c_static)
  foreach(lib fluffy_c fluffy_c_static)
    if(TARGET ${lib})
      install(TARGETS ${lib} EXPORT fluffyTargets INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
    endif()
  endforeach()
  install(DIRECTORY include/fluffy DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
  set(config_dir ${CMAKE_INSTALL_LIBDIR}/cmake/fluffy)
  install(EXPORT fluffyTargets NAMESPACE fluffy:: FILE fluffyConfig.cmake DESTINATION ${config_dir})
  write_basic_package_version_file(fluffyConfigVersion.cmake COMPATIBILITY SameMajorVersion)
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/fluffyConfigVersion.cmake DESTINATION ${config_dir})
endif()

set(data ${CMAKE_INSTALL_DATADIR}/fluffy)
install(FILES LICENSE.md README.md DESTINATION ${data})
install(DIRECTORY docs boards examples DESTINATION ${data} USE_SOURCE_PERMISSIONS)
install(FILES tests/c_api_test.c tests/c_api_riscv_test.c tests/riscv_harts.toml DESTINATION ${data}/tests)
install(FILES hw/mcxn947/board.toml DESTINATION ${data}/hw/mcxn947)
install(FILES bench/firmware/mixed.c DESTINATION ${data}/bench/firmware)
install(DIRECTORY hw/captures/ DESTINATION ${data}/hw/captures FILES_MATCHING
        PATTERN "stm32h723-*" PATTERN "esp32c6*")
install(DIRECTORY hw/stm32h723 hw/esp32c6 DESTINATION ${data}/hw USE_SOURCE_PERMISSIONS
        PATTERN __pycache__ EXCLUDE)
install(DIRECTORY tests/firmware/common tests/firmware/freertos tests/firmware/riscv
        DESTINATION ${data}/tests/firmware USE_SOURCE_PERMISSIONS)

set(CPACK_GENERATOR "TGZ;ZIP")
set(CPACK_PACKAGE_FILE_NAME "fluffy-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
set(CPACK_PACKAGE_CHECKSUM SHA256)
include(CPack)
