#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

#include "clak2/dsp/bs2b_crossfeed.hpp"
#include "clak2/dsp/dsp_pipeline.hpp"
#include "clak2/dsp/svf_eq.hpp"
#include "clak2/pal/uart.hpp"
#include "clak2/platform.hpp"
#include "clak2/svc/dsp_codec.hpp"

/// @file dsp_command.hpp
/// @brief Zero-heap superloop LPUART1 RX command handler for live glitch-free
/// DSP preset A/B switching and 10-band SVF EQ loading.

namespace clak2::svc {

inline constexpr size_t kMaxDspCmdBytesPerPoll = 16U;
inline constexpr size_t kDspLineBufferBytes = 48U;

enum class DspCommandAction : uint8_t {
  kNone = 0,
  kConfigChanged = 1,
  kStatusQuery = 2,
};

namespace detail {

[[nodiscard]] constexpr bool EqLit(const char *data, size_t len,
                                   const char *lit, size_t lit_len) noexcept {
  if (len != lit_len) {
    return false;
  }
  for (size_t i = 0U; i < len; ++i) {
    if (data[i] != lit[i]) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] constexpr bool StartsWith2(const char *data, size_t len, char c0,
                                         char c1) noexcept {
  return len >= 2U && data[0U] == c0 && data[1U] == c1;
}

[[nodiscard]] constexpr bool ParseInt32Field(const char *data, size_t len,
                                             int32_t &out_val) noexcept {
  if (len == 0U) {
    return false;
  }
  size_t idx = 0U;
  bool negative = false;
  if (data[0U] == '-') {
    negative = true;
    idx = 1U;
  } else if (data[0U] == '+') {
    idx = 1U;
  }
  if (idx >= len) {
    return false;
  }
  constexpr uint32_t kMaxAbs = 1'000'000U;
  uint32_t acc = 0U;
  for (; idx < len; ++idx) {
    const char ch = data[idx];
    if (ch < '0' || ch > '9') {
      return false;
    }
    acc = (acc * 10U) + static_cast<uint32_t>(ch - '0');
    if (acc > kMaxAbs) {
      return false;
    }
  }
  const auto signed_val = static_cast<int32_t>(acc);
  out_val = negative ? -signed_val : signed_val;
  return true;
}

[[nodiscard]] constexpr bool NextCsvInt32(const char *&data, size_t &len,
                                          int32_t &out_val) noexcept {
  size_t comma = 0U;
  while (comma < len && data[comma] != ',') {
    ++comma;
  }
  if (!ParseInt32Field(data, comma, out_val)) {
    return false;
  }
  if (comma < len) {
    data += comma + 1U;
    len -= comma + 1U;
  } else {
    data += len;
    len = 0U;
  }
  return true;
}

constexpr void AppendLiteral(char *&ptr, const char *end,
                             std::string_view text) noexcept {
  for (const char ch : text) {
    if (ptr >= end) {
      return;
    }
    *ptr++ = ch;
  }
}

constexpr bool AppendUint(char *&ptr, const char *end,
                          uint32_t value) noexcept {
  std::array<char, 10> digits{};
  size_t len = 0U;
  do {
    digits[len++] = static_cast<char>('0' + (value % 10U));
    value /= 10U;
  } while (value > 0U && len < digits.size());
  while (len > 0U) {
    if (ptr >= end) {
      return false;
    }
    *ptr++ = digits[--len];
  }
  return true;
}

} // namespace detail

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
  case 'e':
  case 'E':
    config.eq.enabled = !config.eq.enabled;
    return DspCommandAction::kConfigChanged;
  case '?':
    return DspCommandAction::kStatusQuery;
  default:
    return DspCommandAction::kNone;
  }
}

/// @brief Parses a `:`-prefixed EQ command line (without leading `:` or
/// trailing newline) into `config`. Leaves `config` untouched on invalid input.
[[nodiscard]] CLAK2_AXI_COLD inline DspCommandAction
ApplyDspCommandLine(std::string_view line, dsp::DspConfig &config) noexcept {
  const char *data = line.data();
  const size_t len = line.size();
  if (detail::EqLit(data, len, "E0", 2U)) {
    config.eq.enabled = false;
    return DspCommandAction::kConfigChanged;
  }
  if (detail::EqLit(data, len, "E1", 2U)) {
    config.eq.enabled = true;
    return DspCommandAction::kConfigChanged;
  }
  if (detail::EqLit(data, len, "ER", 2U)) {
    config.eq.preamp_db = 0.0f;
    config.eq.bands.fill(dsp::SvfBandParams{});
    return DspCommandAction::kConfigChanged;
  }
  if (detail::StartsWith2(data, len, 'E', 'P')) {
    int32_t tenths_db = 0;
    if (!detail::ParseInt32Field(data + 2U, len - 2U, tenths_db) ||
        tenths_db < kMinEqPreampTenthsDb || tenths_db > kMaxEqPreampTenthsDb) {
      return DspCommandAction::kNone;
    }
    config.eq.preamp_db = static_cast<float>(tenths_db) * kInvTenthsDbScale;
    return DspCommandAction::kConfigChanged;
  }
  if (detail::StartsWith2(data, len, 'E', 'B')) {
    const char *rest = data + 2U;
    size_t rest_len = len - 2U;
    int32_t idx = 0;
    int32_t type = 0;
    int32_t freq_hz = 0;
    int32_t q_x100 = 0;
    int32_t gain_x10 = 0;
    if (!detail::NextCsvInt32(rest, rest_len, idx) ||
        !detail::NextCsvInt32(rest, rest_len, type) ||
        !detail::NextCsvInt32(rest, rest_len, freq_hz) ||
        !detail::NextCsvInt32(rest, rest_len, q_x100) ||
        !detail::NextCsvInt32(rest, rest_len, gain_x10) || rest_len != 0U) {
      return DspCommandAction::kNone;
    }
    if (idx < 0 || std::cmp_greater_equal(idx, dsp::kMaxSvfEqBands) ||
        type < 0 || std::cmp_greater(type, kMaxSvfFilterType) ||
        freq_hz < kMinEqFreqHz || freq_hz > kMaxEqFreqHz ||
        q_x100 < kMinEqQx100 || q_x100 > kMaxEqQx100 ||
        gain_x10 < kMinEqGainTenthsDb || gain_x10 > kMaxEqGainTenthsDb) {
      return DspCommandAction::kNone;
    }
    config.eq.bands[static_cast<size_t>(idx)] = dsp::SvfBandParams{
        .type = static_cast<dsp::SvfFilterType>(type),
        .freq_hz = static_cast<float>(freq_hz),
        .q = static_cast<float>(q_x100) * kInvHundredthsQScale,
        .gain_db = static_cast<float>(gain_x10) * kInvTenthsDbScale,
    };
    return DspCommandAction::kConfigChanged;
  }
  return DspCommandAction::kNone;
}

/// @brief Counts configured non-bypass EQ bands.
[[nodiscard]] constexpr uint8_t CountConfiguredEqBands(
    const dsp::SvfEqParams<dsp::kMaxSvfEqBands> &eq) noexcept {
  uint8_t count = 0U;
  for (const auto &band : eq.bands) {
    if (band.type != dsp::SvfFilterType::kBypass) {
      ++count;
    }
  }
  return count;
}

/// @brief Formats NDJSON ack `{"dsp_ack":1,"cf":X,"sc":Y,"eq":Z,"nb":N}\n`.
[[nodiscard]] inline size_t FormatDspAckLine(const dsp::DspConfig &cfg,
                                             std::span<uint8_t> out) noexcept {
  constexpr size_t kMinAckCapacity = 48U;
  if (out.size() < kMinAckCapacity) {
    return 0U;
  }

  auto *begin = reinterpret_cast<char *>(out.data());
  char *ptr = begin;
  char *end = begin + out.size();

  detail::AppendLiteral(ptr, end, R"({"dsp_ack":1,"cf":)");
  if (!detail::AppendUint(ptr, end, CrossfeedPresetCode(cfg.crossfeed))) {
    return 0U;
  }
  detail::AppendLiteral(ptr, end, R"(,"sc":)");
  if (!detail::AppendUint(ptr, end, cfg.soft_clipper.enabled ? 1U : 0U)) {
    return 0U;
  }
  detail::AppendLiteral(ptr, end, R"(,"eq":)");
  if (!detail::AppendUint(ptr, end, cfg.eq.enabled ? 1U : 0U)) {
    return 0U;
  }
  detail::AppendLiteral(ptr, end, R"(,"nb":)");
  if (!detail::AppendUint(ptr, end, CountConfiguredEqBands(cfg.eq))) {
    return 0U;
  }
  detail::AppendLiteral(ptr, end, "}\n");
  return static_cast<size_t>(ptr - begin);
}

/// @brief Stateful zero-heap superloop command processor handling both instant
/// single-byte A/B keys and `:`-prefixed EQ configuration lines.
class DspCommandProcessor {
public:
  constexpr DspCommandProcessor() noexcept = default;
  DspCommandProcessor(const DspCommandProcessor &) = delete;
  DspCommandProcessor &operator=(const DspCommandProcessor &) = delete;
  DspCommandProcessor(DspCommandProcessor &&) = delete;
  DspCommandProcessor &operator=(DspCommandProcessor &&) = delete;

  template <pal::UartRxDriver TUartRx, pal::UartTxDriver TUartTx>
  CLAK2_AXI_COLD void Poll(TUartRx &rx, TUartTx &tx,
                           dsp::DspPipeline &dsp) noexcept {
    scratch_cfg_ = dsp.GetConfig();
    bool changed = false;
    bool query = false;

    for (size_t i = 0U; i < kMaxDspCmdBytesPerPoll; ++i) {
      const auto byte_opt = rx.TryReadByte();
      if (!byte_opt.has_value()) {
        break;
      }
      const uint8_t byte = *byte_opt;

      DspCommandAction action = DspCommandAction::kNone;
      if (!in_line_) {
        if (byte == ':') {
          in_line_ = true;
          line_len_ = 0U;
        } else {
          action = ApplyDspCommandByte(byte, scratch_cfg_);
        }
      } else if (byte == '\n' || byte == '\r') {
        action = ApplyDspCommandLine(
            std::string_view{line_buf_.data(), line_len_}, scratch_cfg_);
        in_line_ = false;
        line_len_ = 0U;
      } else if (line_len_ >= kDspLineBufferBytes) {
        // Overflow: drop malformed line cleanly and resync.
        in_line_ = false;
        line_len_ = 0U;
      } else {
        line_buf_[line_len_++] = static_cast<char>(byte);
      }

      if (action == DspCommandAction::kConfigChanged) {
        changed = true;
      } else if (action == DspCommandAction::kStatusQuery) {
        query = true;
      }
    }

    if (changed) {
      dsp.SetConfig(scratch_cfg_);
    }
    if (changed || query) {
      const size_t n = FormatDspAckLine(scratch_cfg_, ack_buf_);
      if (n > 0U) {
        (void)tx.TryEnqueue(std::span<const uint8_t>{ack_buf_}.subspan(0U, n));
      }
    }
  }

private:
  dsp::DspConfig scratch_cfg_{};
  std::array<uint8_t, 64> ack_buf_{};
  std::array<char, kDspLineBufferBytes> line_buf_{};
  size_t line_len_{0U};
  bool in_line_{false};
};

} // namespace clak2::svc
