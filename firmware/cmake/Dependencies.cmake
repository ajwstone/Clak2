# External git submodule validation and imported dependency targets.

set(CLAK2_EXT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/ext")

set(CLAK2_REQUIRED_SUBMODULE_FILES
  "${CLAK2_EXT_DIR}/googletest/CMakeLists.txt"
  "${CLAK2_EXT_DIR}/tinyusb/src/tusb.h"
  "${CLAK2_EXT_DIR}/stm32h7xx-hal-driver/Inc/stm32h7xx_ll_gpio.h"
  "${CLAK2_EXT_DIR}/cmsis-device-h7/Include/stm32h7xx.h"
  "${CLAK2_EXT_DIR}/cmsis-core/Include/core_cm7.h"
)

foreach(_submod_file IN LISTS CLAK2_REQUIRED_SUBMODULE_FILES)
  if(NOT EXISTS "${_submod_file}")
    message(FATAL_ERROR
      "Required submodule file missing: ${_submod_file}\n"
      "Initialize Git submodules with:\n"
      "  git submodule update --init --recursive\n"
    )
  endif()
endforeach()

if(CMAKE_CROSSCOMPILING)
  # Header-only STM32H7 Low-Layer & CMSIS Core/Device headers (SYSTEM suppresses vendor warnings).
  add_library(clak2_stm32h7_ll INTERFACE)
  add_library(clak2::stm32h7_ll ALIAS clak2_stm32h7_ll)

  target_include_directories(clak2_stm32h7_ll SYSTEM INTERFACE
    "${CLAK2_EXT_DIR}/stm32h7xx-hal-driver/Inc"
    "${CLAK2_EXT_DIR}/cmsis-device-h7/Include"
    "${CLAK2_EXT_DIR}/cmsis-core/Include"
  )
  target_compile_definitions(clak2_stm32h7_ll INTERFACE
    STM32H7B0xx
    USE_FULL_LL_DRIVER
    USE_PWR_LDO_SUPPLY
    HSE_VALUE=12288000UL
  )

  # TinyUSB 0.21.0 device stack (UAC1 + Vendor Bulk Full-Speed DWC2 Slave/FIFO mode).
  set(TINYUSB_DIR "${CLAK2_EXT_DIR}/tinyusb")
  add_library(clak2_tinyusb STATIC
    "${TINYUSB_DIR}/src/tusb.c"
    "${TINYUSB_DIR}/src/device/usbd.c"
    "${TINYUSB_DIR}/src/common/tusb_fifo.c"
    "${TINYUSB_DIR}/src/class/audio/audio_device.c"
    "${TINYUSB_DIR}/src/class/vendor/vendor_device.c"
    "${TINYUSB_DIR}/src/portable/synopsys/dwc2/dcd_dwc2.c"
    "${TINYUSB_DIR}/src/portable/synopsys/dwc2/dwc2_common.c"
  )
  set_source_files_properties("${TINYUSB_DIR}/src/common/tusb_fifo.c" PROPERTIES
    COMPILE_OPTIONS "$<$<NOT:$<CONFIG:Debug>>:-O3>"
  )
  add_library(clak2::tinyusb ALIAS clak2_tinyusb)

  target_include_directories(clak2_tinyusb SYSTEM PUBLIC "${TINYUSB_DIR}/src")
  target_include_directories(clak2_tinyusb PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/inc")
  target_compile_definitions(clak2_tinyusb PUBLIC
    CFG_TUSB_MCU=OPT_MCU_STM32H7
    CFG_TUD_DWC2_SLAVE_ENABLE=1
    CFG_TUD_DWC2_DMA_ENABLE=0
  )
  target_compile_options(clak2_tinyusb PRIVATE -w)
  set_target_properties(clak2_tinyusb PROPERTIES C_EXTENSIONS ON)
  target_link_libraries(clak2_tinyusb
    PUBLIC
      clak2::stm32h7_ll
      clak2::target_lto
  )
endif()
