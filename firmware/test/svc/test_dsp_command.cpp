#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "clak2/dsp/bs2b_crossfeed.hpp"
#include "clak2/dsp/simple_dsp_pipeline.hpp"
#include "clak2/dsp/svf_eq.hpp"
#include "clak2/svc/dsp_command.hpp"

namespace clak2::svc {
namespace {

class MockUart {
public:
  void PushRx(std::string_view bytes) {
    for (const char ch : bytes) {
      if (rx_count_ < rx_buf_.size()) {
        rx_buf_[rx_count_++] = static_cast<uint8_t>(ch);
      }
    }
  }

  [[nodiscard]] std::optional<uint8_t> TryReadByte() noexcept {
    if (rx_pos_ >= rx_count_) {
      return std::nullopt;
    }
    return rx_buf_[rx_pos_++];
  }

  [[nodiscard]] size_t TryEnqueue(std::span<const uint8_t> data) noexcept {
    tx_log_.append(reinterpret_cast<const char *>(data.data()), data.size());
    return data.size();
  }

  void PumpTx() noexcept {}

  [[nodiscard]] bool IsTxBusy() const noexcept { return false; }

  [[nodiscard]] const std::string &GetTxLog() const noexcept { return tx_log_; }

  void ClearTxLog() { tx_log_.clear(); }

private:
  std::array<uint8_t, 128> rx_buf_{};
  size_t rx_count_{0U};
  size_t rx_pos_{0U};
  std::string tx_log_{};
};

TEST(DspCommandTest, ApplyDspCommandByteHandlesAllPresetsAndToggles) {
  dsp::DspConfig cfg{};

  EXPECT_EQ(ApplyDspCommandByte('1', cfg), DspCommandAction::kConfigChanged);
  EXPECT_EQ(cfg.crossfeed, dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kDefault));

  EXPECT_EQ(ApplyDspCommandByte('2', cfg), DspCommandAction::kConfigChanged);
  EXPECT_EQ(cfg.crossfeed, dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kCMoy));

  EXPECT_EQ(ApplyDspCommandByte('3', cfg), DspCommandAction::kConfigChanged);
  EXPECT_EQ(cfg.crossfeed, dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kJMeier));

  EXPECT_EQ(ApplyDspCommandByte('4', cfg), DspCommandAction::kConfigChanged);
  EXPECT_EQ(cfg.crossfeed,
            dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kSpeakerItd));

  EXPECT_EQ(ApplyDspCommandByte('0', cfg), DspCommandAction::kConfigChanged);
  EXPECT_EQ(cfg.crossfeed, dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kBypass));

  EXPECT_FALSE(cfg.soft_clipper.enabled);
  EXPECT_EQ(ApplyDspCommandByte('c', cfg), DspCommandAction::kConfigChanged);
  EXPECT_TRUE(cfg.soft_clipper.enabled);
  EXPECT_EQ(ApplyDspCommandByte('C', cfg), DspCommandAction::kConfigChanged);
  EXPECT_FALSE(cfg.soft_clipper.enabled);

  EXPECT_EQ(ApplyDspCommandByte('s', cfg), DspCommandAction::kConfigChanged);
  EXPECT_TRUE(cfg.soft_clipper.enabled);
  EXPECT_EQ(ApplyDspCommandByte('S', cfg), DspCommandAction::kConfigChanged);
  EXPECT_TRUE(cfg.soft_clipper.enabled);

  EXPECT_EQ(ApplyDspCommandByte('x', cfg), DspCommandAction::kConfigChanged);
  EXPECT_FALSE(cfg.soft_clipper.enabled);
  EXPECT_EQ(ApplyDspCommandByte('X', cfg), DspCommandAction::kConfigChanged);
  EXPECT_FALSE(cfg.soft_clipper.enabled);

  EXPECT_FALSE(cfg.eq.enabled);
  EXPECT_EQ(ApplyDspCommandByte('e', cfg), DspCommandAction::kConfigChanged);
  EXPECT_TRUE(cfg.eq.enabled);
  EXPECT_EQ(ApplyDspCommandByte('E', cfg), DspCommandAction::kConfigChanged);
  EXPECT_FALSE(cfg.eq.enabled);

  EXPECT_EQ(ApplyDspCommandByte('?', cfg), DspCommandAction::kStatusQuery);
  EXPECT_EQ(ApplyDspCommandByte('\r', cfg), DspCommandAction::kNone);
  EXPECT_EQ(ApplyDspCommandByte('\n', cfg), DspCommandAction::kNone);
  EXPECT_EQ(ApplyDspCommandByte('z', cfg), DspCommandAction::kNone);
}

TEST(DspCommandTest, ApplyDspCommandLineParsesEqAndRejectsMalformed) {
  dsp::DspConfig cfg{};

  EXPECT_EQ(ApplyDspCommandLine("E1", cfg), DspCommandAction::kConfigChanged);
  EXPECT_TRUE(cfg.eq.enabled);
  EXPECT_EQ(ApplyDspCommandLine("E0", cfg), DspCommandAction::kConfigChanged);
  EXPECT_FALSE(cfg.eq.enabled);

  EXPECT_EQ(ApplyDspCommandLine("EP-65", cfg),
            DspCommandAction::kConfigChanged);
  EXPECT_FLOAT_EQ(cfg.eq.preamp_db, -6.5f);
  EXPECT_EQ(ApplyDspCommandLine("EP+30", cfg),
            DspCommandAction::kConfigChanged);
  EXPECT_FLOAT_EQ(cfg.eq.preamp_db, 3.0f);

  // Invalid preamp values leave config unchanged.
  EXPECT_EQ(ApplyDspCommandLine("EP-300", cfg), DspCommandAction::kNone);
  EXPECT_EQ(ApplyDspCommandLine("EP70", cfg), DspCommandAction::kNone);
  EXPECT_EQ(ApplyDspCommandLine("EP+", cfg), DspCommandAction::kNone);
  EXPECT_EQ(ApplyDspCommandLine("EP99999999", cfg), DspCommandAction::kNone);
  EXPECT_EQ(ApplyDspCommandLine("EPabc", cfg), DspCommandAction::kNone);
  EXPECT_EQ(ApplyDspCommandLine("EP", cfg), DspCommandAction::kNone);
  EXPECT_FLOAT_EQ(cfg.eq.preamp_db, 3.0f);

  // Valid band command.
  EXPECT_EQ(ApplyDspCommandLine("EB0,2,105,71,55", cfg),
            DspCommandAction::kConfigChanged);
  EXPECT_EQ(cfg.eq.bands[0].type, dsp::SvfFilterType::kLowShelf);
  EXPECT_FLOAT_EQ(cfg.eq.bands[0].freq_hz, 105.0f);
  EXPECT_FLOAT_EQ(cfg.eq.bands[0].q, 0.71f);
  EXPECT_FLOAT_EQ(cfg.eq.bands[0].gain_db, 5.5f);

  // Invalid band commands leave band 0 untouched.
  EXPECT_EQ(ApplyDspCommandLine("EB10,1,1000,100,30", cfg),
            DspCommandAction::kNone);
  EXPECT_EQ(ApplyDspCommandLine("EB0,6,1000,100,30", cfg),
            DspCommandAction::kNone);
  EXPECT_EQ(ApplyDspCommandLine("EB0,1,5,100,30", cfg),
            DspCommandAction::kNone);
  EXPECT_EQ(ApplyDspCommandLine("EB0,1,1000,5,30", cfg),
            DspCommandAction::kNone);
  EXPECT_EQ(ApplyDspCommandLine("EB0,1,1000,100,300", cfg),
            DspCommandAction::kNone);
  EXPECT_EQ(ApplyDspCommandLine("EB0,1,1000,100", cfg),
            DspCommandAction::kNone);
  EXPECT_EQ(ApplyDspCommandLine("EB0,1,1000,100,30,9", cfg),
            DspCommandAction::kNone);
  EXPECT_EQ(ApplyDspCommandLine("UNKNOWN", cfg), DspCommandAction::kNone);
  EXPECT_FLOAT_EQ(cfg.eq.bands[0].freq_hz, 105.0f);

  // Reset clears preamp and all bands.
  EXPECT_EQ(ApplyDspCommandLine("ER", cfg), DspCommandAction::kConfigChanged);
  EXPECT_FLOAT_EQ(cfg.eq.preamp_db, 0.0f);
  EXPECT_EQ(CountConfiguredEqBands(cfg.eq), 0U);
}

TEST(DspCommandTest, CrossfeedPresetCodeCoversAllStatesAndCustom) {
  EXPECT_EQ(CrossfeedPresetCode(dsp::Bs2bParams{}), 0U);
  EXPECT_EQ(
      CrossfeedPresetCode(dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kDefault)),
      1U);
  EXPECT_EQ(
      CrossfeedPresetCode(dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kCMoy)),
      2U);
  EXPECT_EQ(
      CrossfeedPresetCode(dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kJMeier)),
      3U);
  EXPECT_EQ(CrossfeedPresetCode(
                dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kSpeakerItd)),
            4U);
  EXPECT_EQ(CrossfeedPresetCode(dsp::Bs2bParams{
                .enabled = true, .fcut_hz = 800.0f, .feed_db = 5.0f}),
            5U);
}

TEST(DspCommandTest, FormatDspAckLineExactOutputAndBoundsCheck) {
  dsp::DspConfig cfg{
      .eq = dsp::SvfEqParams<dsp::kMaxSvfEqBands>{.enabled = true},
      .crossfeed = dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kCMoy),
      .soft_clipper = dsp::SoftClipperParams{.enabled = true},
  };
  cfg.eq.bands[0].type = dsp::SvfFilterType::kBell;
  cfg.eq.bands[2].type = dsp::SvfFilterType::kHighShelf;

  std::array<uint8_t, 47U> small_buf{};
  EXPECT_EQ(FormatDspAckLine(cfg, small_buf), 0U);

  std::array<uint8_t, 64> buf{};
  const size_t n = FormatDspAckLine(cfg, buf);
  ASSERT_GT(n, 0U);
  const std::string line(reinterpret_cast<const char *>(buf.data()), n);
  EXPECT_EQ(line, "{\"dsp_ack\":1,\"cf\":2,\"sc\":1,\"eq\":1,\"nb\":2}\n");
}

TEST(DspCommandTest, ProcessorHandlesCommandsLinesFragmentationAndOverflow) {
  MockUart uart;
  dsp::SimpleDspPipeline dsp;
  DspCommandProcessor proc;

  // Empty RX does not emit any traffic.
  proc.Poll(uart, uart, dsp);
  EXPECT_TRUE(uart.GetTxLog().empty());

  // Status query emits ack without modifying config.
  uart.PushRx("?");
  proc.Poll(uart, uart, dsp);
  EXPECT_EQ(uart.GetTxLog(),
            "{\"dsp_ack\":1,\"cf\":0,\"sc\":0,\"eq\":0,\"nb\":0}\n");
  uart.ClearTxLog();

  // Fragmented :EB command across multiple polls (kMaxDspCmdBytesPerPoll = 16).
  uart.PushRx(":EB1,1,1000,141,60\n");
  proc.Poll(uart, uart, dsp);
  EXPECT_TRUE(uart.GetTxLog().empty());
  proc.Poll(uart, uart, dsp);
  EXPECT_EQ(dsp.GetConfig().eq.bands[1].type, dsp::SvfFilterType::kBell);
  EXPECT_FLOAT_EQ(dsp.GetConfig().eq.bands[1].gain_db, 6.0f);
  EXPECT_EQ(uart.GetTxLog(),
            "{\"dsp_ack\":1,\"cf\":0,\"sc\":0,\"eq\":0,\"nb\":1}\n");
  uart.ClearTxLog();

  // Line overflow drops cleanly and resyncs for the next command.
  uart.PushRx(":" + std::string(kDspLineBufferBytes + 4U, 'A') + "1");
  for (int i = 0; i < 6; ++i) {
    proc.Poll(uart, uart, dsp);
  }
  EXPECT_EQ(dsp.GetConfig().crossfeed,
            dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kDefault));
  EXPECT_EQ(uart.GetTxLog(),
            "{\"dsp_ack\":1,\"cf\":1,\"sc\":0,\"eq\":0,\"nb\":1}\n");
}

} // namespace
} // namespace clak2::svc
