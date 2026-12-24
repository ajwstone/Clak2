#include "clak2/dsp/simple_dsp_pipeline.hpp"

#include <atomic>
#include <cstdint>

#include "clak2/dsp/bs2b_crossfeed.hpp"
#include "clak2/dsp/soft_clipper.hpp"
#include "clak2/dsp/svf_eq.hpp"
#include "clak2/platform.hpp"

/// @file dsp_coeffs.cpp
/// @brief Cold superloop DSP coefficient compilation compiled at -Os (outside
/// CLAK2_DSP_SOURCES -O3) to avoid unrolling SvfEq<10> and inflating stack.

namespace clak2::dsp {

CLAK2_AXI_COLD void SimpleDspPipeline::PublishCompiledCoeffs() noexcept {
  const auto active = active_slot_.load(std::memory_order_relaxed);
  const auto next = static_cast<uint8_t>(active ^ 1U);
  const auto rate_f = static_cast<float>(sample_rate_hz_);

  auto &slot = coeff_slots_[next];
  std::get<0U>(slot) = DcBlocker::ComputeCoeffs(DcBlockerParams{}, rate_f);
  SvfEq<kMaxSvfEqBands>::ComputeCoeffsInto(std::get<1U>(slot),
                                           current_config_.eq, rate_f);
  std::get<2U>(slot) =
      Bs2bCrossfeed::ComputeCoeffs(current_config_.crossfeed, rate_f);
  std::get<3U>(slot) =
      SoftClipper::ComputeCoeffs(current_config_.soft_clipper, rate_f);
  active_slot_.store(next, std::memory_order_release);
}

CLAK2_AXI_COLD void
SimpleDspPipeline::SetSampleRate(uint32_t sample_rate_hz) noexcept {
  if (sample_rate_hz == 0U) {
    return;
  }
  sample_rate_hz_ = sample_rate_hz;
  PublishCompiledCoeffs();
}

CLAK2_AXI_COLD void
SimpleDspPipeline::SetConfig(const DspConfig &config) noexcept {
  current_config_ = config;
  PublishCompiledCoeffs();
}

CLAK2_AXI_COLD void
SimpleDspPipeline::Configure(uint32_t sample_rate_hz,
                             const DspConfig &config) noexcept {
  if (sample_rate_hz != 0U) {
    sample_rate_hz_ = sample_rate_hz;
  }
  current_config_ = config;
  PublishCompiledCoeffs();
}

} // namespace clak2::dsp
