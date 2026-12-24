#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/dsp/bs2b_crossfeed.hpp"
#include "clak2/dsp/simple_dsp_pipeline.hpp"
#include "clak2/dsp/svf_eq.hpp"
#include "clak2/pal/vendor_bulk.hpp"
#include "clak2/platform.hpp"
#include "clak2/svc/dsp_command.hpp"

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
inline constexpr size_t kWebUsbDspConfigBytes = 88U;
inline constexpr size_t kWebUsbEqBandBytes = 8U;
inline constexpr size_t kWebUsbGlobalBytes = 6U;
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

/// @brief Computes standard IEEE 802.3 CRC-32 (poly 0xEDB88320) with zero LUT.
[[nodiscard]] constexpr uint32_t
ComputeCrc32(std::span<const uint8_t> data) noexcept {
  uint32_t crc = 0xFFFFFFFFUL;
  for (const uint8_t byte : data) {
    crc ^= static_cast<uint32_t>(byte);
    for (uint8_t bit = 0U; bit < 8U; ++bit) {
      const uint32_t mask = 0U - (crc & 1UL);
      crc = (crc >> 1U) ^ (0xEDB88320UL & mask);
    }
  }
  return ~crc;
}

namespace webusb_detail {

[[nodiscard]] constexpr uint16_t ReadLeU16(std::span<const uint8_t> buf,
                                           size_t off) noexcept {
  return static_cast<uint16_t>(
      static_cast<uint16_t>(buf[off]) |
      static_cast<uint16_t>(static_cast<uint16_t>(buf[off + 1U]) << 8U));
}

[[nodiscard]] constexpr int16_t ReadLeI16(std::span<const uint8_t> buf,
                                          size_t off) noexcept {
  return static_cast<int16_t>(ReadLeU16(buf, off));
}

[[nodiscard]] constexpr uint32_t ReadLeU32(std::span<const uint8_t> buf,
                                           size_t off) noexcept {
  return static_cast<uint32_t>(buf[off]) |
         (static_cast<uint32_t>(buf[off + 1U]) << 8U) |
         (static_cast<uint32_t>(buf[off + 2U]) << 16U) |
         (static_cast<uint32_t>(buf[off + 3U]) << 24U);
}

constexpr void WriteLeU16(std::span<uint8_t> buf, size_t off,
                          uint16_t val) noexcept {
  buf[off] = static_cast<uint8_t>(val & 0xFFU);
  buf[off + 1U] = static_cast<uint8_t>((val >> 8U) & 0xFFU);
}

constexpr void WriteLeI16(std::span<uint8_t> buf, size_t off,
                          int16_t val) noexcept {
  WriteLeU16(buf, off, static_cast<uint16_t>(val));
}

constexpr void WriteLeU32(std::span<uint8_t> buf, size_t off,
                          uint32_t val) noexcept {
  buf[off] = static_cast<uint8_t>(val & 0xFFU);
  buf[off + 1U] = static_cast<uint8_t>((val >> 8U) & 0xFFU);
  buf[off + 2U] = static_cast<uint8_t>((val >> 16U) & 0xFFU);
  buf[off + 3U] = static_cast<uint8_t>((val >> 24U) & 0xFFU);
}

[[nodiscard]] inline uint16_t ClampRoundToU16(float value, int32_t lo,
                                              int32_t hi) noexcept {
  const auto rounded = static_cast<int32_t>(std::lroundf(value));
  return static_cast<uint16_t>(std::clamp(rounded, lo, hi));
}

[[nodiscard]] inline int16_t ClampRoundToI16(float value, int32_t lo,
                                             int32_t hi) noexcept {
  const auto rounded = static_cast<int32_t>(std::lroundf(value));
  return static_cast<int16_t>(std::clamp(rounded, lo, hi));
}

inline void EncodeEqBand(const dsp::SvfBandParams &band,
                         std::span<uint8_t> out) noexcept {
  const auto raw_type = static_cast<uint8_t>(band.type);
  out[0] = (raw_type <= 5U) ? raw_type : 0U;
  out[1] = 0U;
  WriteLeU16(out, 2U, ClampRoundToU16(band.freq_hz, 10, 22000));
  WriteLeU16(out, 4U, ClampRoundToU16(band.q * 100.0f, 10, 2000));
  WriteLeI16(out, 6U, ClampRoundToI16(band.gain_db * 10.0f, -240, 240));
}

inline void DecodeEqBandClamped(std::span<const uint8_t> in,
                                dsp::SvfBandParams &band) noexcept {
  const uint8_t raw_type = std::min<uint8_t>(in[0], 5U);
  const auto freq_hz = std::clamp<int32_t>(ReadLeU16(in, 2U), 10, 22000);
  const auto q_x100 = std::clamp<int32_t>(ReadLeU16(in, 4U), 10, 2000);
  const auto gain_x10 = std::clamp<int32_t>(ReadLeI16(in, 6U), -240, 240);
  band = dsp::SvfBandParams{
      .type = static_cast<dsp::SvfFilterType>(raw_type),
      .freq_hz = static_cast<float>(freq_hz),
      .q = static_cast<float>(q_x100) * 0.01f,
      .gain_db = static_cast<float>(gain_x10) * 0.1f,
  };
}

inline void EncodeGlobals(const dsp::DspConfig &cfg,
                          std::span<uint8_t> out) noexcept {
  const uint8_t cf = CrossfeedPresetCode(cfg.crossfeed);
  out[0] = (cf <= 4U) ? cf : 0U;
  out[1] = cfg.soft_clipper.enabled ? 1U : 0U;
  out[2] = cfg.eq.enabled ? 1U : 0U;
  out[3] = 0U;
  WriteLeI16(out, 4U, ClampRoundToI16(cfg.eq.preamp_db * 10.0f, -240, 60));
}

inline void ApplyCrossfeedCode(uint8_t code, dsp::Bs2bParams &cf) noexcept {
  const uint8_t clamped = std::min<uint8_t>(code, 4U);
  cf = dsp::MakeBs2bPreset(static_cast<dsp::CrossfeedPreset>(clamped));
}

inline void EncodeDspConfig(const dsp::DspConfig &cfg,
                            std::span<uint8_t> out) noexcept {
  const uint8_t cf = CrossfeedPresetCode(cfg.crossfeed);
  out[0] = (cf <= 4U) ? cf : 0U;
  out[1] = cfg.soft_clipper.enabled ? 1U : 0U;
  out[2] = cfg.eq.enabled ? 1U : 0U;
  out[3] = static_cast<uint8_t>(dsp::kMaxSvfEqBands);
  WriteLeI16(out, 4U, ClampRoundToI16(cfg.eq.preamp_db * 10.0f, -240, 60));
  WriteLeU16(out, 6U, 0U);
  for (size_t i = 0U; i < dsp::kMaxSvfEqBands; ++i) {
    EncodeEqBand(cfg.eq.bands[i], out.subspan(8U + (i * kWebUsbEqBandBytes),
                                              kWebUsbEqBandBytes));
  }
}

inline void DecodeDspConfigClamped(std::span<const uint8_t> in,
                                   dsp::DspConfig &cfg) noexcept {
  ApplyCrossfeedCode(in[0], cfg.crossfeed);
  cfg.soft_clipper.enabled = (in[1] != 0U);
  cfg.eq.enabled = (in[2] != 0U);
  const auto preamp_x10 = std::clamp<int32_t>(ReadLeI16(in, 4U), -240, 60);
  cfg.eq.preamp_db = static_cast<float>(preamp_x10) * 0.1f;
  for (size_t i = 0U; i < dsp::kMaxSvfEqBands; ++i) {
    DecodeEqBandClamped(
        in.subspan(8U + (i * kWebUsbEqBandBytes), kWebUsbEqBandBytes),
        cfg.eq.bands[i]);
  }
}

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

[[nodiscard]] inline size_t BuildFrame(WebUsbOpcode opcode, uint16_t seq,
                                       std::span<const uint8_t> payload,
                                       std::span<uint8_t> tx_buf) noexcept {
  if (payload.size() > kWebUsbMaxPayloadBytes ||
      kWebUsbHeaderBytes + payload.size() + kWebUsbCrcBytes > tx_buf.size()) {
    return 0U;
  }
  tx_buf[0] = kWebUsbMagic0;
  tx_buf[1] = kWebUsbMagic1;
  tx_buf[2] = kWebUsbProtoVer;
  tx_buf[3] = static_cast<uint8_t>(opcode);
  WriteLeU16(tx_buf, 4U, seq);
  WriteLeU16(tx_buf, 6U, static_cast<uint16_t>(payload.size()));
  std::copy_n(payload.begin(), payload.size(),
              tx_buf.begin() + kWebUsbHeaderBytes);
  const size_t body_len = kWebUsbHeaderBytes + payload.size();
  const uint32_t crc = ComputeCrc32(tx_buf.subspan(0U, body_len));
  WriteLeU32(tx_buf, body_len, crc);
  return body_len + kWebUsbCrcBytes;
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

    // Flush any pending response bytes before consuming new requests.
    if (tx_pending_ > 0U) {
      FlushPendingTx(transport);
      if (tx_pending_ > 0U) {
        return;
      }
    }

    const size_t space = rx_buf_.size() - rx_len_;
    if (space > 0U) {
      const auto dst = std::span<uint8_t>{rx_buf_}.subspan(rx_len_, space);
      const size_t got = transport.Read(dst);
      rx_len_ += got;
    }

    while (rx_len_ > 0U && tx_pending_ == 0U) {
      const size_t frame_len = FindAndValidateNextFrame();
      if (frame_len == 0U) {
        break;
      }
      const auto opcode = static_cast<WebUsbOpcode>(rx_buf_[3]);
      const uint16_t seq = webusb_detail::ReadLeU16(rx_buf_, 4U);
      const uint16_t payload_len = webusb_detail::ReadLeU16(rx_buf_, 6U);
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
    const uint16_t payload_len = webusb_detail::ReadLeU16(rx_buf_, 6U);
    if (ver != kWebUsbProtoVer || payload_len > kWebUsbMaxPayloadBytes) {
      // Corrupt header: drop magic byte and resync.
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
    const uint32_t actual_crc = webusb_detail::ReadLeU32(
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

  [[nodiscard]] CLAK2_AXI_COLD size_t HandleFrame(
      WebUsbOpcode opcode, uint16_t seq, std::span<const uint8_t> payload,
      dsp::SimpleDspPipeline &dsp, const WebUsbInfoSnapshot &info,
      NvmSaveCallback nvm_save) noexcept {
    std::array<uint8_t, kWebUsbMaxPayloadBytes> rsp{};
    const auto rsp_span = std::span<uint8_t>{rsp};
    size_t rsp_len = 0U;

    switch (opcode) {
    case WebUsbOpcode::kGetInfo: {
      if (!payload.empty()) {
        rsp[0] = static_cast<uint8_t>(WebUsbStatus::kBadLen);
        rsp_len = 1U;
      } else {
        webusb_detail::EncodeInfo(
            info, rsp_span.subspan(0U, kWebUsbInfoPayloadBytes));
        rsp_len = kWebUsbInfoPayloadBytes;
      }
      break;
    }

    case WebUsbOpcode::kGetDspConfig: {
      if (!payload.empty()) {
        rsp[0] = static_cast<uint8_t>(WebUsbStatus::kBadLen);
        rsp_len = 1U;
      } else {
        webusb_detail::EncodeDspConfig(
            dsp.GetConfig(), rsp_span.subspan(0U, kWebUsbDspConfigBytes));
        rsp_len = kWebUsbDspConfigBytes;
      }
      break;
    }

    case WebUsbOpcode::kSetDspConfig: {
      if (payload.size() != kWebUsbDspConfigBytes) {
        rsp[0] = static_cast<uint8_t>(WebUsbStatus::kBadLen);
        rsp_len = 1U;
      } else {
        dsp::DspConfig cfg = dsp.GetConfig();
        webusb_detail::DecodeDspConfigClamped(payload, cfg);
        dsp.SetConfig(cfg);
        rsp[0] = static_cast<uint8_t>(WebUsbStatus::kOk);
        webusb_detail::EncodeDspConfig(
            cfg, rsp_span.subspan(1U, kWebUsbDspConfigBytes));
        rsp_len = 1U + kWebUsbDspConfigBytes;
      }
      break;
    }

    case WebUsbOpcode::kSetEqBand: {
      if (payload.size() != kWebUsbEqBandBytes) {
        rsp[0] = static_cast<uint8_t>(WebUsbStatus::kBadLen);
        rsp_len = 1U;
      } else if (payload[0] >= dsp::kMaxSvfEqBands) {
        rsp[0] = static_cast<uint8_t>(WebUsbStatus::kBadArg);
        rsp_len = 1U;
      } else {
        const size_t band_idx = payload[0];
        dsp::DspConfig cfg = dsp.GetConfig();
        // Wire SET_EQ_BAND puts band_idx at [0], type at [1]; pack canonical
        // band layout for DecodeEqBandClamped.
        std::array<uint8_t, kWebUsbEqBandBytes> band_wire{};
        band_wire[0] = payload[1];
        band_wire[1] = 0U;
        std::copy_n(payload.begin() + 2U, 6U, band_wire.begin() + 2U);
        webusb_detail::DecodeEqBandClamped(band_wire, cfg.eq.bands[band_idx]);
        dsp.SetConfig(cfg);

        rsp[0] = static_cast<uint8_t>(WebUsbStatus::kOk);
        std::array<uint8_t, kWebUsbEqBandBytes> canon{};
        webusb_detail::EncodeEqBand(cfg.eq.bands[band_idx], canon);
        rsp[1] = static_cast<uint8_t>(band_idx);
        rsp[2] = canon[0];
        std::copy_n(canon.begin() + 2U, 6U, rsp.begin() + 3U);
        rsp_len = 1U + kWebUsbEqBandBytes;
      }
      break;
    }

    case WebUsbOpcode::kSetGlobal: {
      if (payload.size() != kWebUsbGlobalBytes) {
        rsp[0] = static_cast<uint8_t>(WebUsbStatus::kBadLen);
        rsp_len = 1U;
      } else {
        dsp::DspConfig cfg = dsp.GetConfig();
        webusb_detail::ApplyCrossfeedCode(payload[0], cfg.crossfeed);
        cfg.soft_clipper.enabled = (payload[1] != 0U);
        cfg.eq.enabled = (payload[2] != 0U);
        const auto preamp_x10 = std::clamp<int32_t>(
            webusb_detail::ReadLeI16(payload, 4U), -240, 60);
        cfg.eq.preamp_db = static_cast<float>(preamp_x10) * 0.1f;
        dsp.SetConfig(cfg);
        rsp[0] = static_cast<uint8_t>(WebUsbStatus::kOk);
        webusb_detail::EncodeGlobals(cfg,
                                     rsp_span.subspan(1U, kWebUsbGlobalBytes));
        rsp_len = 1U + kWebUsbGlobalBytes;
      }
      break;
    }

    case WebUsbOpcode::kResetDsp: {
      if (!payload.empty()) {
        rsp[0] = static_cast<uint8_t>(WebUsbStatus::kBadLen);
        rsp_len = 1U;
      } else {
        const dsp::DspConfig reset_cfg{};
        dsp.SetConfig(reset_cfg);
        rsp[0] = static_cast<uint8_t>(WebUsbStatus::kOk);
        webusb_detail::EncodeDspConfig(
            reset_cfg, rsp_span.subspan(1U, kWebUsbDspConfigBytes));
        rsp_len = 1U + kWebUsbDspConfigBytes;
      }
      break;
    }

    case WebUsbOpcode::kNvmSave: {
      if (!payload.empty()) {
        rsp[0] = static_cast<uint8_t>(WebUsbStatus::kBadLen);
        rsp_len = 1U;
      } else if (nvm_save.fn != nullptr) {
        const NvmSaveOutcome outcome =
            nvm_save.fn(nvm_save.ctx, dsp.GetConfig());
        rsp[0] = static_cast<uint8_t>(outcome.status);
        webusb_detail::WriteLeU32(rsp_span, 1U, outcome.writes);
        webusb_detail::WriteLeU32(rsp_span, 5U, outcome.erases);
        rsp_len = kWebUsbNvmSaveRspBytes;
      } else {
        rsp[0] = static_cast<uint8_t>(WebUsbStatus::kNotSupported);
        webusb_detail::WriteLeU32(rsp_span, 1U, 0U);
        webusb_detail::WriteLeU32(rsp_span, 5U, 0U);
        rsp_len = kWebUsbNvmSaveRspBytes;
      }
      break;
    }

    default: {
      rsp[0] = static_cast<uint8_t>(WebUsbStatus::kUnknownOp);
      rsp_len = 1U;
      break;
    }
    }

    return webusb_detail::BuildFrame(opcode, seq, rsp_span.subspan(0U, rsp_len),
                                     tx_buf_);
  }

  std::array<uint8_t, kWebUsbBufferBytes> rx_buf_{};
  std::array<uint8_t, kWebUsbBufferBytes> tx_buf_{};
  size_t rx_len_{0U};
  size_t tx_offset_{0U};
  size_t tx_pending_{0U};
};

} // namespace clak2::svc
