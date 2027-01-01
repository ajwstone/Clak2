#pragma once

#include <concepts>
#include <cstddef>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>

#include "clak2/common.hpp"

/// @file dsp_chain.hpp
/// @brief Zero-heap variadic compile-time DSP stage concept and
/// block-processing chain.

namespace clak2::dsp {

/// @brief Concept for a portable block-wise stereo DSP stage composable in
/// DspChain.
template <typename S>
concept DspStage =
    std::default_initializable<S> &&
    std::default_initializable<typename S::Params> &&
    std::default_initializable<typename S::Coeffs> &&
    std::is_trivially_copyable_v<typename S::Coeffs> &&
    requires(S &stage, const typename S::Params &params,
             const typename S::Coeffs &coeffs, std::span<StereoFrame> frames,
             float sample_rate_hz) {
      {
        S::ComputeCoeffs(params, sample_rate_hz)
      } noexcept -> std::same_as<typename S::Coeffs>;
      { stage.Reset() } noexcept -> std::same_as<void>;
      { stage.ProcessBlock(frames, coeffs) } noexcept -> std::same_as<void>;
      {
        stage.ProcessBlockFinite(frames, coeffs)
      } noexcept -> std::same_as<void>;
    };

/// @brief Zero-heap, compile-time block-wise variadic DSP stage chain.
///
/// Stage 0 executes `ProcessBlock()` to sanitize the input boundary once; all
/// subsequent stages execute `ProcessBlockFinite()` to avoid redundant
/// FPU-to-GPR NaN/Inf round-trips while keeping each stage's full 32-register
/// budget intact for Cortex-M7 unrolling and L/R interleaving.
template <DspStage... Stages> class DspChain {
public:
  static_assert(sizeof...(Stages) > 0U,
                "DspChain requires at least one DSP stage");

  static constexpr size_t kStageCount = sizeof...(Stages);

  using ParamsTuple = std::tuple<typename Stages::Params...>;
  using CoeffsTuple = std::tuple<typename Stages::Coeffs...>;

  [[nodiscard]] static CoeffsTuple
  CompileCoeffs(const ParamsTuple &params, float sample_rate_hz) noexcept {
    return CompileCoeffsImpl(params, sample_rate_hz,
                             std::index_sequence_for<Stages...>{});
  }

  constexpr void Reset() noexcept {
    std::apply([](Stages &...stage) noexcept { (stage.Reset(), ...); },
               stages_);
  }

  constexpr void ProcessBlock(std::span<StereoFrame> frames,
                              const CoeffsTuple &coeffs) noexcept {
    ProcessAll(frames, coeffs, std::index_sequence_for<Stages...>{});
  }

  /// @brief Runs every stage via `ProcessBlockFinite()` when input samples are
  /// guaranteed finite (e.g. unpacked directly from integer PCM).
  constexpr void ProcessBlockFinite(std::span<StereoFrame> frames,
                                    const CoeffsTuple &coeffs) noexcept {
    ProcessAllFinite(frames, coeffs, std::index_sequence_for<Stages...>{});
  }

  template <size_t I> [[nodiscard]] constexpr auto &GetStage() noexcept {
    return std::get<I>(stages_);
  }

  template <size_t I>
  [[nodiscard]] constexpr const auto &GetStage() const noexcept {
    return std::get<I>(stages_);
  }

private:
  template <size_t... Is>
  [[nodiscard]] static CoeffsTuple
  CompileCoeffsImpl(const ParamsTuple &params, float sample_rate_hz,
                    std::index_sequence<Is...> /*seq*/) noexcept {
    return CoeffsTuple{
        Stages::ComputeCoeffs(std::get<Is>(params), sample_rate_hz)...};
  }

  template <size_t I>
  constexpr void ProcessStage(std::span<StereoFrame> frames,
                              const CoeffsTuple &coeffs) noexcept {
    if constexpr (I == 0U) {
      std::get<0U>(stages_).ProcessBlock(frames, std::get<0U>(coeffs));
    } else {
      std::get<I>(stages_).ProcessBlockFinite(frames, std::get<I>(coeffs));
    }
  }

  template <size_t... Is>
  constexpr void ProcessAll(std::span<StereoFrame> frames,
                            const CoeffsTuple &coeffs,
                            std::index_sequence<Is...> /*seq*/) noexcept {
    (ProcessStage<Is>(frames, coeffs), ...);
  }

  template <size_t... Is>
  constexpr void ProcessAllFinite(std::span<StereoFrame> frames,
                                  const CoeffsTuple &coeffs,
                                  std::index_sequence<Is...> /*seq*/) noexcept {
    (std::get<Is>(stages_).ProcessBlockFinite(frames, std::get<Is>(coeffs)),
     ...);
  }

  std::tuple<Stages...> stages_{};
};

} // namespace clak2::dsp
