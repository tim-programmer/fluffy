# The unit and firmware tests need the fluffy program and its host library, which a build of
# the C interface alone (such as the MinGW-w64 job) leaves out. Where they are built, GoogleTest
# is required, so that the tests cannot quietly disappear.
if(TARGET fluffy_host AND TARGET fluffy)
find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(fluffy_tests
  board_test.cpp clocked_master_test.cpp config_test.cpp cpu_test.cpp dma_test.cpp elf_test.cpp fpu_test.cpp gdb_test.cpp hooks_test.cpp
  peripheral_test.cpp riscv_direct_test.cpp riscv_lp_test.cpp riscv_test.cpp system_test.cpp)
if(FLUFFY_DBT)
  target_sources(fluffy_tests PRIVATE dbt_test.cpp)
endif()
set_target_properties(fluffy_tests PROPERTIES INTERPROCEDURAL_OPTIMIZATION ${fluffy_ipo})
target_link_libraries(fluffy_tests PRIVATE fluffy_board fluffy_host fluffy_options GTest::gtest_main)
target_compile_definitions(fluffy_tests PRIVATE FLUFFY_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

# Firmware tests need the Arm GNU toolchain and are left out without it.
find_program(ARM_GCC arm-none-eabi-gcc)
if(ARM_GCC)
  set(common ${CMAKE_CURRENT_SOURCE_DIR}/firmware/common)
  add_custom_target(test_firmware)
  # The exact AXI SRAM ELF is also loaded on the STM32H723 by the debugger.
  set(m7_dir ${PROJECT_SOURCE_DIR}/hw/stm32h723)
  function(build_m7_probe name base)
    set(elf ${CMAKE_CURRENT_BINARY_DIR}/${name}.elf)
    add_custom_command(OUTPUT ${elf}
      COMMAND ${ARM_GCC} -mcpu=cortex-m7 -mthumb -g -nostdlib -Wl,--defsym=image_base=${base}
              ${ARGN} -T ${m7_dir}/probe.ld ${m7_dir}/probe.S -o ${elf}
      DEPENDS ${m7_dir}/probe.ld ${m7_dir}/probe.S ${m7_dir}/batch.S ${m7_dir}/split.inc
              ${m7_dir}/context.S ${m7_dir}/integer.S ${m7_dir}/frames.S
              ${m7_dir}/stale.c ${m7_dir}/code.c ${m7_dir}/requests.c ${m7_dir}/results.inc ${m7_dir}/flow.inc ${m7_dir}/pipeline.inc VERBATIM)
    add_custom_target(firmware_${name} DEPENDS ${elf})
    add_dependencies(test_firmware firmware_${name})
  endfunction()
  build_m7_probe(stm32h723 0x24000000)
  build_m7_probe(generic_m7 0)
  build_m7_probe(stm32h723_dfu 0x24008000 -DPROBE_DFU)
  build_m7_probe(stm32h723_integer 0x24008000 -DPROBE_DFU -DPROBE_BATCH ${m7_dir}/integer.S)
  build_m7_probe(stm32h723_context 0x24008000 -DPROBE_DFU -DPROBE_BATCH ${m7_dir}/context.S)
  build_m7_probe(stm32h723_pipeline 0x24008000 -DPROBE_DFU -DPROBE_BATCH
                 -DPROBE_ITCM -DPROBE_DTCM -DPROBE_PIPELINE ${m7_dir}/batch.S)
  build_m7_probe(stm32h723_flow 0x24008000 -DPROBE_DFU -DPROBE_BATCH
                 -DPROBE_ITCM -DPROBE_DTCM -DPROBE_FLOW ${m7_dir}/batch.S)
  set(mixed_probe ${CMAKE_CURRENT_BINARY_DIR}/stm32h723_mixed.elf)
  add_custom_command(OUTPUT ${mixed_probe}
    COMMAND sh ${m7_dir}/build-mixed.sh ${mixed_probe} ${ARM_GCC}
    DEPENDS ${m7_dir}/build-mixed.sh ${m7_dir}/mixed.S ${m7_dir}/mixed.ld
            ${m7_dir}/probe.S ${PROJECT_SOURCE_DIR}/bench/firmware/mixed.c VERBATIM)
  add_custom_target(firmware_stm32h723_mixed DEPENDS ${mixed_probe})
  add_executable(fluffy_h723 ${PROJECT_SOURCE_DIR}/bench/h723.cpp)
  set_target_properties(fluffy_h723 PROPERTIES INTERPROCEDURAL_OPTIMIZATION ${fluffy_ipo})
  target_link_libraries(fluffy_h723 PRIVATE fluffy_board fluffy_host fluffy_options)
  add_dependencies(fluffy_h723 firmware_stm32h723_mixed)
  add_test(NAME stm32h723_mixed COMMAND fluffy_h723 ${m7_dir}/board.toml ${mixed_probe})
  # In AXI SRAM with both caches on. This is the image that was measured, from build-mixed.sh.
  set(captured ${PROJECT_SOURCE_DIR}/hw/captures/stm32h723-mixed-cached)
  add_test(NAME stm32h723_mixed_cached COMMAND fluffy_h723 ${m7_dir}/board.toml ${captured}.elf
    ${captured}.csv)
  # The same with the AXI bus at half the core clock.
  add_test(NAME stm32h723_mixed_cached_half_bus COMMAND fluffy_h723
    ${m7_dir}/board-half-bus.toml ${captured}-half-bus.elf ${captured}-half-bus.csv)
  function(build_m7_timing name source)
    build_m7_probe(stm32h723_${name} 0x24008000 -DPROBE_DFU -DPROBE_BATCH
                   ${ARGN} ${m7_dir}/${source})
    build_m7_probe(stm32h723_${name}_dtcm 0x24008000 -DPROBE_DFU -DPROBE_BATCH
                   -DPROBE_DTCM ${ARGN} ${m7_dir}/${source})
  endfunction()
  # With code, data and stack in AXI SRAM and both caches on.
  foreach(profile batch split frames flow pipeline)
    string(TOUPPER ${profile} define)
    set(source batch.S)
    if(profile STREQUAL frames)
      set(source frames.S)
    endif()
    build_m7_probe(stm32h723_${profile}_cached 0x24008000 -DPROBE_DFU -DPROBE_BATCH
                   -DPROBE_CACHED -DPROBE_${define} ${m7_dir}/${source})
  endforeach()
  build_m7_timing(batch batch.S)
  build_m7_timing(split batch.S -DPROBE_SPLIT)
  build_m7_timing(itcm batch.S -DPROBE_ITCM)
  build_m7_timing(frames frames.S)
  foreach(name stale code requests)
    build_m7_probe(stm32h723_${name} 0x24008000 -DPROBE_DFU -DPROBE_BATCH -Os -ffreestanding -Wall
                   -Wextra -Werror ${m7_dir}/${name}.c)
  endforeach()
  add_test(NAME stm32h723 COMMAND fluffy run --board ${m7_dir}/board.toml
    --max-cycles 100000 ${CMAKE_CURRENT_BINARY_DIR}/stm32h723.elf)
  set(cache_m7 ${CMAKE_CURRENT_BINARY_DIR}/cache_m7.elf)
  add_custom_command(OUTPUT ${cache_m7}
    COMMAND ${ARM_GCC} -mcpu=cortex-m7 -mthumb -O2 -ffreestanding -nostdlib -Wall -Wextra
            -Wl,--no-warn-rwx-segments -Wl,--defsym=image_base=0x24000000 -T ${m7_dir}/probe.ld
            ${CMAKE_CURRENT_SOURCE_DIR}/firmware/cache_m7.c -o ${cache_m7}
    DEPENDS ${m7_dir}/probe.ld ${CMAKE_CURRENT_SOURCE_DIR}/firmware/cache_m7.c VERBATIM)
  add_custom_target(firmware_cache_m7 DEPENDS ${cache_m7})
  add_dependencies(test_firmware firmware_cache_m7)
  add_test(NAME cache_m7 COMMAND fluffy run --board ${m7_dir}/board.toml
    --max-cycles 10000000 ${cache_m7})
  add_test(NAME generic_m7 COMMAND fluffy run --core cortex-m7
    --max-cycles 100000 ${CMAKE_CURRENT_BINARY_DIR}/generic_m7.elf)

  # The C runtime's start files, which differ between the cores.
  set(flags_m0plus -mcpu=cortex-m0plus)
  set(flags_m4 -mcpu=cortex-m4 -mfloat-abi=soft)
  set(flags_m4f -mcpu=cortex-m4 -mfloat-abi=hard -mfpu=fpv4-sp-d16)
  set(flags_m33 -mcpu=cortex-m33 -mfloat-abi=hard -mfpu=fpv5-sp-d16)
  set(flags_m7 -mcpu=cortex-m7 -mfloat-abi=hard -mfpu=fpv5-d16)
  foreach(core m0plus m4 m4f m33 m7)
    foreach(file rdimon-crt0.o crti.o crtbegin.o crtend.o crtn.o)
      execute_process(COMMAND ${ARM_GCC} ${flags_${core}} -print-file-name=${file}
        OUTPUT_VARIABLE path OUTPUT_STRIP_TRAILING_WHITESPACE)
      list(APPEND crt_${core} ${path})
    endforeach()
  endforeach()
  # Builds an image for the generic board with Cortex-<core> (m0plus, m4, or m4f, m7 and m33 with
  # hard floating point), named <name>.elf.
  # Further arguments go to the compiler.
  function(build_firmware core name source)
    set(elf ${CMAKE_CURRENT_BINARY_DIR}/${name}.elf)
    add_custom_command(OUTPUT ${elf}
      COMMAND ${ARM_GCC} ${flags_${core}} -O2 -g -Wall -Werror -masm-syntax-unified
              --specs=rdimon.specs -nostartfiles -T ${common}/generic.ld
              -Wl,--no-warn-rwx-segments ${ARGN} -o ${elf} ${common}/startup.S ${source}
              ${crt_${core}}
      DEPENDS ${source} ${common}/startup.S ${common}/generic.ld ${common}/random_v7m.h
      VERBATIM)
    add_custom_target(firmware_${name} DEPENDS ${elf})
    add_dependencies(test_firmware firmware_${name})
  endfunction()
  # Builds an image for the generic board and checks its exit code. Further arguments go to
  # fluffy run.
  function(add_firmware source exit_code)
    cmake_path(GET source STEM name)
    build_firmware(m0plus ${name} ${source})
    add_test(NAME firmware_${name} COMMAND ${CMAKE_COMMAND}
      -D COMMAND=$<TARGET_FILE:fluffy> -D ELF=${CMAKE_CURRENT_BINARY_DIR}/${name}.elf
      -D EXPECTED=${exit_code} "-D OPTIONS=${ARGN}"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/run_firmware.cmake)
  endfunction()
  # The same, built for and run on a Cortex-M4, M7 or M33, as <name>_<core>.
  function(add_firmware_for core source exit_code)
    cmake_path(GET source STEM name)
    build_firmware(${core} ${name}_${core} ${source})
    if(core STREQUAL m33 OR core STREQUAL m7)
      set(cpu cortex-${core})
    else()
      set(cpu cortex-m4)
    endif()
    add_test(NAME firmware_${name}_${core} COMMAND ${CMAKE_COMMAND}
      -D COMMAND=$<TARGET_FILE:fluffy> -D ELF=${CMAKE_CURRENT_BINARY_DIR}/${name}_${core}.elf
      -D EXPECTED=${exit_code} "-D OPTIONS=--core;${cpu};${ARGN}"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/run_firmware.cmake)
  endfunction()

  # A complete suite, with the same board, firmware and command on the bench and in CI.
  set(bench_example ${PROJECT_SOURCE_DIR}/examples/firmware-tests)
  build_firmware(m0plus bench_test ${bench_example}/firmware.c)
  foreach(file board.toml suite.toml)
    configure_file(${bench_example}/${file} ${file} COPYONLY)
  endforeach()
  add_test(NAME firmware_suite COMMAND fluffy test suite.toml --junit results.xml)
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME firmware_suite_cli COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/firmware_suite.py $<TARGET_FILE:fluffy> ${PROJECT_SOURCE_DIR})
  endif()

  add_firmware(${CMAKE_CURRENT_SOURCE_DIR}/firmware/hello.c 42)
  # Output through newlib and semihosting. The exit code is checked above.
  add_test(NAME firmware_hello_prints COMMAND fluffy run ${CMAKE_CURRENT_BINARY_DIR}/hello.elf)
  set_tests_properties(firmware_hello_prints PROPERTIES
    PASS_REGULAR_EXPRESSION "^hello from fluffy: -8/76923077/ok/3.143\n$")
  add_firmware(${CMAKE_CURRENT_SOURCE_DIR}/firmware/exceptions.c 0)
  add_firmware(${CMAKE_CURRENT_SOURCE_DIR}/firmware/cores.c 0 --cores 3)
  # Two busy cores, cycle for cycle and in slices, which must give the same result. The tests
  # run 50 rounds; bench_dual below runs the full 1,000.
  build_firmware(m0plus dual ${PROJECT_SOURCE_DIR}/bench/firmware/dual.c)
  build_firmware(m0plus dual_short ${PROJECT_SOURCE_DIR}/bench/firmware/dual.c -DROUNDS=50)
  build_firmware(m33 dual_short_m33 ${PROJECT_SOURCE_DIR}/bench/firmware/dual.c -DROUNDS=50)
  function(add_dual_test name elf)
    add_test(NAME firmware_${name} COMMAND ${CMAKE_COMMAND}
      -D COMMAND=$<TARGET_FILE:fluffy> -D ELF=${CMAKE_CURRENT_BINARY_DIR}/${elf}.elf
      -D EXPECTED=0 "-D OPTIONS=${ARGN}"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/run_firmware.cmake)
  endfunction()
  add_dual_test(dual dual_short --cores 2)
  add_dual_test(dual_sliced dual_short --cores 2 --slice 1000)
  add_dual_test(dual_m33_sliced dual_short_m33 --core cortex-m33 --cores 2 --slice 1000)
  add_firmware(${PROJECT_SOURCE_DIR}/bench/firmware/mixed.c 0)
  foreach(core m0plus m4 m33)
    build_firmware(${core} mixed_mpu_${core} ${PROJECT_SOURCE_DIR}/bench/firmware/mixed.c -DMIXED_MPU)
    add_test(NAME firmware_mixed_mpu_${core} COMMAND fluffy run --core cortex-${core}
      ${CMAKE_CURRENT_BINARY_DIR}/mixed_mpu_${core}.elf)
  endforeach()
  build_firmware(m4f m4_kernels ${PROJECT_SOURCE_DIR}/bench/firmware/m4_kernels.c -ffp-contract=off)
  add_test(NAME firmware_m4_kernels COMMAND fluffy run --core cortex-m4
    ${CMAKE_CURRENT_BINARY_DIR}/m4_kernels.elf)
  foreach(core m4 m33)
    set(kernel 0)
    set(flags ${core})
    if(core STREQUAL m4)
      set(flags m4f)
    endif()
    foreach(name fir biquad matrix control)
      build_firmware(${flags} ${core}_float_${name} ${PROJECT_SOURCE_DIR}/bench/firmware/m4_float.c
        -DKERNEL=${kernel} -ffp-contract=off -fno-math-errno)
      add_test(NAME firmware_${core}_float_${name} COMMAND fluffy run --core cortex-${core}
        ${CMAKE_CURRENT_BINARY_DIR}/${core}_float_${name}.elf)
      math(EXPR kernel "${kernel} + 1")
    endforeach()
  endforeach()
  foreach(core m4 m4f)
    add_firmware_for(${core} ${CMAKE_CURRENT_SOURCE_DIR}/firmware/hello.c 42)
    add_firmware_for(${core} ${CMAKE_CURRENT_SOURCE_DIR}/firmware/exceptions.c 0)
    add_firmware_for(${core} ${PROJECT_SOURCE_DIR}/bench/firmware/mixed.c 0)
    add_firmware_for(${core} ${CMAKE_CURRENT_SOURCE_DIR}/firmware/system_v7m.c 0)
  endforeach()
  foreach(core m33 m7)
    add_firmware_for(${core} ${CMAKE_CURRENT_SOURCE_DIR}/firmware/hello.c 42)
    add_firmware_for(${core} ${CMAKE_CURRENT_SOURCE_DIR}/firmware/exceptions.c 0)
    add_firmware_for(${core} ${PROJECT_SOURCE_DIR}/bench/firmware/mixed.c 0)
  endforeach()
  add_test(NAME firmware_hello_m4f_prints COMMAND fluffy run --core cortex-m4
    ${CMAKE_CURRENT_BINARY_DIR}/hello_m4f.elf)
  set_tests_properties(firmware_hello_m4f_prints PROPERTIES
    PASS_REGULAR_EXPRESSION "^hello from fluffy: -8/76923077/ok/3.143\n$")
  # The FPU's system side. The same image must pass on QEMU too, when it is installed.
  add_firmware_for(m4f ${CMAKE_CURRENT_SOURCE_DIR}/firmware/fp_v7m.c 0)
  find_program(QEMU_ARM qemu-system-arm)
  set(QEMU_OPTIONS -M mps2-an386 -nographic -monitor none -serial none
    -semihosting-config enable=on,target=native -kernel)
  if(QEMU_ARM)
    add_test(NAME firmware_fp_v7m_m4f_qemu
      COMMAND ${QEMU_ARM} ${QEMU_OPTIONS} ${CMAKE_CURRENT_BINARY_DIR}/fp_v7m_m4f.elf)
    set_tests_properties(firmware_fp_v7m_m4f_qemu PROPERTIES TIMEOUT 60)
  endif()

  # Random Armv7E-M sequences, which must give what QEMU gave, built without the FPU (m4) and
  # with it (m4f). tests/qemu/capture.sh makes the captures. With QEMU installed, seeds
  # without a capture are compared with it directly.
  foreach(variant m4 m4f)
    # The soft-float names stay as they were.
    if(variant STREQUAL m4)
      set(suffix "")
    else()
      set(suffix _m4f)
    endif()
    foreach(seed 1 2 3 4 5 6 7 8 9 10)
      set(name compare_v7m${suffix}_${seed})
      build_firmware(${variant} ${name} ${CMAKE_CURRENT_SOURCE_DIR}/firmware/compare_v7m.c
        -DSEED=${seed})
      set(capture ${CMAKE_CURRENT_SOURCE_DIR}/captures/qemu-${variant}-seed${seed}.txt)
      if(EXISTS ${capture})
        add_test(NAME compare_v7m${suffix}_seed${seed} COMMAND ${CMAKE_COMMAND}
          "-D COMMAND=$<TARGET_FILE:fluffy>;run;--core;cortex-m4"
          -D ELF=${CMAKE_CURRENT_BINARY_DIR}/${name}.elf -D EXPECTED_FILE=${capture}
          -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_output.cmake)
      elseif(QEMU_ARM)
        add_test(NAME compare_v7m${suffix}_seed${seed}_qemu COMMAND ${CMAKE_COMMAND}
          "-D COMMAND=$<TARGET_FILE:fluffy>;run;--core;cortex-m4"
          -D ELF=${CMAKE_CURRENT_BINARY_DIR}/${name}.elf
          "-D REFERENCE=${QEMU_ARM};${QEMU_OPTIONS}"
          -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_output.cmake)
      endif()
    endforeach()
  endforeach()

  # QEMU's AN500 provides an independent Cortex-M7 functional reference.
  if(QEMU_ARM)
    foreach(seed RANGE 1 20)
      set(extra)
      if(seed GREATER 10)
        set(extra -DTEST_M7_DP)
      endif()
      set(name compare_m7_${seed})
      build_firmware(m7 ${name} ${CMAKE_CURRENT_SOURCE_DIR}/firmware/compare_v7m.c
        -DTEST_M7 ${extra} -DSEED=${seed})
      add_test(NAME ${name}_qemu COMMAND ${CMAKE_COMMAND}
        "-D COMMAND=$<TARGET_FILE:fluffy>;run;--core;cortex-m7"
        -D ELF=${CMAKE_CURRENT_BINARY_DIR}/${name}.elf
        "-D REFERENCE=${QEMU_ARM};-M;mps2-an500;-nographic;-monitor;none;-serial;none;-semihosting-config;enable=on,target=native;-kernel"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_output.cmake)
      set_tests_properties(${name}_qemu PROPERTIES TIMEOUT 300)
    endforeach()
  endif()

  # The Cortex-M33, in Secure state with the FPU, running from RAM. Random sequences, with
  # what Armv8-M adds, must give what QEMU's mps2-an505 gave (tests/qemu/capture.sh) on
  # Fluffy's board for it; and built for real hardware, what an MCXN947 gave
  # (hw/mcxn947/capture.sh) on Fluffy's board for that.
  function(build_m33 layout name source)
    set(elf ${CMAKE_CURRENT_BINARY_DIR}/${name}.elf)
    set(more)  # Further sources, among the options.
    foreach(option ${ARGN})
      if(EXISTS ${option})
        list(APPEND more ${option})
      endif()
    endforeach()
    add_custom_command(OUTPUT ${elf}
      COMMAND ${CMAKE_COMMAND} -E env ARM_GCC=${ARM_GCC}
              ${common}/build_m33.sh ${layout} ${elf} ${source} ${ARGN}
      DEPENDS ${source} ${more} ${common}/build_m33.sh ${common}/startup.S ${common}/start_ram.S
              ${common}/${layout}.ld ${common}/random_v7m.h
      VERBATIM)
    add_custom_target(firmware_${name} DEPENDS ${elf})
    add_dependencies(test_firmware firmware_${name})
  endfunction()
  set(QEMU_AN505 -M mps2-an505 -nographic -monitor none -serial none
    -semihosting-config enable=on,target=native -kernel)
  foreach(seed 1 2 3 4 5 6 7 8 9 10)
    set(name compare_v8m_${seed})
    build_m33(an505 ${name} ${CMAKE_CURRENT_SOURCE_DIR}/firmware/compare_v7m.c
      -DSEED=${seed} -DBUFFERS=0x38100000)
    set(capture ${CMAKE_CURRENT_SOURCE_DIR}/captures/qemu-m33-seed${seed}.txt)
    set(run "$<TARGET_FILE:fluffy>;run;--board;${PROJECT_SOURCE_DIR}/boards/mps2-an505.toml")
    if(EXISTS ${capture})
      add_test(NAME compare_v8m_seed${seed} COMMAND ${CMAKE_COMMAND} "-D COMMAND=${run}"
        -D ELF=${CMAKE_CURRENT_BINARY_DIR}/${name}.elf -D EXPECTED_FILE=${capture}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_output.cmake)
    elseif(QEMU_ARM)
      add_test(NAME compare_v8m_seed${seed}_qemu COMMAND ${CMAKE_COMMAND} "-D COMMAND=${run}"
        -D ELF=${CMAKE_CURRENT_BINARY_DIR}/${name}.elf "-D REFERENCE=${QEMU_ARM};${QEMU_AN505}"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_output.cmake)
    endif()
    set(name mcxn947_seed${seed})
    build_m33(mcxn947 ${name} ${CMAKE_CURRENT_SOURCE_DIR}/firmware/compare_v7m.c
      -DSEED=${seed} -DBUFFERS=0x30050000 -DREAL_HW)
    set(capture ${PROJECT_SOURCE_DIR}/hw/captures/mcxn947-seed${seed}.txt)
    if(EXISTS ${capture})
      add_test(NAME mcxn947_seed${seed} COMMAND ${CMAKE_COMMAND}
        "-D COMMAND=$<TARGET_FILE:fluffy>;run;--board;${PROJECT_SOURCE_DIR}/hw/mcxn947/board.toml"
        -D ELF=${CMAKE_CURRENT_BINARY_DIR}/${name}.elf -D EXPECTED_FILE=${capture}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_output.cmake)
    endif()
  endforeach()

  # The Armv8-M MPU and stack limits, which print what they see: on QEMU, and on an MCXN947.
  build_m33(an505 system_v8m ${CMAKE_CURRENT_SOURCE_DIR}/firmware/system_v8m.c)
  set(capture ${CMAKE_CURRENT_SOURCE_DIR}/captures/qemu-m33-system.txt)
  set(run "$<TARGET_FILE:fluffy>;run;--board;${PROJECT_SOURCE_DIR}/boards/mps2-an505.toml")
  if(EXISTS ${capture})
    add_test(NAME system_v8m COMMAND ${CMAKE_COMMAND} "-D COMMAND=${run}"
      -D ELF=${CMAKE_CURRENT_BINARY_DIR}/system_v8m.elf -D EXPECTED_FILE=${capture}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_output.cmake)
  endif()
  build_m33(mcxn947 mcxn947_system ${CMAKE_CURRENT_SOURCE_DIR}/firmware/system_v8m.c -DREAL_HW)
  set(capture ${PROJECT_SOURCE_DIR}/hw/captures/mcxn947-system.txt)
  if(EXISTS ${capture})
    add_test(NAME mcxn947_system COMMAND ${CMAKE_COMMAND}
      "-D COMMAND=$<TARGET_FILE:fluffy>;run;--board;${PROJECT_SOURCE_DIR}/hw/mcxn947/board.toml"
      -D ELF=${CMAKE_CURRENT_BINARY_DIR}/mcxn947_system.elf -D EXPECTED_FILE=${capture}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_output.cmake)
  endif()
  # TrustZone: Secure and Non-secure code calling each other and faulting, as on the chip.
  # These two print addresses and stacks that depend on the compiler, so their tests run the
  # images that ran on the chip, kept in hw/captures. The images built here are for working
  # on them, and for hw/mcxn947/capture.sh to replace those with.
  build_m33(mcxn947_security mcxn947_security ${CMAKE_CURRENT_SOURCE_DIR}/firmware/security_v8m.c
    -mcmse -DREAL_HW)
  set(capture ${PROJECT_SOURCE_DIR}/hw/captures/mcxn947-security.txt)
  if(EXISTS ${capture})
    add_test(NAME mcxn947_security COMMAND ${CMAKE_COMMAND}
      "-D COMMAND=$<TARGET_FILE:fluffy>;run;--board;${PROJECT_SOURCE_DIR}/hw/mcxn947/board.toml"
      -D ELF=${PROJECT_SOURCE_DIR}/hw/captures/mcxn947-security.elf -D EXPECTED_FILE=${capture}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_output.cmake)
  endif()
  # The floating-point state around TrustZone: FPCCR's banking, TS, CLRONRET, VLSTM and VLLDM.
  build_m33(mcxn947_security mcxn947_fpstate ${CMAKE_CURRENT_SOURCE_DIR}/firmware/fpstate_v8m.c)
  set(capture ${PROJECT_SOURCE_DIR}/hw/captures/mcxn947-fpstate.txt)
  if(EXISTS ${capture})
    add_test(NAME mcxn947_fpstate COMMAND ${CMAKE_COMMAND}
      "-D COMMAND=$<TARGET_FILE:fluffy>;run;--board;${PROJECT_SOURCE_DIR}/hw/mcxn947/board.toml"
      -D ELF=${PROJECT_SOURCE_DIR}/hw/captures/mcxn947-fpstate.elf -D EXPECTED_FILE=${capture}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_output.cmake)
  endif()

  # Both cores: CPU0 starts CPU1, which has none of the MPU, FPU, DSP extension and Security
  # extension, and they take turns on a counter.
  build_m33(mcxn947 mcxn947_dual ${CMAKE_CURRENT_SOURCE_DIR}/firmware/dual_mcxn947.c
    ${CMAKE_CURRENT_SOURCE_DIR}/firmware/core1_v8m.S)
  set(capture ${PROJECT_SOURCE_DIR}/hw/captures/mcxn947-dual.txt)
  if(EXISTS ${capture})
    add_test(NAME mcxn947_dual COMMAND ${CMAKE_COMMAND}
      "-D COMMAND=$<TARGET_FILE:fluffy>;run;--board;${PROJECT_SOURCE_DIR}/hw/mcxn947/board.toml"
      -D ELF=${CMAKE_CURRENT_BINARY_DIR}/mcxn947_dual.elf -D EXPECTED_FILE=${capture}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_output.cmake)
  endif()

  # Cortex-M33 timing: hw/nrf52/timing's probes and hw/mcxn947/timing's, run from RAMX, must
  # take what they took on an MCXN947, including the PendSV entry probes.
  set(timing ${PROJECT_SOURCE_DIR}/hw/nrf52/timing)
  build_m33(mcxn947_timing mcxn947_timing ${timing}/timing.c ${timing}/probes.S ${timing}/call.S
    ${timing}/exceptions.S ${PROJECT_SOURCE_DIR}/hw/mcxn947/timing/probes33.S
    -DPRINT_RESULTS -DCOPY_PROBES -DMAX_PROBES=1024 -DNO_PENDSV_ENTRY)
  set(capture ${PROJECT_SOURCE_DIR}/hw/captures/mcxn947-timing.txt)
  if(EXISTS ${capture})
    add_test(NAME mcxn947_timing COMMAND ${CMAKE_COMMAND}
      "-D COMMAND=$<TARGET_FILE:fluffy>;run;--board;${PROJECT_SOURCE_DIR}/hw/mcxn947/board.toml"
      -D ELF=${CMAKE_CURRENT_BINARY_DIR}/mcxn947_timing.elf -D EXPECTED_FILE=${capture}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_output.cmake)
  endif()

  # FreeRTOS, fetched at a fixed release, in Secure state alone on both boards, and with the
  # kernel in Non-secure state calling Secure code on the MCXN947.
  option(FLUFFY_FREERTOS "Fetch FreeRTOS and run it in the tests" ON)
  if(FLUFFY_FREERTOS)
    include(FetchContent)
    FetchContent_Declare(freertos_kernel
      GIT_REPOSITORY https://github.com/FreeRTOS/FreeRTOS-Kernel.git
      GIT_TAG 89592801dd8b73329a7583719b7e3567b50910e5  # V11.3.3
      SOURCE_SUBDIR no-cmake)  # Sources only: it is built for the firmware, not the host.
    FetchContent_MakeAvailable(freertos_kernel)
    set(rtos ${CMAKE_CURRENT_SOURCE_DIR}/firmware/freertos)
    file(GLOB rtos_sources CONFIGURE_DEPENDS ${rtos}/*)
    foreach(layout an505 mcxn947)
      set(elf ${CMAKE_CURRENT_BINARY_DIR}/freertos_${layout}.elf)
      add_custom_command(OUTPUT ${elf}
        COMMAND ${CMAKE_COMMAND} -E env ARM_GCC=${ARM_GCC}
                ${rtos}/build.sh ${freertos_kernel_SOURCE_DIR} ${layout} ${elf}
        DEPENDS ${rtos_sources} ${common}/build_m33.sh ${common}/startup.S
                ${common}/start_ram.S ${common}/${layout}.ld VERBATIM)
      add_custom_target(firmware_freertos_${layout} DEPENDS ${elf})
      add_dependencies(test_firmware firmware_freertos_${layout})
    endforeach()
    set(tz_elf ${CMAKE_CURRENT_BINARY_DIR}/freertos_tz_mcxn947.elf)
    add_custom_command(OUTPUT ${tz_elf}
      COMMAND ${CMAKE_COMMAND} -E env ARM_GCC=${ARM_GCC}
              ${rtos}/build_tz.sh ${freertos_kernel_SOURCE_DIR} ${tz_elf}
      DEPENDS ${rtos_sources} ${common}/startup.S ${common}/start_ram.S VERBATIM)
    add_custom_target(firmware_freertos_tz DEPENDS ${tz_elf})
    add_dependencies(test_firmware firmware_freertos_tz)
    configure_file(${PROJECT_SOURCE_DIR}/examples/freertos/suite.toml freertos-suite.toml COPYONLY)
    configure_file(${PROJECT_SOURCE_DIR}/hw/mcxn947/board.toml mcxn947.toml COPYONLY)
    add_test(NAME freertos_suite COMMAND fluffy test freertos-suite.toml)
    foreach(test IN ITEMS
        "freertos_an505|freertos_an505|${PROJECT_SOURCE_DIR}/boards/mps2-an505.toml|${CMAKE_CURRENT_SOURCE_DIR}/captures/qemu-m33-freertos.txt"
        "freertos_mcxn947|freertos_mcxn947|${PROJECT_SOURCE_DIR}/hw/mcxn947/board.toml|${PROJECT_SOURCE_DIR}/hw/captures/mcxn947-freertos.txt"
        "freertos_tz_mcxn947|freertos_tz_mcxn947|${PROJECT_SOURCE_DIR}/hw/mcxn947/board.toml|${PROJECT_SOURCE_DIR}/hw/captures/mcxn947-freertos-tz.txt")
      string(REPLACE "|" ";" parts "${test}")
      list(GET parts 0 name)
      list(GET parts 1 elf)
      list(GET parts 2 board)
      list(GET parts 3 capture)
      add_test(NAME ${name} COMMAND ${CMAKE_COMMAND}
        "-D COMMAND=$<TARGET_FILE:fluffy>;run;--board;${board}"
        -D ELF=${CMAKE_CURRENT_BINARY_DIR}/${elf}.elf -D EXPECTED_FILE=${capture}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_output.cmake)
    endforeach()
  endif()

  # The coprocessor interface: coprocessors that are absent or not enabled, as on the chip;
  # then, with the sample coprocessor of examples/vendor-coprocessor, instructions it runs.
  build_m33(mcxn947 mcxn947_coprocessor ${CMAKE_CURRENT_SOURCE_DIR}/firmware/coprocessor_v8m.c
    -DREAL_HW)
  set(capture ${PROJECT_SOURCE_DIR}/hw/captures/mcxn947-coprocessor.txt)
  if(EXISTS ${capture})
    add_test(NAME mcxn947_coprocessor COMMAND ${CMAKE_COMMAND}
      "-D COMMAND=$<TARGET_FILE:fluffy>;run;--board;${PROJECT_SOURCE_DIR}/hw/mcxn947/board.toml"
      -D ELF=${CMAKE_CURRENT_BINARY_DIR}/mcxn947_coprocessor.elf -D EXPECTED_FILE=${capture}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_output.cmake)
  endif()
  set(FLUFFY_INCLUDE ${PROJECT_SOURCE_DIR}/include)
  set(sample ${PROJECT_BINARY_DIR}/examples/vendor-coprocessor)
  add_subdirectory(${PROJECT_SOURCE_DIR}/examples/vendor-coprocessor ${sample})
  add_dependencies(test_firmware sample_coprocessor)
  build_m33(mcxn947 sample_coprocessor_firmware
    ${CMAKE_CURRENT_SOURCE_DIR}/firmware/coprocessor_v8m.c -DREAL_HW -DSAMPLE)
  add_test(NAME sample_coprocessor COMMAND ${CMAKE_COMMAND}
    "-D COMMAND=$<TARGET_FILE:fluffy>;run;--board;${sample}/board.toml"
    -D ELF=${CMAKE_CURRENT_BINARY_DIR}/sample_coprocessor_firmware.elf
    -D EXPECTED_FILE=${PROJECT_SOURCE_DIR}/examples/vendor-coprocessor/expected.txt
    -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_output.cmake)

  # A vendor peripheral made outside Fluffy's source, from an SVD file and a model library.
  set(FLUFFY_INCLUDE ${PROJECT_SOURCE_DIR}/include)
  set(FLUFFY_PROGRAM $<TARGET_FILE:fluffy>)
  set(ticker ${PROJECT_BINARY_DIR}/examples/vendor-timer)
  add_subdirectory(${PROJECT_SOURCE_DIR}/examples/vendor-timer ${ticker})
  add_dependencies(ticker fluffy)
  add_dependencies(test_firmware ticker)
  add_firmware(${PROJECT_SOURCE_DIR}/examples/vendor-timer/ticker_firmware.c 0
    --board ${ticker}/board.toml)
  add_test(NAME firmware_ticker_prints
    COMMAND fluffy run --board ${ticker}/board.toml ${CMAKE_CURRENT_BINARY_DIR}/ticker_firmware.elf)
  set_tests_properties(firmware_ticker_prints PROPERTIES
    PASS_REGULAR_EXPRESSION "^ticker: 5 interrupts, [0-9]+ expiries\n$")

  # Prints the speed of the emulator. Use an optimised build.
  add_custom_target(bench
    COMMAND fluffy run --stats ${CMAKE_CURRENT_BINARY_DIR}/mixed.elf
    DEPENDS firmware_mixed USES_TERMINAL VERBATIM)
  # The same work on two cores at once: cycle for cycle, then in slices of 1,000 cycles.
  add_custom_target(bench_dual
    COMMAND fluffy run --stats --cores 2 ${CMAKE_CURRENT_BINARY_DIR}/dual.elf
    COMMAND fluffy run --stats --cores 2 --slice 1000 ${CMAKE_CURRENT_BINARY_DIR}/dual.elf
    DEPENDS firmware_dual USES_TERMINAL VERBATIM)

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

  # Programs that have run on a real Cortex-M4F, the nRF52840 of a nice!nano, through
  # hw/nrf52. Fluffy runs each from RAM as that board would, and must leave the same results.
  set(nrf52 ${hw}/nrf52)
  function(add_nrf52_program name program)
    set(elf ${CMAKE_CURRENT_BINARY_DIR}/nrf52840_${name}.elf)
    file(GLOB sources CONFIGURE_DEPENDS ${nrf52}/${program}/*.[cS])
    add_custom_command(OUTPUT ${elf}
      COMMAND ${CMAKE_COMMAND} -E env ARM_GCC=${ARM_GCC}
              ${nrf52}/build.sh ${program} ${elf} ${elf}.uf2 ${ARGN}
      DEPENDS ${sources} ${nrf52}/build.sh ${nrf52}/ram.ld ${nrf52}/start.S
              ${nrf52}/loader.c ${nrf52}/payload.S ${nrf52}/flash.ld ${nrf52}/uf2.py
              ${CMAKE_CURRENT_SOURCE_DIR}/firmware/compare_v7m.c ${common}/random_v7m.h
      VERBATIM)
    add_custom_target(firmware_nrf52840_${name} DEPENDS ${elf})
    add_dependencies(test_firmware firmware_nrf52840_${name})
    add_test(NAME nrf52840_${name} COMMAND ${CMAKE_COMMAND}
      "-D COMMAND=$<TARGET_FILE:fluffy>;run;--board;${nrf52}/board.toml"
      -D ELF=${elf} -D OUTPUT=${elf}.out -D EXPECTED_FILE=${hw}/captures/nrf52840-${name}.bin
      -P ${CMAKE_CURRENT_SOURCE_DIR}/compare_binary.cmake)
  endfunction()
  add_nrf52_program(itblock itblock)
  add_nrf52_program(timing timing)  # Cycle counts of 242 probes, which must match exactly.
  foreach(seed 1 2 3 4 5 6 7 8 9 10)
    add_nrf52_program(seed${seed} compare -DSEED=${seed})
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

# RV32 firmware needs a RISC-V GCC: any that can make 32-bit images, found apart from Arm's.
find_program(RISCV_GCC NAMES riscv64-unknown-elf-gcc riscv32-unknown-elf-gcc riscv64-elf-gcc
                             riscv32-elf-gcc riscv32-esp-elf-gcc)
if(RISCV_GCC)
  set(rv32 ${CMAKE_CURRENT_SOURCE_DIR}/firmware/riscv)
  foreach(code 0 3)
    set(elf ${CMAKE_CURRENT_BINARY_DIR}/riscv_hello${code}.elf)
    add_custom_command(OUTPUT ${elf}
      COMMAND ${RISCV_GCC} -march=rv32imc_zicsr -mabi=ilp32 -nostdlib -nostartfiles -Wl,-N
              -Wl,--no-warn-rwx-segments
              -Wl,-Ttext=0x80000000 -DEXIT_CODE=${code} ${rv32}/hello.S -o ${elf}
      DEPENDS ${rv32}/hello.S VERBATIM)
    add_custom_target(firmware_riscv_hello${code} ALL DEPENDS ${elf})
    add_test(NAME riscv_exit${code} COMMAND ${CMAKE_COMMAND}
      -D COMMAND=$<TARGET_FILE:fluffy> -D ELF=${elf} -D EXPECTED=${code}
      "-D OPTIONS=--board;${PROJECT_SOURCE_DIR}/boards/riscv32.toml"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/run_firmware.cmake)
  endforeach()
  add_test(NAME riscv_semihosting COMMAND fluffy run --board ${PROJECT_SOURCE_DIR}/boards/riscv32.toml
           ${CMAKE_CURRENT_BINARY_DIR}/riscv_hello0.elf)
  set_tests_properties(riscv_semihosting PROPERTIES
    PASS_REGULAR_EXPRESSION "hello from rv32\necall returned\n")

  # Suites, on the example's generic board and on the ESP32-C6's.
  set(rv32_example ${PROJECT_SOURCE_DIR}/examples/firmware-tests-riscv)
  # Any further arguments are compiler options.
  function(add_riscv_suite_firmware name source march text stack)
    set(elf ${CMAKE_CURRENT_BINARY_DIR}/${name}.elf)
    add_custom_command(OUTPUT ${elf}
      COMMAND ${RISCV_GCC} -march=${march} -mabi=ilp32 -Os -g -Wall -Wextra -Werror
              -ffreestanding -nostdlib -nostartfiles -Wl,-N -Wl,--no-warn-rwx-segments
              -Wl,-Ttext=${text} -Wl,--defsym,stack_top=${stack}
              ${ARGN} ${rv32_example}/start.S ${source} -o ${elf} -lgcc
      DEPENDS ${rv32_example}/start.S ${source} VERBATIM)
    add_custom_target(firmware_${name} ALL DEPENDS ${elf})
  endfunction()
  add_riscv_suite_firmware(riscv_bench_test ${rv32_example}/firmware.c rv32imc_zicsr
    0x80000000 0x80100000)
  add_riscv_suite_firmware(riscv_esp32c6_test ${rv32}/esp32c6.c rv32imac_zicsr
    0x40800000 0x40880000)
  # One firmware for an ESP32-C6, for a generic hart without atomics, and for one with a sample
  # vendor extension. It checks that what the hart lacks traps.
  file(READ ${PROJECT_SOURCE_DIR}/boards/riscv32.toml board)
  string(REPLACE "\"zifencei\"]" "\"zifencei\", \"xfluffy\"]" board "${board}")
  file(CONFIGURE OUTPUT riscv32_xfluffy.toml CONTENT "${board}" @ONLY)
  add_riscv_suite_firmware(portable_esp32c6 ${rv32}/portable.c rv32imac_zicsr
    0x40800000 0x40880000 -DXFLUFFY=0)
  add_riscv_suite_firmware(portable_riscv32 ${rv32}/portable.c rv32imc_zicsr
    0x80000000 0x80100000 -DXFLUFFY=0)
  add_riscv_suite_firmware(portable_xfluffy ${rv32}/portable.c rv32imc_zicsr
    0x80000000 0x80100000 -DXFLUFFY=1)
  add_test(NAME riscv_portable_esp32c6 COMMAND fluffy run
    --board ${PROJECT_SOURCE_DIR}/boards/esp32c6.toml ${CMAKE_CURRENT_BINARY_DIR}/portable_esp32c6.elf)
  add_test(NAME riscv_portable_riscv32 COMMAND fluffy run
    --board ${PROJECT_SOURCE_DIR}/boards/riscv32.toml ${CMAKE_CURRENT_BINARY_DIR}/portable_riscv32.elf)
  add_test(NAME riscv_portable_xfluffy COMMAND fluffy run
    --board riscv32_xfluffy.toml ${CMAKE_CURRENT_BINARY_DIR}/portable_xfluffy.elf)
  # Also a benchmark: bench/measure.py --rv32.
  add_riscv_suite_firmware(mixed_rv32 ${rv32}/mixed.c rv32imc_zicsr 0x80000000 0x80100000
    -O2 -fno-tree-loop-distribute-patterns -I${rv32}/include)
  add_test(NAME firmware_mixed_rv32 COMMAND fluffy run
    --board ${PROJECT_SOURCE_DIR}/boards/riscv32.toml ${CMAKE_CURRENT_BINARY_DIR}/mixed_rv32.elf)
  configure_file(${rv32_example}/board.toml riscv_board.toml COPYONLY)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${rv32_example}/suite.toml)
  file(READ ${rv32_example}/suite.toml suite)
  string(REPLACE "\"board.toml\"" "\"riscv_board.toml\"" suite "${suite}")
  file(CONFIGURE OUTPUT riscv_suite.toml CONTENT "${suite}" @ONLY)
  configure_file(${rv32}/esp32c6_suite.toml esp32c6_suite.toml COPYONLY)
  configure_file(${PROJECT_SOURCE_DIR}/boards/esp32c6.toml esp32c6.toml COPYONLY)
  add_test(NAME riscv_suite COMMAND fluffy test riscv_suite.toml)
  add_test(NAME riscv_esp32c6_suite COMMAND fluffy test esp32c6_suite.toml)
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME riscv_suite_cli COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/riscv_suite.py $<TARGET_FILE:fluffy>)
  endif()
else()
  message(STATUS "RISC-V GCC not found: RV32 firmware tests are disabled")
endif()

gtest_discover_tests(fluffy_tests PROPERTIES TIMEOUT 300)
endif()

# The C interface, used from C.
if(TARGET fluffy_c)
  add_executable(c_api_test c_api_test.c)
  set_target_properties(c_api_test PROPERTIES C_STANDARD 11 C_EXTENSIONS OFF)
  target_compile_options(c_api_test PRIVATE -Wall -Wextra -Wpedantic -Wconversion
    $<$<BOOL:${FLUFFY_WERROR}>:-Werror>)
  target_link_libraries(c_api_test PRIVATE fluffy::c)
  target_compile_definitions(c_api_test PRIVATE $<$<BOOL:${FLUFFY_DBT}>:FLUFFY_DBT>)
  if(FLUFFY_SANITIZE)
    target_link_options(c_api_test PRIVATE -fsanitize=address,undefined)
  endif()
  add_test(NAME c_api COMMAND c_api_test ${PROJECT_SOURCE_DIR}/boards/generic.toml
    ${PROJECT_SOURCE_DIR}/hw/stm32h723/board-dma.toml)

  add_executable(c_api_riscv_test c_api_riscv_test.c)
  set_target_properties(c_api_riscv_test PROPERTIES C_STANDARD 11 C_EXTENSIONS OFF)
  target_compile_options(c_api_riscv_test PRIVATE -Wall -Wextra -Wpedantic -Wconversion
    $<$<BOOL:${FLUFFY_WERROR}>:-Werror>)
  target_link_libraries(c_api_riscv_test PRIVATE fluffy::c)
  target_compile_definitions(c_api_riscv_test PRIVATE $<$<BOOL:${FLUFFY_DBT}>:FLUFFY_DBT>)
  if(FLUFFY_SANITIZE)
    target_link_options(c_api_riscv_test PRIVATE -fsanitize=address,undefined)
  endif()
  add_test(NAME c_api_riscv COMMAND c_api_riscv_test ${PROJECT_SOURCE_DIR}/boards/esp32c6.toml
    ${CMAKE_CURRENT_SOURCE_DIR}/riscv_harts.toml)

  # A host that ends each run at its next event and stops it at each register access.
  # Prints its speed: use an optimised build (bench/host-slices.c says how it is called).
  add_executable(fluffy_host_slices ${PROJECT_SOURCE_DIR}/bench/host-slices.c)
  set_target_properties(fluffy_host_slices PROPERTIES C_STANDARD 11 C_EXTENSIONS OFF)
  target_compile_options(fluffy_host_slices PRIVATE -Wall -Wextra -Wpedantic -Wconversion
    $<$<BOOL:${FLUFFY_WERROR}>:-Werror>)
  target_link_libraries(fluffy_host_slices PRIVATE fluffy::c)
  if(FLUFFY_SANITIZE)
    target_link_options(fluffy_host_slices PRIVATE -fsanitize=address,undefined)
  endif()
  # Its totals do not depend on where the host ends its runs.
  add_test(NAME host_slices COMMAND fluffy_host_slices --cycles 2000000)
  add_test(NAME host_slices_keep_running
    COMMAND fluffy_host_slices --cycles 2000000 --keep-running)
  add_test(NAME host_slices_timer COMMAND fluffy_host_slices --cycles 2000000 --timer)
  set_tests_properties(host_slices host_slices_keep_running host_slices_timer
    PROPERTIES PASS_REGULAR_EXPRESSION
    "totals: 1318733 instructions, 2000000 cycles, 36661 reads, 1939 writes, 1939 interrupts, RAM 737d641f")

  # Several systems in one program, in turns and on threads of their own.
  add_executable(c_api_instances_test c_api_instances_test.c)
  set_target_properties(c_api_instances_test PROPERTIES C_STANDARD 11 C_EXTENSIONS OFF)
  target_compile_options(c_api_instances_test PRIVATE -Wall -Wextra -Wpedantic -Wconversion
    $<$<BOOL:${FLUFFY_WERROR}>:-Werror>)
  target_link_libraries(c_api_instances_test PRIVATE fluffy::c)
  if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(c_api_instances_test PRIVATE Threads::Threads)
  endif()
  if(FLUFFY_SANITIZE)
    target_link_options(c_api_instances_test PRIVATE -fsanitize=address,undefined)
  endif()
  add_test(NAME c_api_instances COMMAND c_api_instances_test)
  if(WIN32)
    set_tests_properties(c_api c_api_riscv c_api_instances host_slices host_slices_keep_running
      host_slices_timer PROPERTIES
      ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:fluffy_c>")
  endif()
endif()

if(TARGET fluffy_c_static)
  add_executable(c_api_static_test c_api_test.c)
  set_target_properties(c_api_static_test PROPERTIES C_STANDARD 11 C_EXTENSIONS OFF)
  target_compile_options(c_api_static_test PRIVATE -Wall -Wextra -Wpedantic -Wconversion
    $<$<BOOL:${FLUFFY_WERROR}>:-Werror>)
  target_link_libraries(c_api_static_test PRIVATE fluffy::c_static)
  target_compile_definitions(c_api_static_test PRIVATE $<$<BOOL:${FLUFFY_DBT}>:FLUFFY_DBT>)
  if(FLUFFY_SANITIZE)
    target_link_options(c_api_static_test PRIVATE -fsanitize=address,undefined)
  endif()
  add_test(NAME c_api_static COMMAND c_api_static_test ${PROJECT_SOURCE_DIR}/boards/generic.toml
    ${PROJECT_SOURCE_DIR}/hw/stm32h723/board-dma.toml)
endif()

if(TARGET fluffy)
  add_test(NAME cli_version COMMAND fluffy --version)
  set_tests_properties(cli_version PROPERTIES
    PASS_REGULAR_EXPRESSION "fluffy ${PROJECT_VERSION}")
  add_test(NAME cli_rejects_unknown_option COMMAND fluffy --bogus)
  set_tests_properties(cli_rejects_unknown_option PROPERTIES WILL_FAIL TRUE)
  add_test(NAME cli_rejects_unknown_core COMMAND fluffy run --core cortex-m99 none.elf)
  set_tests_properties(cli_rejects_unknown_core PROPERTIES WILL_FAIL TRUE)
  add_test(NAME cli_rejects_zero_slice COMMAND fluffy run --slice 0 none.elf)
  set_tests_properties(cli_rejects_zero_slice PROPERTIES WILL_FAIL TRUE)
endif()
