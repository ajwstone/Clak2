#include "clak2/svc/webusb_protocol.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "clak2/dsp/bs2b_crossfeed.hpp"
#include "clak2/dsp/dsp_pipeline.hpp"
#include "clak2/dsp/soft_clipper.hpp"
#include "clak2/dsp/svf_eq.hpp"
#include "clak2/pal/vendor_bulk.hpp"

namespace clak2::svc {
namespace {

class MockVendorBulkTransport {
public:
  bool mounted{true};
  size_t max_read_chunk{256U};
  size_t max_write_chunk{256U};
  std::vector<uint8_t> rx_queue{};
  std::vector<uint8_t> tx_log{};
  size_t flush_count{0U};

  [[nodiscard]] bool IsMounted() const noexcept { return mounted; }

  [[nodiscard]] size_t Read(std::span<uint8_t> dst) noexcept {
    if (!mounted || rx_queue.empty() || dst.empty()) {
      return 0U;
    }
    const size_t n = std::min({dst.size(), rx_queue.size(), max_read_chunk});
    std::copy_n(rx_queue.begin(), n, dst.begin());
    rx_queue.erase(rx_queue.begin(),
                   rx_queue.begin() + static_cast<std::ptrdiff_t>(n));
    return n;
  }

  [[nodiscard]] size_t Write(std::span<const uint8_t> src) noexcept {
    if (!mounted || src.empty()) {
      return 0U;
    }
    const size_t n = std::min(src.size(), max_write_chunk);
    tx_log.insert(tx_log.end(), src.begin(),
                  src.begin() + static_cast<std::ptrdiff_t>(n));
    return n;
  }

  void Flush() noexcept { ++flush_count; }
};

static_assert(pal::VendorBulkTransport<MockVendorBulkTransport>);

struct DecodedFrame {
  uint8_t version{0U};
  WebUsbOpcode opcode{WebUsbOpcode::kGetInfo};
  uint16_t seq{0U};
  std::vector<uint8_t> payload{};
};

[[nodiscard]] std::vector<uint8_t>
MakeFrame(WebUsbOpcode opcode, uint16_t seq,
          std::span<const uint8_t> payload = {}) {
  std::array<uint8_t, kWebUsbBufferBytes> buf{};
  const size_t n = webusb_detail::BuildFrame(opcode, seq, payload, buf);
  EXPECT_GT(n, 0U);
  return {buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(n)};
}

void AppendBytes(std::vector<uint8_t> &dst, std::span<const uint8_t> src) {
  dst.insert(dst.end(), src.begin(), src.end());
}

[[nodiscard]] std::vector<DecodedFrame>
DecodeAllFrames(std::span<const uint8_t> stream) {
  std::vector<DecodedFrame> frames{};
  size_t offset = 0U;
  while (offset < stream.size()) {
    const auto rem = stream.subspan(offset);
    EXPECT_GE(rem.size(), kWebUsbHeaderBytes + kWebUsbCrcBytes);
    if (rem.size() < kWebUsbHeaderBytes + kWebUsbCrcBytes) {
      break;
    }
    EXPECT_EQ(rem[0], kWebUsbMagic0);
    EXPECT_EQ(rem[1], kWebUsbMagic1);
    const uint8_t ver = rem[2];
    const auto op = static_cast<WebUsbOpcode>(rem[3]);
    const uint16_t seq = dsp_codec::ReadLeU16(rem, 4U);
    const uint16_t payload_len = dsp_codec::ReadLeU16(rem, 6U);
    EXPECT_LE(payload_len, kWebUsbMaxPayloadBytes);
    const size_t total_len =
        kWebUsbHeaderBytes + static_cast<size_t>(payload_len) + kWebUsbCrcBytes;
    EXPECT_GE(rem.size(), total_len);
    if (rem.size() < total_len) {
      break;
    }
    const uint32_t expected_crc =
        ComputeCrc32(rem.subspan(0U, kWebUsbHeaderBytes + payload_len));
    const uint32_t actual_crc =
        dsp_codec::ReadLeU32(rem, kWebUsbHeaderBytes + payload_len);
    EXPECT_EQ(actual_crc, expected_crc);

    DecodedFrame decoded{
        .version = ver,
        .opcode = op,
        .seq = seq,
        .payload = {rem.begin() +
                        static_cast<std::ptrdiff_t>(kWebUsbHeaderBytes),
                    rem.begin() + static_cast<std::ptrdiff_t>(
                                      kWebUsbHeaderBytes + payload_len)},
    };
    frames.push_back(decoded);
    offset += total_len;
  }
  return frames;
}

[[nodiscard]] DecodedFrame DecodeSingleFrame(std::span<const uint8_t> stream) {
  const auto frames = DecodeAllFrames(stream);
  EXPECT_EQ(frames.size(), 1U);
  if (frames.empty()) {
    return DecodedFrame{};
  }
  return frames.front();
}

[[nodiscard]] std::array<uint8_t, kWebUsbEqBandBytes>
MakeCanonBandWire(uint8_t type, uint16_t freq_hz, uint16_t q_x100,
                  int16_t gain_x10) noexcept {
  std::array<uint8_t, kWebUsbEqBandBytes> out{};
  out[0] = type;
  out[1] = 0U;
  dsp_codec::WriteLeU16(out, 2U, freq_hz);
  dsp_codec::WriteLeU16(out, 4U, q_x100);
  dsp_codec::WriteLeI16(out, 6U, gain_x10);
  return out;
}

[[nodiscard]] std::array<uint8_t, kWebUsbEqBandBytes>
MakeSetEqBandWire(uint8_t band_idx, uint8_t type, uint16_t freq_hz,
                  uint16_t q_x100, int16_t gain_x10) noexcept {
  std::array<uint8_t, kWebUsbEqBandBytes> out{};
  out[0] = band_idx;
  out[1] = type;
  dsp_codec::WriteLeU16(out, 2U, freq_hz);
  dsp_codec::WriteLeU16(out, 4U, q_x100);
  dsp_codec::WriteLeI16(out, 6U, gain_x10);
  return out;
}

[[nodiscard]] std::array<uint8_t, kWebUsbGlobalBytes>
MakeGlobalWire(uint8_t cf_code, uint8_t soft_clipper, uint8_t eq_enabled,
               int16_t preamp_x10) noexcept {
  std::array<uint8_t, kWebUsbGlobalBytes> out{};
  out[0] = cf_code;
  out[1] = soft_clipper;
  out[2] = eq_enabled;
  out[3] = 0U;
  dsp_codec::WriteLeI16(out, 4U, preamp_x10);
  return out;
}

TEST(WebUsbProtocolTest, ComputeCrc32MatchesStandardIeee8023Vectors) {
  constexpr std::string_view kCheckStr = "123456789";
  constexpr std::array<uint8_t, 9> kCheckBytes{
      static_cast<uint8_t>(kCheckStr[0]), static_cast<uint8_t>(kCheckStr[1]),
      static_cast<uint8_t>(kCheckStr[2]), static_cast<uint8_t>(kCheckStr[3]),
      static_cast<uint8_t>(kCheckStr[4]), static_cast<uint8_t>(kCheckStr[5]),
      static_cast<uint8_t>(kCheckStr[6]), static_cast<uint8_t>(kCheckStr[7]),
      static_cast<uint8_t>(kCheckStr[8]),
  };
  static_assert(ComputeCrc32(kCheckBytes) == 0xCBF43926UL);
  static_assert(ComputeCrc32(std::span<const uint8_t>{}) == 0x00000000UL);

  EXPECT_EQ(ComputeCrc32(kCheckBytes), 0xCBF43926UL);
  EXPECT_EQ(ComputeCrc32(std::span<const uint8_t>{}), 0x00000000UL);
}

TEST(WebUsbProtocolTest, UnmountedTransportResetsParserAndEmitsNoTx) {
  MockVendorBulkTransport transport{};
  dsp::DspPipeline dsp{};
  const WebUsbInfoSnapshot info{};
  WebUsbDspService svc{};

  // Feed half a header while mounted so rx_len_ becomes non-zero.
  const auto info_req = MakeFrame(WebUsbOpcode::kGetInfo, 0x0011U);
  transport.rx_queue.assign(info_req.begin(), info_req.begin() + 4);
  svc.Poll(transport, dsp, info);
  EXPECT_TRUE(transport.tx_log.empty());
  EXPECT_EQ(svc.GetPendingTxBytes(), 0U);

  // Unmounting discards buffered partial RX and does not touch rx_queue.
  transport.mounted = false;
  transport.rx_queue = MakeFrame(WebUsbOpcode::kGetInfo, 0x0022U);
  svc.Poll(transport, dsp, info);
  EXPECT_TRUE(transport.tx_log.empty());
  EXPECT_EQ(transport.flush_count, 0U);
  EXPECT_EQ(transport.rx_queue.size(), kWebUsbHeaderBytes + kWebUsbCrcBytes);

  // Remounting parses the queued frame cleanly without partial-header poison.
  transport.mounted = true;
  svc.Poll(transport, dsp, info);
  const auto rsp = DecodeSingleFrame(transport.tx_log);
  EXPECT_EQ(rsp.opcode, WebUsbOpcode::kGetInfo);
  EXPECT_EQ(rsp.seq, 0x0022U);
  EXPECT_EQ(rsp.payload.size(), kWebUsbInfoPayloadBytes);

  // Also verify unmount mid-TX clears pending TX state.
  transport.tx_log.clear();
  transport.max_write_chunk = 10U;
  transport.rx_queue = MakeFrame(WebUsbOpcode::kGetInfo, 0x0033U);
  svc.Poll(transport, dsp, info);
  EXPECT_GT(svc.GetPendingTxBytes(), 0U);
  transport.mounted = false;
  svc.Poll(transport, dsp, info);
  EXPECT_EQ(svc.GetPendingTxBytes(), 0U);
}

TEST(WebUsbProtocolTest, GetInfoReturnsAllFieldsAndRejectsNonEmptyPayload) {
  MockVendorBulkTransport transport{};
  dsp::DspPipeline dsp{};
  WebUsbDspService svc{};

  const WebUsbInfoSnapshot info{
      .flags = 0xA55AU,
      .sample_rate_hz = 96000U,
      .streaming = true,
      .vol_reg = 0x3CU,
      .power_state = 3U,
      .dma_cycles = 111111U,
      .isr_cycles = 22222U,
      .usb_cycles = 33333U,
      .stack_used_bytes = 2048U,
      .underruns = 7U,
      .nvm_writes = 12U,
      .nvm_erases = 4U,
  };

  transport.rx_queue = MakeFrame(WebUsbOpcode::kGetInfo, 0x1234U);
  svc.Poll(transport, dsp, info);

  const auto rsp = DecodeSingleFrame(transport.tx_log);
  EXPECT_EQ(rsp.version, kWebUsbProtoVer);
  EXPECT_EQ(rsp.opcode, WebUsbOpcode::kGetInfo);
  EXPECT_EQ(rsp.seq, 0x1234U);
  ASSERT_EQ(rsp.payload.size(), kWebUsbInfoPayloadBytes);

  const std::span<const uint8_t> p{rsp.payload};
  EXPECT_EQ(p[0], kWebUsbProtoVer);
  EXPECT_EQ(p[1], static_cast<uint8_t>(dsp::kMaxSvfEqBands));
  EXPECT_EQ(dsp_codec::ReadLeU16(p, 2U), 0xA55AU);
  EXPECT_EQ(p[4], kWebUsbFwMajor);
  EXPECT_EQ(p[5], kWebUsbFwMinor);
  EXPECT_EQ(p[6], kWebUsbFwPatch);
  EXPECT_EQ(p[7], 0U);
  EXPECT_EQ(dsp_codec::ReadLeU32(p, 8U), 96000U);
  EXPECT_EQ(p[12], 1U);
  EXPECT_EQ(p[13], 0x3CU);
  EXPECT_EQ(p[14], 3U);
  EXPECT_EQ(p[15], 0U);
  EXPECT_EQ(dsp_codec::ReadLeU32(p, 16U), 111111U);
  EXPECT_EQ(dsp_codec::ReadLeU32(p, 20U), 22222U);
  EXPECT_EQ(dsp_codec::ReadLeU32(p, 24U), 33333U);
  EXPECT_EQ(dsp_codec::ReadLeU32(p, 28U), 2048U);
  EXPECT_EQ(dsp_codec::ReadLeU32(p, 32U), 7U);
  EXPECT_EQ(dsp_codec::ReadLeU32(p, 36U), 12U);
  EXPECT_EQ(dsp_codec::ReadLeU32(p, 40U), 4U);

  // Also verify streaming == false -> 0U.
  transport.tx_log.clear();
  WebUsbInfoSnapshot idle_info = info;
  idle_info.streaming = false;
  transport.rx_queue = MakeFrame(WebUsbOpcode::kGetInfo, 0x1235U);
  svc.Poll(transport, dsp, idle_info);
  const auto idle_rsp = DecodeSingleFrame(transport.tx_log);
  ASSERT_EQ(idle_rsp.payload.size(), kWebUsbInfoPayloadBytes);
  EXPECT_EQ(idle_rsp.payload[12], 0U);

  // Non-empty payload returns kBadLen.
  transport.tx_log.clear();
  const std::array<uint8_t, 1> bad_payload{0x55U};
  transport.rx_queue = MakeFrame(WebUsbOpcode::kGetInfo, 0x1236U, bad_payload);
  svc.Poll(transport, dsp, info);
  const auto err_rsp = DecodeSingleFrame(transport.tx_log);
  EXPECT_EQ(err_rsp.seq, 0x1236U);
  ASSERT_EQ(err_rsp.payload.size(), 1U);
  EXPECT_EQ(err_rsp.payload[0], static_cast<uint8_t>(WebUsbStatus::kBadLen));
}

TEST(WebUsbProtocolTest, GetDspConfigRoundTripsDefaultsAllPresetsAndBadLen) {
  MockVendorBulkTransport transport{};
  dsp::DspPipeline dsp{};
  const WebUsbInfoSnapshot info{};
  WebUsbDspService svc{};

  // Default config round-trip.
  transport.rx_queue = MakeFrame(WebUsbOpcode::kGetDspConfig, 1U);
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(rsp.payload.size(), kWebUsbDspConfigBytes);
    EXPECT_EQ(rsp.payload[0], 0U);
    EXPECT_EQ(rsp.payload[1], 0U);
    EXPECT_EQ(rsp.payload[2], 0U);
    EXPECT_EQ(rsp.payload[3], static_cast<uint8_t>(dsp::kMaxSvfEqBands));
    EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, 4U), 0);
    EXPECT_EQ(dsp_codec::ReadLeU16(rsp.payload, 6U), 0U);
    for (size_t i = 0U; i < dsp::kMaxSvfEqBands; ++i) {
      const size_t off = 8U + (i * kWebUsbEqBandBytes);
      EXPECT_EQ(rsp.payload[off], 0U);
      EXPECT_EQ(rsp.payload[off + 1U], 0U);
      EXPECT_EQ(dsp_codec::ReadLeU16(rsp.payload, off + 2U), 1000U);
      EXPECT_EQ(dsp_codec::ReadLeU16(rsp.payload, off + 4U), 71U);
      EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, off + 6U), 0);
    }
  }

  // Test all 5 crossfeed presets (0..4), soft clipper, EQ enable, preamp, and
  // all 6 filter types across the 10 bands.
  dsp::DspConfig cfg{};
  cfg.soft_clipper.enabled = true;
  cfg.eq.enabled = true;
  cfg.eq.preamp_db = -3.5f;
  const std::array<dsp::SvfFilterType, 10> band_types{
      dsp::SvfFilterType::kBypass,    dsp::SvfFilterType::kBell,
      dsp::SvfFilterType::kLowShelf,  dsp::SvfFilterType::kHighShelf,
      dsp::SvfFilterType::kLowPass,   dsp::SvfFilterType::kHighPass,
      dsp::SvfFilterType::kBell,      dsp::SvfFilterType::kLowShelf,
      dsp::SvfFilterType::kHighShelf, dsp::SvfFilterType::kLowPass,
  };
  for (size_t i = 0U; i < dsp::kMaxSvfEqBands; ++i) {
    cfg.eq.bands[i] = dsp::SvfBandParams{
        .type = band_types[i],
        .freq_hz = static_cast<float>(50U + (i * 1000U)),
        .q = 0.50f + (static_cast<float>(i) * 0.25f),
        .gain_db = -6.0f + (static_cast<float>(i) * 1.5f),
    };
  }

  const std::array<dsp::CrossfeedPreset, 5> presets{
      dsp::CrossfeedPreset::kBypass,     dsp::CrossfeedPreset::kDefault,
      dsp::CrossfeedPreset::kCMoy,       dsp::CrossfeedPreset::kJMeier,
      dsp::CrossfeedPreset::kSpeakerItd,
  };
  for (uint8_t code = 0U; code < 5U; ++code) {
    cfg.crossfeed = dsp::MakeBs2bPreset(presets[code]);
    dsp.SetConfig(cfg);
    transport.tx_log.clear();
    transport.rx_queue = MakeFrame(WebUsbOpcode::kGetDspConfig,
                                   static_cast<uint16_t>(10U + code));
    svc.Poll(transport, dsp, info);
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(rsp.payload.size(), kWebUsbDspConfigBytes);
    EXPECT_EQ(rsp.payload[0], code);
    EXPECT_EQ(rsp.payload[1], 1U);
    EXPECT_EQ(rsp.payload[2], 1U);
    EXPECT_EQ(rsp.payload[3], 10U);
    EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, 4U), -35);
    for (size_t i = 0U; i < dsp::kMaxSvfEqBands; ++i) {
      const size_t off = 8U + (i * kWebUsbEqBandBytes);
      EXPECT_EQ(rsp.payload[off], static_cast<uint8_t>(band_types[i]));
      EXPECT_EQ(dsp_codec::ReadLeU16(rsp.payload, off + 2U), 50U + (i * 1000U));
      EXPECT_EQ(dsp_codec::ReadLeU16(rsp.payload, off + 4U), 50U + (i * 25U));
      EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, off + 6U),
                -60 + static_cast<int16_t>(i * 15U));
    }
  }

  // Custom crossfeed (code 5) and out-of-range SvfFilterType fall back to 0 on
  // wire encoding.
  cfg.crossfeed =
      dsp::Bs2bParams{.enabled = true, .fcut_hz = 950.0f, .feed_db = 5.0f};
  cfg.eq.bands[0].type = static_cast<dsp::SvfFilterType>(9U);
  dsp.SetConfig(cfg);
  transport.tx_log.clear();
  transport.rx_queue = MakeFrame(WebUsbOpcode::kGetDspConfig, 20U);
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(rsp.payload.size(), kWebUsbDspConfigBytes);
    EXPECT_EQ(rsp.payload[0], 0U);
    EXPECT_EQ(rsp.payload[8], 0U);
  }

  // Non-empty payload returns kBadLen.
  transport.tx_log.clear();
  const std::array<uint8_t, 2> bad_payload{0x01U, 0x02U};
  transport.rx_queue = MakeFrame(WebUsbOpcode::kGetDspConfig, 21U, bad_payload);
  svc.Poll(transport, dsp, info);
  const auto err_rsp = DecodeSingleFrame(transport.tx_log);
  ASSERT_EQ(err_rsp.payload.size(), 1U);
  EXPECT_EQ(err_rsp.payload[0], static_cast<uint8_t>(WebUsbStatus::kBadLen));
}

TEST(WebUsbProtocolTest, SetDspConfigWritesClampsAndChecksLength) {
  MockVendorBulkTransport transport{};
  dsp::DspPipeline dsp{};
  const WebUsbInfoSnapshot info{};
  WebUsbDspService svc{};

  // Valid 88-byte write.
  std::array<uint8_t, kWebUsbDspConfigBytes> req{};
  req[0] = 2U; // kCMoy
  req[1] = 1U;
  req[2] = 1U;
  req[3] = 10U;
  dsp_codec::WriteLeI16(req, 4U, -45); // -4.5 dB
  for (size_t i = 0U; i < dsp::kMaxSvfEqBands; ++i) {
    const auto band = MakeCanonBandWire(
        static_cast<uint8_t>(i % 6U), static_cast<uint16_t>(100U + (i * 500U)),
        static_cast<uint16_t>(70U + (i * 10U)),
        static_cast<int16_t>(-50 + static_cast<int16_t>(i * 15U)));
    std::copy_n(band.begin(), kWebUsbEqBandBytes,
                req.begin() +
                    static_cast<std::ptrdiff_t>(8U + (i * kWebUsbEqBandBytes)));
  }

  transport.rx_queue = MakeFrame(WebUsbOpcode::kSetDspConfig, 100U, req);
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    EXPECT_EQ(rsp.opcode, WebUsbOpcode::kSetDspConfig);
    EXPECT_EQ(rsp.seq, 100U);
    ASSERT_EQ(rsp.payload.size(), 1U + kWebUsbDspConfigBytes);
    EXPECT_EQ(rsp.payload[0], static_cast<uint8_t>(WebUsbStatus::kOk));
    EXPECT_EQ(rsp.payload[1], 2U);
    EXPECT_EQ(rsp.payload[2], 1U);
    EXPECT_EQ(rsp.payload[3], 1U);
    EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, 5U), -45);

    const auto &got = dsp.GetConfig();
    EXPECT_EQ(got.crossfeed, dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kCMoy));
    EXPECT_TRUE(got.soft_clipper.enabled);
    EXPECT_TRUE(got.eq.enabled);
    EXPECT_FLOAT_EQ(got.eq.preamp_db, -4.5f);
    EXPECT_EQ(got.eq.bands[1].type, dsp::SvfFilterType::kBell);
    EXPECT_FLOAT_EQ(got.eq.bands[1].freq_hz, 600.0f);
    EXPECT_FLOAT_EQ(got.eq.bands[1].q, 0.80f);
    EXPECT_FLOAT_EQ(got.eq.bands[1].gain_db, -3.5f);
  }

  // Out-of-range fields are clamped canonically.
  std::array<uint8_t, kWebUsbDspConfigBytes> clamp_req{};
  clamp_req[0] = 99U; // -> 4 (kSpeakerItd)
  clamp_req[1] = 7U;  // -> true
  clamp_req[2] = 0U;  // -> false
  clamp_req[3] = 99U;
  dsp_codec::WriteLeI16(clamp_req, 4U, -500); // -> -240 (-24.0 dB)

  const auto b0 = MakeCanonBandWire(9U, 5U, 1U, -500); // 5, 10, 10, -240
  const auto b1 =
      MakeCanonBandWire(5U, 40000U, 9999U, 500); // 5, 22000, 2000, 240
  std::copy_n(b0.begin(), kWebUsbEqBandBytes, clamp_req.begin() + 8);
  std::copy_n(b1.begin(), kWebUsbEqBandBytes, clamp_req.begin() + 16);

  transport.tx_log.clear();
  transport.rx_queue = MakeFrame(WebUsbOpcode::kSetDspConfig, 101U, clamp_req);
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(rsp.payload.size(), 1U + kWebUsbDspConfigBytes);
    EXPECT_EQ(rsp.payload[0], static_cast<uint8_t>(WebUsbStatus::kOk));
    EXPECT_EQ(rsp.payload[1], 4U);
    EXPECT_EQ(rsp.payload[2], 1U);
    EXPECT_EQ(rsp.payload[3], 0U);
    EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, 5U), -240);

    // Band 0 clamped low.
    EXPECT_EQ(rsp.payload[9], 5U);
    EXPECT_EQ(dsp_codec::ReadLeU16(rsp.payload, 11U), 10U);
    EXPECT_EQ(dsp_codec::ReadLeU16(rsp.payload, 13U), 10U);
    EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, 15U), -240);

    // Band 1 clamped high.
    EXPECT_EQ(rsp.payload[17], 5U);
    EXPECT_EQ(dsp_codec::ReadLeU16(rsp.payload, 19U), 22000U);
    EXPECT_EQ(dsp_codec::ReadLeU16(rsp.payload, 21U), 2000U);
    EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, 23U), 240);

    const auto &got = dsp.GetConfig();
    EXPECT_EQ(got.crossfeed,
              dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kSpeakerItd));
    EXPECT_FLOAT_EQ(got.eq.preamp_db, -24.0f);
    EXPECT_EQ(got.eq.bands[0].type, dsp::SvfFilterType::kHighPass);
    EXPECT_FLOAT_EQ(got.eq.bands[0].freq_hz, 10.0f);
    EXPECT_FLOAT_EQ(got.eq.bands[0].q, 0.10f);
    EXPECT_FLOAT_EQ(got.eq.bands[0].gain_db, -24.0f);
    EXPECT_FLOAT_EQ(got.eq.bands[1].freq_hz, 22000.0f);
    EXPECT_FLOAT_EQ(got.eq.bands[1].q, 20.0f);
    EXPECT_FLOAT_EQ(got.eq.bands[1].gain_db, 24.0f);
  }

  // Preamp upper clamp (+500 -> +60).
  dsp_codec::WriteLeI16(clamp_req, 4U, 500);
  transport.tx_log.clear();
  transport.rx_queue = MakeFrame(WebUsbOpcode::kSetDspConfig, 102U, clamp_req);
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(rsp.payload.size(), 1U + kWebUsbDspConfigBytes);
    EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, 5U), 60);
    EXPECT_FLOAT_EQ(dsp.GetConfig().eq.preamp_db, 6.0f);
  }

  // Wrong payload lengths return kBadLen.
  for (const size_t bad_len : {size_t{87U}, size_t{89U}}) {
    transport.tx_log.clear();
    std::vector<uint8_t> wrong(bad_len, 0U);
    transport.rx_queue = MakeFrame(WebUsbOpcode::kSetDspConfig, 103U, wrong);
    svc.Poll(transport, dsp, info);
    const auto err = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(err.payload.size(), 1U);
    EXPECT_EQ(err.payload[0], static_cast<uint8_t>(WebUsbStatus::kBadLen));
  }
}

TEST(WebUsbProtocolTest, SetEqBandUpdatesClampsAndChecksArgsAndLength) {
  MockVendorBulkTransport transport{};
  dsp::DspPipeline dsp{};
  const WebUsbInfoSnapshot info{};
  WebUsbDspService svc{};

  // Valid band 3 update.
  const auto req = MakeSetEqBandWire(3U, 2U, 120U, 71U, 45);
  transport.rx_queue = MakeFrame(WebUsbOpcode::kSetEqBand, 200U, req);
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(rsp.payload.size(), 1U + kWebUsbEqBandBytes);
    EXPECT_EQ(rsp.payload[0], static_cast<uint8_t>(WebUsbStatus::kOk));
    EXPECT_EQ(rsp.payload[1], 3U);
    EXPECT_EQ(rsp.payload[2], 2U);
    EXPECT_EQ(dsp_codec::ReadLeU16(rsp.payload, 3U), 120U);
    EXPECT_EQ(dsp_codec::ReadLeU16(rsp.payload, 5U), 71U);
    EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, 7U), 45);

    const auto &b3 = dsp.GetConfig().eq.bands[3];
    EXPECT_EQ(b3.type, dsp::SvfFilterType::kLowShelf);
    EXPECT_FLOAT_EQ(b3.freq_hz, 120.0f);
    EXPECT_FLOAT_EQ(b3.q, 0.71f);
    EXPECT_FLOAT_EQ(b3.gain_db, 4.5f);
  }

  // Clamped band 9 update (low & high).
  transport.tx_log.clear();
  const auto clamp_low = MakeSetEqBandWire(9U, 9U, 5U, 1U, -500);
  transport.rx_queue = MakeFrame(WebUsbOpcode::kSetEqBand, 201U, clamp_low);
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(rsp.payload.size(), 1U + kWebUsbEqBandBytes);
    EXPECT_EQ(rsp.payload[0], static_cast<uint8_t>(WebUsbStatus::kOk));
    EXPECT_EQ(rsp.payload[1], 9U);
    EXPECT_EQ(rsp.payload[2], 5U);
    EXPECT_EQ(dsp_codec::ReadLeU16(rsp.payload, 3U), 10U);
    EXPECT_EQ(dsp_codec::ReadLeU16(rsp.payload, 5U), 10U);
    EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, 7U), -240);
  }

  transport.tx_log.clear();
  const auto clamp_high = MakeSetEqBandWire(9U, 1U, 40000U, 9999U, 500);
  transport.rx_queue = MakeFrame(WebUsbOpcode::kSetEqBand, 202U, clamp_high);
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(rsp.payload.size(), 1U + kWebUsbEqBandBytes);
    EXPECT_EQ(rsp.payload[0], static_cast<uint8_t>(WebUsbStatus::kOk));
    EXPECT_EQ(rsp.payload[1], 9U);
    EXPECT_EQ(rsp.payload[2], 1U);
    EXPECT_EQ(dsp_codec::ReadLeU16(rsp.payload, 3U), 22000U);
    EXPECT_EQ(dsp_codec::ReadLeU16(rsp.payload, 5U), 2000U);
    EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, 7U), 240);
  }

  // band_idx >= 10 returns kBadArg and leaves config unchanged.
  const dsp::DspConfig snapshot = dsp.GetConfig();
  for (const uint8_t bad_idx : {uint8_t{10U}, uint8_t{255U}}) {
    transport.tx_log.clear();
    const auto bad_req = MakeSetEqBandWire(bad_idx, 1U, 1000U, 100U, 30);
    transport.rx_queue = MakeFrame(WebUsbOpcode::kSetEqBand, 203U, bad_req);
    svc.Poll(transport, dsp, info);
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(rsp.payload.size(), 1U);
    EXPECT_EQ(rsp.payload[0], static_cast<uint8_t>(WebUsbStatus::kBadArg));
    EXPECT_EQ(dsp.GetConfig(), snapshot);
  }

  // Wrong length returns kBadLen.
  for (const size_t bad_len : {size_t{7U}, size_t{9U}}) {
    transport.tx_log.clear();
    std::vector<uint8_t> wrong(bad_len, 0U);
    transport.rx_queue = MakeFrame(WebUsbOpcode::kSetEqBand, 204U, wrong);
    svc.Poll(transport, dsp, info);
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(rsp.payload.size(), 1U);
    EXPECT_EQ(rsp.payload[0], static_cast<uint8_t>(WebUsbStatus::kBadLen));
  }
}

TEST(WebUsbProtocolTest, SetGlobalUpdatesClampsAndChecksLength) {
  MockVendorBulkTransport transport{};
  dsp::DspPipeline dsp{};
  const WebUsbInfoSnapshot info{};
  WebUsbDspService svc{};

  const auto req = MakeGlobalWire(3U, 1U, 1U, -65);
  transport.rx_queue = MakeFrame(WebUsbOpcode::kSetGlobal, 300U, req);
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(rsp.payload.size(), 1U + kWebUsbGlobalBytes);
    EXPECT_EQ(rsp.payload[0], static_cast<uint8_t>(WebUsbStatus::kOk));
    EXPECT_EQ(rsp.payload[1], 3U);
    EXPECT_EQ(rsp.payload[2], 1U);
    EXPECT_EQ(rsp.payload[3], 1U);
    EXPECT_EQ(rsp.payload[4], 0U);
    EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, 5U), -65);

    const auto &got = dsp.GetConfig();
    EXPECT_EQ(got.crossfeed,
              dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kJMeier));
    EXPECT_TRUE(got.soft_clipper.enabled);
    EXPECT_TRUE(got.eq.enabled);
    EXPECT_FLOAT_EQ(got.eq.preamp_db, -6.5f);
  }

  // Clamp crossfeed 99->4, preamp -500->-240 and 500->60.
  transport.tx_log.clear();
  const auto clamp_low = MakeGlobalWire(99U, 0U, 0U, -500);
  transport.rx_queue = MakeFrame(WebUsbOpcode::kSetGlobal, 301U, clamp_low);
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(rsp.payload.size(), 1U + kWebUsbGlobalBytes);
    EXPECT_EQ(rsp.payload[1], 4U);
    EXPECT_EQ(rsp.payload[2], 0U);
    EXPECT_EQ(rsp.payload[3], 0U);
    EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, 5U), -240);
    EXPECT_EQ(dsp.GetConfig().crossfeed,
              dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kSpeakerItd));
    EXPECT_FLOAT_EQ(dsp.GetConfig().eq.preamp_db, -24.0f);
  }

  transport.tx_log.clear();
  const auto clamp_high = MakeGlobalWire(1U, 1U, 1U, 500);
  transport.rx_queue = MakeFrame(WebUsbOpcode::kSetGlobal, 302U, clamp_high);
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(rsp.payload.size(), 1U + kWebUsbGlobalBytes);
    EXPECT_EQ(rsp.payload[1], 1U);
    EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, 5U), 60);
    EXPECT_FLOAT_EQ(dsp.GetConfig().eq.preamp_db, 6.0f);
  }

  // EncodeGlobals fallback for custom crossfeed (> 4).
  dsp::DspConfig custom_cfg{};
  custom_cfg.crossfeed =
      dsp::Bs2bParams{.enabled = true, .fcut_hz = 850.0f, .feed_db = 5.5f};
  std::array<uint8_t, kWebUsbGlobalBytes> encoded_globals{};
  dsp_codec::EncodeGlobals(custom_cfg, encoded_globals);
  EXPECT_EQ(encoded_globals[0], 0U);

  // Wrong payload lengths return kBadLen.
  for (const size_t bad_len : {size_t{5U}, size_t{7U}}) {
    transport.tx_log.clear();
    std::vector<uint8_t> wrong(bad_len, 0U);
    transport.rx_queue = MakeFrame(WebUsbOpcode::kSetGlobal, 303U, wrong);
    svc.Poll(transport, dsp, info);
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(rsp.payload.size(), 1U);
    EXPECT_EQ(rsp.payload[0], static_cast<uint8_t>(WebUsbStatus::kBadLen));
  }
}

TEST(WebUsbProtocolTest, ResetDspRestoresDefaultsAndRejectsNonEmptyPayload) {
  MockVendorBulkTransport transport{};
  dsp::DspPipeline dsp{};
  const WebUsbInfoSnapshot info{};
  WebUsbDspService svc{};

  dsp::DspConfig dirty{};
  dirty.crossfeed = dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kSpeakerItd);
  dirty.soft_clipper.enabled = true;
  dirty.eq.enabled = true;
  dirty.eq.preamp_db = -5.0f;
  dirty.eq.bands[0] = dsp::SvfBandParams{
      .type = dsp::SvfFilterType::kBell,
      .freq_hz = 2500.0f,
      .q = 2.0f,
      .gain_db = 6.0f,
  };
  dsp.SetConfig(dirty);

  transport.rx_queue = MakeFrame(WebUsbOpcode::kResetDsp, 400U);
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    ASSERT_EQ(rsp.payload.size(), 1U + kWebUsbDspConfigBytes);
    EXPECT_EQ(rsp.payload[0], static_cast<uint8_t>(WebUsbStatus::kOk));
    EXPECT_EQ(rsp.payload[1], 0U);
    EXPECT_EQ(rsp.payload[2], 0U);
    EXPECT_EQ(rsp.payload[3], 0U);
    EXPECT_EQ(dsp_codec::ReadLeI16(rsp.payload, 5U), 0);
    EXPECT_EQ(dsp.GetConfig(), dsp::DspConfig{});
  }

  transport.tx_log.clear();
  const std::array<uint8_t, 1> non_empty{0x01U};
  transport.rx_queue = MakeFrame(WebUsbOpcode::kResetDsp, 401U, non_empty);
  svc.Poll(transport, dsp, info);
  const auto err = DecodeSingleFrame(transport.tx_log);
  ASSERT_EQ(err.payload.size(), 1U);
  EXPECT_EQ(err.payload[0], static_cast<uint8_t>(WebUsbStatus::kBadLen));
}

TEST(WebUsbProtocolTest, NvmSaveReturnsNotSupportedAndRejectsNonEmptyPayload) {
  MockVendorBulkTransport transport{};
  dsp::DspPipeline dsp{};
  const WebUsbInfoSnapshot info{};
  WebUsbDspService svc{};

  transport.rx_queue = MakeFrame(WebUsbOpcode::kNvmSave, 500U);
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    EXPECT_EQ(rsp.opcode, WebUsbOpcode::kNvmSave);
    EXPECT_EQ(rsp.seq, 500U);
    ASSERT_EQ(rsp.payload.size(), kWebUsbNvmSaveRspBytes);
    EXPECT_EQ(rsp.payload[0],
              static_cast<uint8_t>(WebUsbStatus::kNotSupported));
    EXPECT_EQ(dsp_codec::ReadLeU32(rsp.payload, 1U), 0U);
    EXPECT_EQ(dsp_codec::ReadLeU32(rsp.payload, 5U), 0U);
  }

  transport.tx_log.clear();
  const std::array<uint8_t, 1> non_empty{0x00U};
  transport.rx_queue = MakeFrame(WebUsbOpcode::kNvmSave, 501U, non_empty);
  svc.Poll(transport, dsp, info);
  const auto err = DecodeSingleFrame(transport.tx_log);
  ASSERT_EQ(err.payload.size(), 1U);
  EXPECT_EQ(err.payload[0], static_cast<uint8_t>(WebUsbStatus::kBadLen));
}

TEST(WebUsbProtocolTest, NvmSaveWithCallbackForwardsStatusWritesAndErases) {
  struct NvmCallbackSpy {
    NvmSaveOutcome outcome{};
    dsp::DspConfig captured_cfg{};
    uint32_t call_count{0U};
  };

  const auto on_nvm_save =
      +[](void *ctx, const dsp::DspConfig &cfg) noexcept -> NvmSaveOutcome {
    auto *spy = static_cast<NvmCallbackSpy *>(ctx);
    spy->captured_cfg = cfg;
    ++spy->call_count;
    return spy->outcome;
  };

  MockVendorBulkTransport transport{};
  dsp::DspPipeline dsp{};
  dsp::DspConfig custom_cfg{};
  custom_cfg.crossfeed = dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kJMeier);
  custom_cfg.soft_clipper.enabled = true;
  custom_cfg.eq.enabled = true;
  custom_cfg.eq.preamp_db = -3.5f;
  custom_cfg.eq.bands[2] = dsp::SvfBandParams{
      .type = dsp::SvfFilterType::kBell,
      .freq_hz = 2000.0f,
      .q = 1.50f,
      .gain_db = 4.0f,
  };
  dsp.SetConfig(custom_cfg);

  const WebUsbInfoSnapshot info{.flags = kWebUsbFlagHasNvm};
  WebUsbDspService svc{};
  NvmCallbackSpy spy{};
  const NvmSaveCallback cb{.ctx = &spy, .fn = on_nvm_save};

  struct Case {
    WebUsbStatus status;
    uint32_t writes;
    uint32_t erases;
    uint16_t seq;
  };

  const std::array<Case, 4> cases{{
      {.status = WebUsbStatus::kOk, .writes = 1U, .erases = 0U, .seq = 510U},
      {.status = WebUsbStatus::kNoChange,
       .writes = 1U,
       .erases = 0U,
       .seq = 511U},
      {.status = WebUsbStatus::kRateLimited,
       .writes = 65U,
       .erases = 2U,
       .seq = 512U},
      {.status = WebUsbStatus::kFlashError,
       .writes = 129U,
       .erases = 4U,
       .seq = 513U},
  }};

  for (size_t i = 0U; i < cases.size(); ++i) {
    spy.outcome = NvmSaveOutcome{
        .status = cases[i].status,
        .writes = cases[i].writes,
        .erases = cases[i].erases,
    };
    transport.tx_log.clear();
    transport.rx_queue = MakeFrame(WebUsbOpcode::kNvmSave, cases[i].seq);
    svc.Poll(transport, dsp, info, cb);

    const auto rsp = DecodeSingleFrame(transport.tx_log);
    EXPECT_EQ(rsp.opcode, WebUsbOpcode::kNvmSave);
    EXPECT_EQ(rsp.seq, cases[i].seq);
    ASSERT_EQ(rsp.payload.size(), kWebUsbNvmSaveRspBytes);
    EXPECT_EQ(rsp.payload[0], static_cast<uint8_t>(cases[i].status));
    EXPECT_EQ(dsp_codec::ReadLeU32(rsp.payload, 1U), cases[i].writes);
    EXPECT_EQ(dsp_codec::ReadLeU32(rsp.payload, 5U), cases[i].erases);
    EXPECT_EQ(spy.call_count, static_cast<uint32_t>(i + 1U));
    EXPECT_EQ(spy.captured_cfg, custom_cfg);
  }

  // Non-empty payload still returns kBadLen without invoking callback.
  transport.tx_log.clear();
  const std::array<uint8_t, 1> non_empty{0x01U};
  transport.rx_queue = MakeFrame(WebUsbOpcode::kNvmSave, 514U, non_empty);
  svc.Poll(transport, dsp, info, cb);
  const auto err = DecodeSingleFrame(transport.tx_log);
  ASSERT_EQ(err.payload.size(), 1U);
  EXPECT_EQ(err.payload[0], static_cast<uint8_t>(WebUsbStatus::kBadLen));
  EXPECT_EQ(spy.call_count, 4U);
}

TEST(WebUsbProtocolTest, GetInfoReportsHasNvmFlagBit) {
  MockVendorBulkTransport transport{};
  dsp::DspPipeline dsp{};
  WebUsbDspService svc{};

  const WebUsbInfoSnapshot info{
      .flags = kWebUsbFlagHasNvm,
      .nvm_writes = 65U,
      .nvm_erases = 2U,
  };
  transport.rx_queue = MakeFrame(WebUsbOpcode::kGetInfo, 520U);
  svc.Poll(transport, dsp, info);

  const auto rsp = DecodeSingleFrame(transport.tx_log);
  EXPECT_EQ(rsp.opcode, WebUsbOpcode::kGetInfo);
  EXPECT_EQ(rsp.seq, 520U);
  ASSERT_EQ(rsp.payload.size(), kWebUsbInfoPayloadBytes);
  const uint16_t flags = dsp_codec::ReadLeU16(rsp.payload, 2U);
  EXPECT_NE(flags & kWebUsbFlagHasNvm, 0U);
  EXPECT_EQ(flags, kWebUsbFlagHasNvm);
  EXPECT_EQ(dsp_codec::ReadLeU32(rsp.payload, 36U), 65U);
  EXPECT_EQ(dsp_codec::ReadLeU32(rsp.payload, 40U), 2U);
}

TEST(WebUsbProtocolTest, UnknownOpcodeReturnsUnknownOpStatus) {
  MockVendorBulkTransport transport{};
  dsp::DspPipeline dsp{};
  const WebUsbInfoSnapshot info{};
  WebUsbDspService svc{};

  const std::array<uint8_t, 3> payload{0xAAU, 0xBBU, 0xCCU};
  transport.rx_queue =
      MakeFrame(static_cast<WebUsbOpcode>(0x7FU), 600U, payload);
  svc.Poll(transport, dsp, info);

  const auto rsp = DecodeSingleFrame(transport.tx_log);
  EXPECT_EQ(static_cast<uint8_t>(rsp.opcode), 0x7FU);
  EXPECT_EQ(rsp.seq, 600U);
  ASSERT_EQ(rsp.payload.size(), 1U);
  EXPECT_EQ(rsp.payload[0], static_cast<uint8_t>(WebUsbStatus::kUnknownOp));
}

TEST(WebUsbProtocolTest, ChunkedRxPartialTxAndBackToBackFramesWork) {
  MockVendorBulkTransport transport{};
  dsp::DspPipeline dsp{};
  const WebUsbInfoSnapshot info{};
  WebUsbDspService svc{};

  // 13-byte RX chunking on a 100-byte SET_DSP_CONFIG frame.
  std::array<uint8_t, kWebUsbDspConfigBytes> set_payload{};
  set_payload[0] = 1U;
  set_payload[2] = 1U;
  set_payload[3] = 10U;
  transport.max_read_chunk = 13U;
  transport.rx_queue =
      MakeFrame(WebUsbOpcode::kSetDspConfig, 700U, set_payload);

  for (int i = 0; i < 7; ++i) {
    svc.Poll(transport, dsp, info);
    EXPECT_TRUE(transport.tx_log.empty());
  }
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    EXPECT_EQ(rsp.seq, 700U);
    ASSERT_EQ(rsp.payload.size(), 1U + kWebUsbDspConfigBytes);
    EXPECT_EQ(rsp.payload[0], static_cast<uint8_t>(WebUsbStatus::kOk));
  }

  // 64-byte USB bulk RX chunking + 17-byte partial TX flushing + backpressure.
  transport.tx_log.clear();
  transport.flush_count = 0U;
  transport.max_read_chunk = 64U;
  transport.max_write_chunk = 17U;
  const auto f1 = MakeFrame(WebUsbOpcode::kGetDspConfig, 701U);
  const auto f2 = MakeFrame(WebUsbOpcode::kGetInfo, 702U);
  AppendBytes(transport.rx_queue, f1);
  AppendBytes(transport.rx_queue, f2);

  // First Poll processes f1 (100-byte response: 8 header + 88 payload + 4 CRC)
  // and writes first 17 bytes.
  svc.Poll(transport, dsp, info);
  EXPECT_EQ(transport.tx_log.size(), 17U);
  EXPECT_EQ(svc.GetPendingTxBytes(), 100U - 17U);
  EXPECT_EQ(transport.flush_count, 1U);

  // Zero-byte write window does not increment flush_count or consume f2.
  transport.max_write_chunk = 0U;
  svc.Poll(transport, dsp, info);
  EXPECT_EQ(transport.tx_log.size(), 17U);
  EXPECT_EQ(svc.GetPendingTxBytes(), 100U - 17U);
  EXPECT_EQ(transport.flush_count, 1U);

  // Resume 17-byte partial writes until both f1 and f2 responses finish.
  transport.max_write_chunk = 17U;
  for (int i = 0;
       i < 12 && (svc.GetPendingTxBytes() > 0U || !transport.rx_queue.empty());
       ++i) {
    svc.Poll(transport, dsp, info);
  }
  EXPECT_EQ(svc.GetPendingTxBytes(), 0U);
  EXPECT_TRUE(transport.rx_queue.empty());

  const auto both = DecodeAllFrames(transport.tx_log);
  ASSERT_EQ(both.size(), 2U);
  EXPECT_EQ(both[0].opcode, WebUsbOpcode::kGetDspConfig);
  EXPECT_EQ(both[0].seq, 701U);
  EXPECT_EQ(both[1].opcode, WebUsbOpcode::kGetInfo);
  EXPECT_EQ(both[1].seq, 702U);

  // Multiple back-to-back frames in a single RX read with full TX capacity.
  transport.tx_log.clear();
  transport.max_read_chunk = 256U;
  transport.max_write_chunk = 256U;
  const auto g_req = MakeGlobalWire(4U, 1U, 0U, -10);
  AppendBytes(transport.rx_queue,
              MakeFrame(WebUsbOpcode::kSetGlobal, 710U, g_req));
  AppendBytes(transport.rx_queue, MakeFrame(WebUsbOpcode::kGetInfo, 711U));
  AppendBytes(transport.rx_queue, MakeFrame(WebUsbOpcode::kNvmSave, 712U));
  svc.Poll(transport, dsp, info);
  const auto three = DecodeAllFrames(transport.tx_log);
  ASSERT_EQ(three.size(), 3U);
  EXPECT_EQ(three[0].seq, 710U);
  EXPECT_EQ(three[1].seq, 711U);
  EXPECT_EQ(three[2].seq, 712U);
}

TEST(WebUsbProtocolTest, GarbageBadVersionOversizedAndBadCrcResyncCleanly) {
  MockVendorBulkTransport transport{};
  dsp::DspPipeline dsp{};
  const WebUsbInfoSnapshot info{};
  WebUsbDspService svc{};

  // Single non-'C' byte discarded immediately under 1-byte chunking, followed
  // by a valid frame starting with 'C'.
  transport.max_read_chunk = 1U;
  transport.rx_queue.push_back(0xAAU);
  AppendBytes(transport.rx_queue, MakeFrame(WebUsbOpcode::kGetInfo, 800U));
  for (size_t i = 0U; i < 16U; ++i) {
    svc.Poll(transport, dsp, info);
  }
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    EXPECT_EQ(rsp.seq, 800U);
  }

  // Garbage prefix (0xAA, 0xBB, 'C', 'X') resyncs into valid frame.
  transport.tx_log.clear();
  transport.max_read_chunk = 256U;
  const std::array<uint8_t, 4> garbage{0xAAU, 0xBBU, kWebUsbMagic0, 'X'};
  AppendBytes(transport.rx_queue, garbage);
  AppendBytes(transport.rx_queue, MakeFrame(WebUsbOpcode::kGetInfo, 801U));
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    EXPECT_EQ(rsp.seq, 801U);
  }

  // Bad protocol version header drops 1 magic byte on first Poll, then
  // resyncs into the valid frame on the next Poll.
  transport.tx_log.clear();
  auto bad_ver = MakeFrame(WebUsbOpcode::kGetInfo, 802U);
  bad_ver[2] = 0x02U;
  AppendBytes(transport.rx_queue, bad_ver);
  AppendBytes(transport.rx_queue, MakeFrame(WebUsbOpcode::kGetInfo, 803U));
  svc.Poll(transport, dsp, info);
  EXPECT_TRUE(transport.tx_log.empty());
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    EXPECT_EQ(rsp.seq, 803U);
  }

  // Oversized payload_len (> 192) header drops 1 magic byte on first Poll,
  // then resyncs into the valid frame on the next Poll.
  transport.tx_log.clear();
  std::array<uint8_t, kWebUsbHeaderBytes> oversized_hdr{
      kWebUsbMagic0,
      kWebUsbMagic1,
      kWebUsbProtoVer,
      static_cast<uint8_t>(WebUsbOpcode::kGetInfo),
      0x00U,
      0x00U,
      static_cast<uint8_t>(kWebUsbMaxPayloadBytes + 1U),
      0x00U,
  };
  AppendBytes(transport.rx_queue, oversized_hdr);
  AppendBytes(transport.rx_queue, MakeFrame(WebUsbOpcode::kGetInfo, 804U));
  svc.Poll(transport, dsp, info);
  EXPECT_TRUE(transport.tx_log.empty());
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    EXPECT_EQ(rsp.seq, 804U);
  }

  // Bad CRC32 frame drops 1 magic byte on first Poll, then resyncs into the
  // next valid frame on the next Poll.
  transport.tx_log.clear();
  auto bad_crc = MakeFrame(WebUsbOpcode::kGetInfo, 805U);
  bad_crc.back() ^= 0x01U;
  AppendBytes(transport.rx_queue, bad_crc);
  AppendBytes(transport.rx_queue, MakeFrame(WebUsbOpcode::kGetInfo, 806U));
  svc.Poll(transport, dsp, info);
  EXPECT_TRUE(transport.tx_log.empty());
  svc.Poll(transport, dsp, info);
  {
    const auto rsp = DecodeSingleFrame(transport.tx_log);
    EXPECT_EQ(rsp.seq, 806U);
  }
}

TEST(WebUsbProtocolTest, BuildFrameRejectsOversizedPayloadAndSmallBuffers) {
  std::array<uint8_t, kWebUsbBufferBytes> big_buf{};
  std::array<uint8_t, kWebUsbMaxPayloadBytes + 1U> too_long{};
  EXPECT_EQ(
      webusb_detail::BuildFrame(WebUsbOpcode::kGetInfo, 1U, too_long, big_buf),
      0U);

  const std::array<uint8_t, 4> small_payload{1U, 2U, 3U, 4U};
  std::array<uint8_t, kWebUsbHeaderBytes + 4U + kWebUsbCrcBytes - 1U>
      undersized_buf{};
  EXPECT_EQ(webusb_detail::BuildFrame(WebUsbOpcode::kGetInfo, 2U, small_payload,
                                      undersized_buf),
            0U);

  std::array<uint8_t, kWebUsbHeaderBytes + 4U + kWebUsbCrcBytes> exact_buf{};
  EXPECT_EQ(webusb_detail::BuildFrame(WebUsbOpcode::kGetInfo, 3U, small_payload,
                                      exact_buf),
            exact_buf.size());
}

TEST(WebUsbProtocolTest, CodecClampRoundHandlesHalvesBoundsAndNonFinite) {
  static_assert(dsp_codec::ClampRoundToU16(100.5f, 10, 22000) == 101U);
  static_assert(dsp_codec::ClampRoundToI16(-0.5f, -240, 240) == -1);

  const float qnan = std::numeric_limits<float>::quiet_NaN();
  const float pos_inf = std::numeric_limits<float>::infinity();
  const float neg_inf = -pos_inf;

  EXPECT_EQ(dsp_codec::ClampRoundToI16(0.5f, -240, 240), 1);
  EXPECT_EQ(dsp_codec::ClampRoundToI16(-0.5f, -240, 240), -1);
  EXPECT_EQ(dsp_codec::ClampRoundToI16(0.0f, -240, 240), 0);
  EXPECT_EQ(dsp_codec::ClampRoundToI16(-0.0f, -240, 240), 0);
  EXPECT_EQ(dsp_codec::ClampRoundToI16(12.4f, -240, 240), 12);
  EXPECT_EQ(dsp_codec::ClampRoundToI16(-12.6f, -240, 240), -13);
  EXPECT_EQ(dsp_codec::ClampRoundToI16(1.0e20f, -240, 240), 240);
  EXPECT_EQ(dsp_codec::ClampRoundToI16(-1.0e20f, -240, 240), -240);
  EXPECT_EQ(dsp_codec::ClampRoundToI16(qnan, -240, 240), 0);
  EXPECT_EQ(dsp_codec::ClampRoundToI16(pos_inf, -240, 240), 0);
  EXPECT_EQ(dsp_codec::ClampRoundToI16(neg_inf, -240, 240), 0);

  EXPECT_EQ(dsp_codec::ClampRoundToU16(qnan, 10, 22000), 10U);
  EXPECT_EQ(dsp_codec::ClampRoundToU16(pos_inf, 10, 22000), 10U);
  EXPECT_EQ(dsp_codec::ClampRoundToU16(neg_inf, 10, 22000), 10U);
  EXPECT_EQ(dsp_codec::ClampRoundToU16(1.0e20f, 10, 22000), 22000U);
  EXPECT_EQ(dsp_codec::ClampRoundToU16(-1.0e20f, 10, 22000), 10U);
}

} // namespace
} // namespace clak2::svc
