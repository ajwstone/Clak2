cmake_minimum_required(VERSION 3.24)

project(clak2_firmware
  VERSION 2.0.0
  DESCRIPTION "CLAK2 Clean Bare-Metal C++23 USB DAC Firmware for STM32H7B0VBT6"
  LANGUAGES C CXX ASM
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(CLAK2_ENABLE_LPUART "Enable LPUART1 NDJSON telemetry TX and DSP CLI RX" OFF)

include(CTest)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/CompilerOptions.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/Dependencies.cmake")

# ---------------------------------------------------------------------------
# Hardware-Independent Core Library (portable DSP + USB protocol layers)
# ---------------------------------------------------------------------------
set(CLAK2_DSP_SOURCES
  src/dsp/dsp_pipeline.cpp
)

set(CLAK2_CORE_SOURCES
  ${CLAK2_DSP_SOURCES}
  src/dsp/dsp_coeffs.cpp
  src/usb/usb_descriptors.cpp
  src/usb/audio_source.cpp
  src/usb/audio_callbacks.cpp
)

if(CMAKE_CROSSCOMPILING)
  set_source_files_properties(${CLAK2_DSP_SOURCES} PROPERTIES
    COMPILE_OPTIONS "$<$<NOT:$<CONFIG:Debug>>:-O3>"
  )
endif()

add_library(clak2_core STATIC ${CLAK2_CORE_SOURCES})
add_library(clak2::core ALIAS clak2_core)

target_compile_definitions(clak2_core PUBLIC
  CLAK2_ENABLE_LPUART=$<BOOL:${CLAK2_ENABLE_LPUART}>
)
target_include_directories(clak2_core PUBLIC inc)
target_link_libraries(clak2_core
  PUBLIC
    clak2::build_options
    clak2::target_lto
  PRIVATE
    clak2::warnings
)
if(TARGET clak2::tinyusb)
  target_link_libraries(clak2_core
    PUBLIC
      clak2::stm32h7_ll
      clak2::tinyusb
  )
endif()

# ---------------------------------------------------------------------------
# Host Unit Testing (Google Test)
# ---------------------------------------------------------------------------
if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
  message(STATUS "Configuring Host Unit Tests (Google Test)...")
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  add_subdirectory("${CLAK2_EXT_DIR}/googletest" EXCLUDE_FROM_ALL)
  add_subdirectory(test)
endif()

# ---------------------------------------------------------------------------
# STM32H7B0VBT6 Cross-Compiled Firmware Executable
# ---------------------------------------------------------------------------
if(CMAKE_CROSSCOMPILING)
  set(CLAK2_TARGET_DRIVER_SOURCES
    src/target/stm32h7/adc.cpp
    src/target/stm32h7/clock.cpp
    src/target/stm32h7/diagnostics.cpp
    src/target/stm32h7/dma.cpp
    src/target/stm32h7/flash_nvm.cpp
    src/target/stm32h7/nvic.cpp
    src/target/stm32h7/power.cpp
    src/target/stm32h7/sai.cpp
    src/target/stm32h7/spi.cpp
    src/target/stm32h7/system_timer.cpp
    src/target/stm32h7/usb.cpp
    src/target/stm32h7/watchdog.cpp
  )
  if(CLAK2_ENABLE_LPUART)
    list(APPEND CLAK2_TARGET_DRIVER_SOURCES src/target/stm32h7/lpuart.cpp)
  endif()

  add_library(clak2_target_drivers STATIC ${CLAK2_TARGET_DRIVER_SOURCES})
  add_library(clak2::target_drivers ALIAS clak2_target_drivers)

  target_include_directories(clak2_target_drivers PUBLIC inc)
  target_link_libraries(clak2_target_drivers
    PUBLIC
      clak2::build_options
      clak2::core
      clak2::tinyusb
    PRIVATE
      clak2::warnings
  )

  set(CLAK2_FIRMWARE_TARGET "fw.elf")
  add_executable(${CLAK2_FIRMWARE_TARGET}
    src/main.cpp
    src/target/stm32h7/fast_memcpy.cpp
    src/target/stm32h7/startup.cpp
    src/target/stm32h7/syscalls.cpp
  )
  set_source_files_properties(src/target/stm32h7/startup.cpp PROPERTIES
    COMPILE_OPTIONS "-fno-builtin;-fno-lto"
  )
  set_source_files_properties(src/target/stm32h7/syscalls.cpp PROPERTIES
    COMPILE_OPTIONS "-fno-builtin;-fno-lto"
  )
  set_source_files_properties(src/target/stm32h7/fast_memcpy.cpp PROPERTIES
    COMPILE_OPTIONS "-fno-builtin;-fno-lto;$<$<NOT:$<CONFIG:Debug>>:-O3>"
  )
  target_link_libraries(${CLAK2_FIRMWARE_TARGET}
    PRIVATE
      clak2::warnings
      clak2::build_options
      clak2::target_lto
      clak2::core
      clak2::tinyusb
      clak2::target_drivers
  )

  set(LINKER_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/linker/stm32h7b0.ld")
  set_target_properties(${CLAK2_FIRMWARE_TARGET} PROPERTIES
    LINK_DEPENDS "${LINKER_SCRIPT}"
  )
  target_link_options(${CLAK2_FIRMWARE_TARGET} PRIVATE
    -T${LINKER_SCRIPT}
    -Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/fw.map,--cref
    -Wl,--gc-sections
    -Wl,--orphan-handling=error
    -Wl,--fatal-warnings
    -Wl,--print-memory-usage
  )

  add_custom_command(TARGET ${CLAK2_FIRMWARE_TARGET} POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${CLAK2_FIRMWARE_TARGET}> "${CMAKE_CURRENT_BINARY_DIR}/fw.bin"
    COMMAND ${CMAKE_OBJCOPY} -O ihex $<TARGET_FILE:${CLAK2_FIRMWARE_TARGET}> "${CMAKE_CURRENT_BINARY_DIR}/fw.hex"
    COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${CLAK2_FIRMWARE_TARGET}>
    BYPRODUCTS
      "${CMAKE_CURRENT_BINARY_DIR}/fw.bin"
      "${CMAKE_CURRENT_BINARY_DIR}/fw.hex"
    COMMENT "Generating binary outputs and printing memory usage"
  )
endif()
