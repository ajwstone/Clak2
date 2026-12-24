#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/dsp/simple_dsp_pipeline.hpp"
#include "clak2/dsp/svf_eq.hpp"
#include "clak2/pal/vendor_bulk.hpp"
#include "clak2/platform.hpp"
#include "clak2/svc/dsp_codec.hpp"

/// @file webusb_protocol.hpp
/// @brief Zero-heap binary framed WebUSB vendor bulk DSP control protocol.

namespace clak2::svc {

inline constexpr uint8_t kWebUsbMagic0 = 'C';
inline constexpr uint8_t kWebUsbMagic1 = '2';
inline constexpr uint8_t kWebUsbProtoVer = 1U;
inline constexpr size_t kWebUsbHeaderBytes = 8U;
inline constexpr size_t kWebUsbCrcBytes = 4U;
inline constexpr size_t kWebUsbMaxPayloadBytes = 192U;
inline constexpr size_t kWebUsbBufferBytes = 256U;

static_assert(kWebUsbHeaderBytes + kWebUsbMaxPayloadBytes + kWebUsbCrcBytes <=
                  kWebUsbBufferBytes,
              "WebUSB frame buffer must hold max header + payload + CRC32");

inline constexpr size_t kWebUsbInfoPayloadBytes = 44U;
inline constexpr size_t kWebUsbDspConfigBytes = kDspConfigWireBytes;
inline constexpr size_t kWebUsbEqBandBytes = kEqBandWireBytes;
inline constexpr size_t kWebUsbGlobalBytes = kGlobalWireBytes;
inline constexpr size_t kWebUsbNvmSaveRspBytes = 9U;

inline constexpr uint8_t kWebUsbFwMajor = 2U;
inline constexpr uint8_t kWebUsbFwMinor = 1U;
inline constexpr uint8_t kWebUsbFwPatch = 0U;

inline constexpr uint16_t kWebUsbFlagHasNvm = 0x0001U;

enum class WebUsbOpcode : uint8_t {
  kGetInfo = 0x01U,
  kGetDspConfig = 0x02U,
  kSetDspConfig = 0x03U,
  kSetEqBand = 0x04U,
  kSetGlobal = 0x05U,
  kResetDsp = 0x06U,
  kNvmSave = 0x10U,
};

enum class WebUsbStatus : uint8_t {
  kOk = 0x00U,
  kBadLen = 0x01U,
  kBadArg = 0x02U,
  kUnknownOp = 0x03U,
  kNoChange = 0x04U,
  kRateLimited = 0x05U,
  kFlashError = 0x06U,
  kNotSupported = 0xFEU,
};

/// @brief Result returned by an attached NVM_SAVE handler.
struct NvmSaveOutcome {
  WebUsbStatus status{WebUsbStatus::kNotSupported};
  uint32_t writes{0U};
  uint32_t erases{0U};
};

/// @brief Non-allocating C-style callback binding for NVM_SAVE (0x10).
struct NvmSaveCallback {
  void *ctx{nullptr};
  NvmSaveOutcome (*fn)(void *ctx, const dsp::DspConfig &cfg) noexcept {nullptr};
};

/// @brief Runtime telemetry and NVM wear snapshot returned by GET_INFO (0x01).
struct WebUsbInfoSnapshot {
  uint16_t flags{0U};
  uint32_t sample_rate_hz{0U};
  bool streaming{false};
  uint8_t vol_reg{0U};
  uint8_t power_state{0U};
  uint32_t dma_cycles{0U};
  uint32_t isr_cycles{0U};
  uint32_t usb_cycles{0U};
  uint32_t stack_used_bytes{0U};
  uint32_t underruns{0U};
  uint32_t nvm_writes{0U};
  uint32_t nvm_erases{0U};
};

namespace webusb_detail {

using dsp_codec::ApplyCrossfeedCode;
using dsp_codec::ClampRoundToI16;
using dsp_codec::ClampRoundToU16;
using dsp_codec::DecodeDspConfigClamped;
using dsp_codec::DecodeEqBandClamped;
using dsp_codec::DecodeGlobalsClamped;
using dsp_codec::EncodeDspConfig;
using dsp_codec::EncodeEqBand;
using dsp_codec::EncodeGlobals;
using dsp_codec::ReadLeI16;
using dsp_codec::ReadLeU16;
using dsp_codec::ReadLeU32;
using dsp_codec::WriteLeI16;
using dsp_codec::WriteLeU16;
using dsp_codec::WriteLeU32;

inline void EncodeInfo(const WebUsbInfoSnapshot &info,
                       std::span<uint8_t> out) noexcept {
  out[0] = kWebUsbProtoVer;
  out[1] = static_cast<uint8_t>(dsp::kMaxSvfEqBands);
  WriteLeU16(out, 2U, info.flags);
  out[4] = kWebUsbFwMajor;
  out[5] = kWebUsbFwMinor;
  out[6] = kWebUsbFwPatch;
  out[7] = 0U;
  WriteLeU32(out, 8U, info.sample_rate_hz);
  out[12] = info.streaming ? 1U : 0U;
  out[13] = info.vol_reg;
  out[14] = info.power_state;
  out[15] = 0U;
  WriteLeU32(out, 16U, info.dma_cycles);
  WriteLeU32(out, 20U, info.isr_cycles);
  WriteLeU32(out, 24U, info.usb_cycles);
  WriteLeU32(out, 28U, info.stack_used_bytes);
  WriteLeU32(out, 32U, info.underruns);
  WriteLeU32(out, 36U, info.nvm_writes);
  WriteLeU32(out, 40U, info.nvm_erases);
}

[[nodiscard]] inline size_t
FinalizeFrameInPlace(WebUsbOpcode opcode, uint16_t seq, size_t payload_len,
                     std::span<uint8_t> tx_buf) noexcept {
  if (payload_len > kWebUsbMaxPayloadBytes ||
      kWebUsbHeaderBytes + payload_len + kWebUsbCrcBytes > tx_buf.size()) {
    return 0U;
  }
  tx_buf[0] = kWebUsbMagic0;
  tx_buf[1] = kWebUsbMagic1;
  tx_buf[2] = kWebUsbProtoVer;
  tx_buf[3] = static_cast<uint8_t>(opcode);
  WriteLeU16(tx_buf, 4U, seq);
  WriteLeU16(tx_buf, 6U, static_cast<uint16_t>(payload_len));
  const size_t body_len = kWebUsbHeaderBytes + payload_len;
  const uint32_t crc = ComputeCrc32(tx_buf.subspan(0U, body_len));
  WriteLeU32(tx_buf, body_len, crc);
  return body_len + kWebUsbCrcBytes;
}

[[nodiscard]] inline size_t BuildFrame(WebUsbOpcode opcode, uint16_t seq,
                                       std::span<const uint8_t> payload,
                                       std::span<uint8_t> tx_buf) noexcept {
  if (payload.size() > kWebUsbMaxPayloadBytes ||
      kWebUsbHeaderBytes + payload.size() + kWebUsbCrcBytes > tx_buf.size()) {
    return 0U;
  }
  std::copy_n(payload.begin(), payload.size(),
              tx_buf.begin() + kWebUsbHeaderBytes);
  return FinalizeFrameInPlace(opcode, seq, payload.size(), tx_buf);
}

} // namespace webusb_detail

/// @brief Zero-heap superloop WebUSB vendor bulk command service.
/// All RX/TX buffers live inside the object (constinit global in DTCM).
class WebUsbDspService {
public:
  constexpr WebUsbDspService() noexcept = default;

  WebUsbDspService(const WebUsbDspService &) = delete;
  WebUsbDspService &operator=(const WebUsbDspService &) = delete;
  WebUsbDspService(WebUsbDspService &&) = delete;
  WebUsbDspService &operator=(WebUsbDspService &&) = delete;

  template <pal::VendorBulkTransport TTransport>
  CLAK2_AXI_COLD void Poll(TTransport &transport, dsp::SimpleDspPipeline &dsp,
                           const WebUsbInfoSnapshot &info,
                           NvmSaveCallback nvm_save = {}) noexcept {
    if (!transport.IsMounted()) {
      ResetParser();
      return;
    }

    if (tx_pending_ > 0U) {
      FlushPendingTx(transport);
      if (tx_pending_ > 0U) {
        return;
      }
    }

    const size_t space = rx_buf_.size() - rx_len_;
    if (space > 0U) {
      const auto dst = std::span<uint8_t>{rx_buf_}.subspan(rx_len_, space);
      rx_len_ += transport.Read(dst);
    }

    while (rx_len_ > 0U && tx_pending_ == 0U) {
      const size_t frame_len = FindAndValidateNextFrame();
      if (frame_len == 0U) {
        break;
      }
      const auto opcode = static_cast<WebUsbOpcode>(rx_buf_[3]);
      const uint16_t seq = dsp_codec::ReadLeU16(rx_buf_, 4U);
      const uint16_t payload_len = dsp_codec::ReadLeU16(rx_buf_, 6U);
      const auto payload = std::span<const uint8_t>{rx_buf_}.subspan(
          kWebUsbHeaderBytes, payload_len);

      tx_pending_ = HandleFrame(opcode, seq, payload, dsp, info, nvm_save);
      tx_offset_ = 0U;
      ConsumeRx(frame_len);
      if (tx_pending_ > 0U) {
        FlushPendingTx(transport);
      }
    }
  }

  [[nodiscard]] constexpr size_t GetPendingTxBytes() const noexcept {
    return tx_pending_;
  }

  constexpr void ResetParser() noexcept {
    rx_len_ = 0U;
    tx_offset_ = 0U;
    tx_pending_ = 0U;
  }

private:
  void ConsumeRx(size_t count) noexcept {
    if (count >= rx_len_) {
      rx_len_ = 0U;
      return;
    }
    const size_t rem = rx_len_ - count;
    std::copy_n(rx_buf_.begin() + static_cast<ptrdiff_t>(count), rem,
                rx_buf_.begin());
    rx_len_ = rem;
  }

  [[nodiscard]] size_t FindAndValidateNextFrame() noexcept {
    while (rx_len_ >= 2U) {
      if (rx_buf_[0] == kWebUsbMagic0 && rx_buf_[1] == kWebUsbMagic1) {
        break;
      }
      ConsumeRx(1U);
    }
    if (rx_len_ < kWebUsbHeaderBytes) {
      if (rx_len_ == 1U && rx_buf_[0] != kWebUsbMagic0) {
        rx_len_ = 0U;
      }
      return 0U;
    }
    const uint8_t ver = rx_buf_[2];
    const uint16_t payload_len = dsp_codec::ReadLeU16(rx_buf_, 6U);
    if (ver != kWebUsbProtoVer || payload_len > kWebUsbMaxPayloadBytes) {
      ConsumeRx(1U);
      return 0U;
    }
    const size_t total_len =
        kWebUsbHeaderBytes + static_cast<size_t>(payload_len) + kWebUsbCrcBytes;
    if (rx_len_ < total_len) {
      return 0U;
    }
    const auto body = std::span<const uint8_t>{rx_buf_}.subspan(
        0U, kWebUsbHeaderBytes + static_cast<size_t>(payload_len));
    const uint32_t expected_crc = ComputeCrc32(body);
    const uint32_t actual_crc = dsp_codec::ReadLeU32(
        rx_buf_, kWebUsbHeaderBytes + static_cast<size_t>(payload_len));
    if (expected_crc != actual_crc) {
      ConsumeRx(1U);
      return 0U;
    }
    return total_len;
  }

  template <pal::VendorBulkTransport TTransport>
  void FlushPendingTx(TTransport &transport) noexcept {
    const auto chunk =
        std::span<const uint8_t>{tx_buf_}.subspan(tx_offset_, tx_pending_);
    const size_t written = transport.Write(chunk);
    tx_offset_ += written;
    tx_pending_ -= written;
    if (tx_pending_ == 0U) {
      tx_offset_ = 0U;
    }
    if (written > 0U) {
      transport.Flush();
    }
  }

  [[nodiscard]] static size_t StatusOnly(WebUsbStatus status,
                                         std::span<uint8_t> rsp) noexcept {
    rsp[0] = static_cast<uint8_t>(status);
    return 1U;
  }

  [[nodiscard]] static size_t HandleGetInfo(std::span<const uint8_t> payload,
                                            const WebUsbInfoSnapshot &info,
                                            std::span<uint8_t> rsp) noexcept {
    if (!payload.empty()) {
      return StatusOnly(WebUsbStatus::kBadLen, rsp);
    }
    webusb_detail::EncodeInfo(info, rsp.subspan(0U, kWebUsbInfoPayloadBytes));
    return kWebUsbInfoPayloadBytes;
  }

  [[nodiscard]] static size_t
  HandleGetDspConfig(std::span<const uint8_t> payload,
                     dsp::SimpleDspPipeline &dsp,
                     std::span<uint8_t> rsp) noexcept {
    if (!payload.empty()) {
      return StatusOnly(WebUsbStatus::kBadLen, rsp);
    }
    dsp_codec::EncodeDspConfig(dsp.GetConfig(),
                               rsp.subspan(0U, kWebUsbDspConfigBytes));
    return kWebUsbDspConfigBytes;
  }

  [[nodiscard]] static size_t
  HandleSetDspConfig(std::span<const uint8_t> payload,
                     dsp::SimpleDspPipeline &dsp, dsp::DspConfig &scratch_cfg,
                     std::span<uint8_t> rsp) noexcept {
    if (payload.size() != kWebUsbDspConfigBytes) {
      return StatusOnly(WebUsbStatus::kBadLen, rsp);
    }
    scratch_cfg = dsp.GetConfig();
    dsp_codec::DecodeDspConfigClamped(payload, scratch_cfg);
    dsp.SetConfig(scratch_cfg);
    rsp[0] = static_cast<uint8_t>(WebUsbStatus::kOk);
    dsp_codec::EncodeDspConfig(scratch_cfg,
                               rsp.subspan(1U, kWebUsbDspConfigBytes));
    return 1U + kWebUsbDspConfigBytes;
  }

  [[nodiscard]] static size_t HandleSetEqBand(std::span<const uint8_t> payload,
                                              dsp::SimpleDspPipeline &dsp,
                                              dsp::DspConfig &scratch_cfg,
                                              std::span<uint8_t> rsp) noexcept {
    if (payload.size() != kWebUsbEqBandBytes) {
      return StatusOnly(WebUsbStatus::kBadLen, rsp);
    }
    const size_t band_idx = payload[0];
    if (band_idx >= dsp::kMaxSvfEqBands) {
      return StatusOnly(WebUsbStatus::kBadArg, rsp);
    }
    // Wire SET_EQ_BAND layout: [band_idx, type, freq_hz(u16), q_x100(u16),
    // gain_x10(i16)]. Decode directly without scratch copies.
    const uint8_t raw_type = std::min<uint8_t>(payload[1], kMaxSvfFilterType);
    const auto freq_hz = std::clamp<int32_t>(dsp_codec::ReadLeU16(payload, 2U),
                                             kMinEqFreqHz, kMaxEqFreqHz);
    const auto q_x100 = std::clamp<int32_t>(dsp_codec::ReadLeU16(payload, 4U),
                                            kMinEqQx100, kMaxEqQx100);
    const auto gain_x10 =
        std::clamp<int32_t>(dsp_codec::ReadLeI16(payload, 6U),
                            kMinEqGainTenthsDb, kMaxEqGainTenthsDb);

    scratch_cfg = dsp.GetConfig();
    scratch_cfg.eq.bands[band_idx] = dsp::SvfBandParams{
        .type = static_cast<dsp::SvfFilterType>(raw_type),
        .freq_hz = static_cast<float>(freq_hz),
        .q = static_cast<float>(q_x100) * 0.01f,
        .gain_db = static_cast<float>(gain_x10) * 0.1f,
    };
    dsp.SetConfig(scratch_cfg);

    rsp[0] = static_cast<uint8_t>(WebUsbStatus::kOk);
    rsp[1] = static_cast<uint8_t>(band_idx);
    rsp[2] = raw_type;
    dsp_codec::WriteLeU16(rsp, 3U, static_cast<uint16_t>(freq_hz));
    dsp_codec::WriteLeU16(rsp, 5U, static_cast<uint16_t>(q_x100));
    dsp_codec::WriteLeI16(rsp, 7U, static_cast<int16_t>(gain_x10));
    return 1U + kWebUsbEqBandBytes;
  }

  [[nodiscard]] static size_t HandleSetGlobal(std::span<const uint8_t> payload,
                                              dsp::SimpleDspPipeline &dsp,
                                              dsp::DspConfig &scratch_cfg,
                                              std::span<uint8_t> rsp) noexcept {
    if (payload.size() != kWebUsbGlobalBytes) {
      return StatusOnly(WebUsbStatus::kBadLen, rsp);
    }
    scratch_cfg = dsp.GetConfig();
    dsp_codec::DecodeGlobalsClamped(payload, scratch_cfg);
    dsp.SetConfig(scratch_cfg);
    rsp[0] = static_cast<uint8_t>(WebUsbStatus::kOk);
    dsp_codec::EncodeGlobals(scratch_cfg, rsp.subspan(1U, kWebUsbGlobalBytes));
    return 1U + kWebUsbGlobalBytes;
  }

  [[nodiscard]] static size_t HandleResetDsp(std::span<const uint8_t> payload,
                                             dsp::SimpleDspPipeline &dsp,
                                             dsp::DspConfig &scratch_cfg,
                                             std::span<uint8_t> rsp) noexcept {
    if (!payload.empty()) {
      return StatusOnly(WebUsbStatus::kBadLen, rsp);
    }
    scratch_cfg = dsp::DspConfig{};
    dsp.SetConfig(scratch_cfg);
    rsp[0] = static_cast<uint8_t>(WebUsbStatus::kOk);
    dsp_codec::EncodeDspConfig(scratch_cfg,
                               rsp.subspan(1U, kWebUsbDspConfigBytes));
    return 1U + kWebUsbDspConfigBytes;
  }

  [[nodiscard]] static size_t HandleNvmSave(std::span<const uint8_t> payload,
                                            dsp::SimpleDspPipeline &dsp,
                                            NvmSaveCallback nvm_save,
                                            std::span<uint8_t> rsp) noexcept {
    if (!payload.empty()) {
      return StatusOnly(WebUsbStatus::kBadLen, rsp);
    }
    const NvmSaveOutcome outcome =
        (nvm_save.fn != nullptr) ? nvm_save.fn(nvm_save.ctx, dsp.GetConfig())
                                 : NvmSaveOutcome{};
    rsp[0] = static_cast<uint8_t>(outcome.status);
    dsp_codec::WriteLeU32(rsp, 1U, outcome.writes);
    dsp_codec::WriteLeU32(rsp, 5U, outcome.erases);
    return kWebUsbNvmSaveRspBytes;
  }

  [[nodiscard]] CLAK2_AXI_COLD size_t HandleFrame(
      WebUsbOpcode opcode, uint16_t seq, std::span<const uint8_t> payload,
      dsp::SimpleDspPipeline &dsp, const WebUsbInfoSnapshot &info,
      NvmSaveCallback nvm_save) noexcept {
    // tx_pending_ == 0 is guaranteed when HandleFrame runs, so write response
    // payload directly into tx_buf_ after the 8-byte header to save 192 B
    // stack.
    const auto rsp_span = std::span<uint8_t>{tx_buf_}.subspan(
        kWebUsbHeaderBytes, kWebUsbMaxPayloadBytes);
    size_t rsp_len = 0U;

    switch (opcode) {
    case WebUsbOpcode::kGetInfo:
      rsp_len = HandleGetInfo(payload, info, rsp_span);
      break;
    case WebUsbOpcode::kGetDspConfig:
      rsp_len = HandleGetDspConfig(payload, dsp, rsp_span);
      break;
    case WebUsbOpcode::kSetDspConfig:
      rsp_len = HandleSetDspConfig(payload, dsp, scratch_cfg_, rsp_span);
      break;
    case WebUsbOpcode::kSetEqBand:
      rsp_len = HandleSetEqBand(payload, dsp, scratch_cfg_, rsp_span);
      break;
    case WebUsbOpcode::kSetGlobal:
      rsp_len = HandleSetGlobal(payload, dsp, scratch_cfg_, rsp_span);
      break;
    case WebUsbOpcode::kResetDsp:
      rsp_len = HandleResetDsp(payload, dsp, scratch_cfg_, rsp_span);
      break;
    case WebUsbOpcode::kNvmSave:
      rsp_len = HandleNvmSave(payload, dsp, nvm_save, rsp_span);
      break;
    default:
      rsp_len = StatusOnly(WebUsbStatus::kUnknownOp, rsp_span);
      break;
    }

    return webusb_detail::FinalizeFrameInPlace(opcode, seq, rsp_len, tx_buf_);
  }

  std::array<uint8_t, kWebUsbBufferBytes> rx_buf_{};
  std::array<uint8_t, kWebUsbBufferBytes> tx_buf_{};
  dsp::DspConfig scratch_cfg_{};
  size_t rx_len_{0U};
  size_t tx_offset_{0U};
  size_t tx_pending_{0U};
};

} // namespace clak2::svc
