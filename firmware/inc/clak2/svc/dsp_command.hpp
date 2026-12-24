#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/dsp/bs2b_crossfeed.hpp"
#include "clak2/dsp/simple_dsp_pipeline.hpp"
#include "clak2/pal/uart.hpp"

/// @file dsp_command.hpp
/// @brief Zero-heap superloop LPUART1 RX command handler for live glitch-free
/// DSP preset A/B switching.

namespace clak2::svc {

inline constexpr size_t kMaxDspCmdBytesPerPoll = 8U;
inline constexpr size_t kDspAckLineBytes = 28U;

enum class DspCommandAction : uint8_t {
  kNone = 0,
  kConfigChanged = 1,
  kStatusQuery = 2,
};

/// @brief Applies a single ASCII command byte to `config`.
[[nodiscard]] constexpr DspCommandAction
ApplyDspCommandByte(uint8_t byte, dsp::DspConfig &config) noexcept {
  switch (byte) {
  case '0':
    config.crossfeed = dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kBypass);
    return DspCommandAction::kConfigChanged;
  case '1':
    config.crossfeed = dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kDefault);
    return DspCommandAction::kConfigChanged;
  case '2':
    config.crossfeed = dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kCMoy);
    return DspCommandAction::kConfigChanged;
  case '3':
    config.crossfeed = dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kJMeier);
    return DspCommandAction::kConfigChanged;
  case '4':
    config.crossfeed = dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kSpeakerItd);
    return DspCommandAction::kConfigChanged;
  case 'c':
  case 'C':
    config.soft_clipper.enabled = !config.soft_clipper.enabled;
    return DspCommandAction::kConfigChanged;
  case 's':
  case 'S':
    config.soft_clipper.enabled = true;
    return DspCommandAction::kConfigChanged;
  case 'x':
  case 'X':
    config.soft_clipper.enabled = false;
    return DspCommandAction::kConfigChanged;
  case '?':
    return DspCommandAction::kStatusQuery;
  default:
    return DspCommandAction::kNone;
  }
}

/// @brief Maps BS2B crossfeed params to a compact preset code (0..3, 4=custom).
[[nodiscard]] constexpr uint8_t
CrossfeedPresetCode(const dsp::Bs2bParams &cf) noexcept {
  if (!cf.enabled) {
    return 0U;
  }
  if (cf == dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kDefault)) {
    return 1U;
  }
  if (cf == dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kCMoy)) {
    return 2U;
  }
  if (cf == dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kJMeier)) {
    return 3U;
  }
  if (cf == dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kSpeakerItd)) {
    return 4U;
  }
  return 5U;
}

/// @brief Formats fixed 28-byte NDJSON ack `{"dsp_ack":1,"cf":X,"sc":Y}\n`.
[[nodiscard]] constexpr size_t
FormatDspAckLine(const dsp::DspConfig &cfg, std::span<uint8_t> out) noexcept {
  constexpr std::array<uint8_t, kDspAckLineBytes> kTemplate{
      '{', '"', 'd', 's', 'p', '_', 'a', 'c', 'k', '"', ':', '1', ',', '"',
      'c', 'f', '"', ':', '0', ',', '"', 's', 'c', '"', ':', '0', '}', '\n',
  };
  if (out.size() < kDspAckLineBytes) {
    return 0U;
  }
  for (size_t i = 0U; i < kDspAckLineBytes; ++i) {
    out[i] = kTemplate[i];
  }
  out[18U] = static_cast<uint8_t>('0' + CrossfeedPresetCode(cfg.crossfeed));
  out[25U] = static_cast<uint8_t>(cfg.soft_clipper.enabled ? '1' : '0');
  return kDspAckLineBytes;
}

/// @brief Polls up to `kMaxDspCmdBytesPerPoll` bytes in superloop context,
/// publishes any config changes lock-free to `dsp`, and emits an ack frame
/// strictly in response to recognized commands or status queries.
template <pal::UartRxDriver TUartRx, pal::UartTxDriver TUartTx>
void PollDspCommands(TUartRx &rx, TUartTx &tx,
                     dsp::SimpleDspPipeline &dsp) noexcept {
  dsp::DspConfig cfg = dsp.GetConfig();
  bool changed = false;
  bool query = false;

  for (size_t i = 0U; i < kMaxDspCmdBytesPerPoll; ++i) {
    const auto byte = rx.TryReadByte();
    if (!byte.has_value()) {
      break;
    }
    const DspCommandAction action = ApplyDspCommandByte(*byte, cfg);
    if (action == DspCommandAction::kConfigChanged) {
      changed = true;
    } else if (action == DspCommandAction::kStatusQuery) {
      query = true;
    }
  }

  if (changed) {
    dsp.SetConfig(cfg);
  }
  if (changed || query) {
    std::array<uint8_t, 32> buf{};
    const size_t n = FormatDspAckLine(cfg, buf);
    if (n > 0U) {
      (void)tx.TryEnqueue(std::span<const uint8_t>{buf}.subspan(0U, n));
    }
  }
}

} // namespace clak2::svc
