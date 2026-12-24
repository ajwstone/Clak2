# Compiler warnings, C++23 bare-metal/host policies, and LTO targets.

option(CLAK2_ENABLE_SANITIZERS "Enable Address and Undefined sanitizers on host" OFF)
option(CLAK2_ENABLE_COVERAGE "Enable code coverage flags for host tests" OFF)
option(CLAK2_ENABLE_LTO "Enable Full Link-Time Optimization on target non-Debug builds" ON)

set(CLAK2_DSP_PRESET "BYPASS" CACHE STRING "Default build-time DSP crossfeed preset (BYPASS, BS2B_DEFAULT, BS2B_CMOY, BS2B_JMEIER, BS2B_ITD)")
set_property(CACHE CLAK2_DSP_PRESET PROPERTY STRINGS BYPASS BS2B_DEFAULT BS2B_CMOY BS2B_JMEIER BS2B_ITD)
option(CLAK2_DSP_SOFT_CLIPPER "Enable build-time soft-knee headroom clipper by default" OFF)

if(CLAK2_DSP_PRESET STREQUAL "BYPASS")
  set(CLAK2_DSP_CROSSFEED_PRESET_ID 0)
elseif(CLAK2_DSP_PRESET STREQUAL "BS2B_DEFAULT")
  set(CLAK2_DSP_CROSSFEED_PRESET_ID 1)
elseif(CLAK2_DSP_PRESET STREQUAL "BS2B_CMOY")
  set(CLAK2_DSP_CROSSFEED_PRESET_ID 2)
elseif(CLAK2_DSP_PRESET STREQUAL "BS2B_JMEIER")
  set(CLAK2_DSP_CROSSFEED_PRESET_ID 3)
elseif(CLAK2_DSP_PRESET STREQUAL "BS2B_ITD")
  set(CLAK2_DSP_CROSSFEED_PRESET_ID 4)
else()
  message(FATAL_ERROR "Unknown CLAK2_DSP_PRESET='${CLAK2_DSP_PRESET}'. Expected one of: BYPASS, BS2B_DEFAULT, BS2B_CMOY, BS2B_JMEIER, BS2B_ITD.")
endif()

if(CLAK2_DSP_SOFT_CLIPPER)
  set(CLAK2_DSP_SOFT_CLIPPER_ID 1)
else()
  set(CLAK2_DSP_SOFT_CLIPPER_ID 0)
endif()

add_library(clak2_warnings INTERFACE)
add_library(clak2::warnings ALIAS clak2_warnings)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(clak2_warnings INTERFACE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wsign-conversion
    -Wvla
    -Wdouble-promotion
    -Wcast-qual
    -Wundef
    $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CXX_COMPILER_ID:GNU>>:-Wno-volatile>
    $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CXX_COMPILER_ID:Clang>>:-Wno-deprecated-volatile>
    $<$<CXX_COMPILER_ID:GNU>:-Wno-psabi>
    $<$<CXX_COMPILER_ID:GNU>:-Wcast-align=strict>
    $<$<CXX_COMPILER_ID:GNU>:-Wnull-dereference>
    $<$<CXX_COMPILER_ID:GNU>:-Wduplicated-cond>
    $<$<CXX_COMPILER_ID:GNU>:-Wduplicated-branches>
    $<$<CXX_COMPILER_ID:GNU>:-Wlogical-op>
    $<$<CXX_COMPILER_ID:Clang>:-Wcast-align>
    -Werror
  )
  if(CMAKE_CROSSCOMPILING)
    target_compile_options(clak2_warnings INTERFACE
      $<$<CXX_COMPILER_ID:GNU>:-Wstack-usage=1024>
      $<$<CXX_COMPILER_ID:Clang>:-Wframe-larger-than=1024>
    )
  endif()
endif()

add_library(clak2_build_options INTERFACE)
add_library(clak2::build_options ALIAS clak2_build_options)

target_compile_features(clak2_build_options INTERFACE cxx_std_23)
target_compile_definitions(clak2_build_options INTERFACE
  CLAK2_DSP_DEFAULT_CROSSFEED_PRESET=${CLAK2_DSP_CROSSFEED_PRESET_ID}
  CLAK2_DSP_DEFAULT_SOFT_CLIPPER=${CLAK2_DSP_SOFT_CLIPPER_ID}
)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(clak2_build_options INTERFACE -ffp-contract=fast)
endif()

add_library(clak2_target_lto INTERFACE)
add_library(clak2::target_lto ALIAS clak2_target_lto)

if(CMAKE_CROSSCOMPILING)
  target_compile_options(clak2_build_options INTERFACE
    -fno-math-errno
    -fno-trapping-math
    $<$<OR:$<C_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:Clang>>:-fstack-size-section>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-threadsafe-statics>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-use-cxa-atexit>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-unwind-tables>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-asynchronous-unwind-tables>
  )
  target_link_options(clak2_build_options INTERFACE
    -fno-exceptions
    -fno-rtti
  )

  if(CLAK2_ENABLE_LTO)
    target_compile_options(clak2_target_lto INTERFACE
      $<$<NOT:$<CONFIG:Debug>>:-flto=full>
    )
    target_link_options(clak2_target_lto INTERFACE
      $<$<NOT:$<CONFIG:Debug>>:-flto=full>
      $<$<NOT:$<CONFIG:Debug>>:-Wl,-mllvm,-stack-size-section>
    )
  endif()
else()
  target_compile_definitions(clak2_build_options INTERFACE CLAK2_HOST_BUILD=1)

  if(CLAK2_ENABLE_SANITIZERS)
    target_compile_options(clak2_build_options INTERFACE
      -fsanitize=address,undefined
      -fno-omit-frame-pointer
    )
    target_link_options(clak2_build_options INTERFACE
      -fsanitize=address,undefined
    )
  endif()

  if(CLAK2_ENABLE_COVERAGE)
    target_compile_options(clak2_build_options INTERFACE --coverage -O0)
    target_link_options(clak2_build_options INTERFACE --coverage)
  endif()
endif()
