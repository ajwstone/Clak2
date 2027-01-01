set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

set(CLAK2_TEST_DSP_SOURCES
  dsp/test_audio_profile.cpp
  dsp/test_audio_tile.cpp
  dsp/test_bs2b_crossfeed.cpp
  dsp/test_dsp_chain.cpp
  dsp/test_fast_math.cpp
  dsp/test_sample_conversion.cpp
  dsp/test_dsp_pipeline.cpp
  dsp/test_soft_clipper.cpp
  dsp/test_svf_eq.cpp
)

set(CLAK2_TEST_PAL_SOURCES
  pal/test_nvic_and_locks.cpp
  pal/test_sai_dma_engine.cpp
)

set(CLAK2_TEST_DRV_PWR_SVC_SOURCES
  drv/test_pcm5122.cpp
  pwr/test_power_fsm.cpp
  svc/test_dsp_command.cpp
  svc/test_preset_nvm_store.cpp
  svc/test_telemetry.cpp
  svc/test_volume_controller.cpp
  svc/test_webusb_protocol.cpp
)

set(CLAK2_TEST_USB_SOURCES
  usb/test_usb_descriptors.cpp
  usb/test_audio_source_and_callbacks.cpp
)

set(CLAK2_TEST_APP_SOURCES
  app/test_audio_stream_controller.cpp
  app/test_system_integration.cpp
)

set(CLAK2_TEST_HW_SOURCES
  hw/test_target_constants.cpp
)

set(CLAK2_TEST_SUPPORT_SOURCES
  support/test_common.cpp
  support/test_header_compliance.cpp
)

set(CLAK2_ALL_TEST_SOURCES
  ${CLAK2_TEST_DSP_SOURCES}
  ${CLAK2_TEST_PAL_SOURCES}
  ${CLAK2_TEST_DRV_PWR_SVC_SOURCES}
  ${CLAK2_TEST_USB_SOURCES}
  ${CLAK2_TEST_APP_SOURCES}
  ${CLAK2_TEST_HW_SOURCES}
  ${CLAK2_TEST_SUPPORT_SOURCES}
)

function(clak2_configure_test_target target_name)
  target_link_libraries(${target_name}
    PRIVATE
      clak2::core
      clak2::warnings
      GTest::gtest_main
  )
  target_include_directories(${target_name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
endfunction()

add_executable(clak2_host_tests ${CLAK2_ALL_TEST_SOURCES})
clak2_configure_test_target(clak2_host_tests)
include(GoogleTest)
gtest_discover_tests(clak2_host_tests)

# Dedicated optimized (-O2) host DSP verification executable with target math/FPU contraction flags
add_executable(clak2_test_dsp_fast_math ${CLAK2_TEST_DSP_SOURCES})
clak2_configure_test_target(clak2_test_dsp_fast_math)
target_compile_options(clak2_test_dsp_fast_math PRIVATE
  -O2
  -fno-math-errno
  -fno-trapping-math
  -ffp-contract=fast
)
add_test(NAME clak2_dsp_fast_math_tests COMMAND clak2_test_dsp_fast_math)

# Host-only stdin/stdout bridge for cross-language JS <-> C++ WebUSB contract tests
add_executable(clak2_webusb_bridge tools/webusb_contract_bridge.cpp)
target_link_libraries(clak2_webusb_bridge
  PRIVATE
    clak2::core
    clak2::warnings
)
