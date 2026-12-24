#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "clak2/common.hpp"
#include "clak2/pal/dma.hpp"
#include "clak2/pal/sai.hpp"
#include "mocks/virtual_hardware.hpp"

namespace clak2::pal {
namespace {

static_assert(SaiTxPeripheral<test::MockSaiTx>);
static_assert(CircularDmaDriver<test::MockCircularDma, SampleQ31>);

TEST(SaiDmaEngineTest, StartRejectsEmptyAndUnalignedBuffers) {
  test::VirtualBoardState board;
  test::MockSaiTx sai(board);
  test::MockCircularDma dma(board);

  {
    SaiAudioDmaEngine<test::MockSaiTx, test::MockCircularDma> engine(
        sai, dma, std::span<SampleQ31>{});
    const auto res = engine.Start();
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error(), SaiError::kInvalidBuffer);
    EXPECT_FALSE(engine.IsRunning());
    EXPECT_TRUE(board.call_log.empty());
  }

  std::array<SampleQ31, 6> unaligned_buf{};
  for (const size_t bad_len :
       {size_t{1U}, size_t{2U}, size_t{3U}, size_t{6U}}) {
    SaiAudioDmaEngine<test::MockSaiTx, test::MockCircularDma> engine(
        sai, dma, std::span<SampleQ31>{unaligned_buf}.subspan(0U, bad_len));
    const auto res = engine.Start();
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error(), SaiError::kInvalidBuffer);
    EXPECT_FALSE(engine.IsRunning());
    EXPECT_TRUE(board.call_log.empty());
  }
}

TEST(SaiDmaEngineTest, StartZeroFillsBufferAndExecutesExactStartupSequence) {
  test::VirtualBoardState board;
  test::MockSaiTx sai(board);
  test::MockCircularDma dma(board);

  std::array<SampleQ31, 16> buf{};
  buf.fill(0x12345678);

  SaiAudioDmaEngine<test::MockSaiTx, test::MockCircularDma> engine(sai, dma,
                                                                   buf);
  const SaiAudioConfig cfg{
      .sample_rate_hz = kAudioSampleRate48k,
      .slot_bits = 32U,
      .channels = 2U,
  };
  const auto res = engine.Start(cfg);
  ASSERT_TRUE(res.has_value());

  EXPECT_TRUE(engine.IsRunning());
  EXPECT_TRUE(sai.IsEnabled());
  EXPECT_TRUE(dma.IsRunning());
  EXPECT_TRUE(board.sai_clock_configured);
  EXPECT_TRUE(board.sai_dma_req_enabled);
  EXPECT_EQ(engine.GetHalfBufferSamples(), 8U);
  EXPECT_EQ(engine.GetHalfBufferFrames(), 4U);

  for (const SampleQ31 sample : buf) {
    EXPECT_EQ(sample, 0);
  }

  const std::vector<std::string> expected_log{
      "sai_configure",
      "dma_start",
      "sai_enable_dma_req",
      "sai_enable",
  };
  EXPECT_EQ(board.call_log, expected_log);
}

TEST(SaiDmaEngineTest, RejectsDoubleStart) {
  test::VirtualBoardState board;
  test::MockSaiTx sai(board);
  test::MockCircularDma dma(board);
  std::array<SampleQ31, 16> buf{};

  SaiAudioDmaEngine<test::MockSaiTx, test::MockCircularDma> engine(sai, dma,
                                                                   buf);
  const auto first_res = engine.Start();
  ASSERT_TRUE(first_res.has_value());

  board.call_log.clear();
  const auto second_res = engine.Start();
  ASSERT_FALSE(second_res.has_value());
  EXPECT_EQ(second_res.error(), SaiError::kAlreadyRunning);
  EXPECT_TRUE(engine.IsRunning());
  EXPECT_TRUE(board.call_log.empty());
}

TEST(SaiDmaEngineTest, PropagatesSaiConfigAndDmaStartErrors) {
  {
    test::VirtualBoardState board;
    test::MockSaiTx sai(board);
    test::MockCircularDma dma(board);
    std::array<SampleQ31, 16> buf{};
    sai.inject_config_error = SaiError::kClockNotReady;

    SaiAudioDmaEngine<test::MockSaiTx, test::MockCircularDma> engine(sai, dma,
                                                                     buf);
    const auto res = engine.Start();
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error(), SaiError::kClockNotReady);
    EXPECT_FALSE(engine.IsRunning());
    EXPECT_FALSE(sai.IsEnabled());
    EXPECT_FALSE(dma.IsRunning());
  }

  {
    test::VirtualBoardState board;
    test::MockSaiTx sai(board);
    test::MockCircularDma dma(board);
    std::array<SampleQ31, 16> buf{};
    dma.inject_start_error = DmaError::kNotConfigured;

    SaiAudioDmaEngine<test::MockSaiTx, test::MockCircularDma> engine(sai, dma,
                                                                     buf);
    const auto res = engine.Start();
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error(), SaiError::kDmaStartFailed);
    EXPECT_FALSE(engine.IsRunning());
    EXPECT_FALSE(sai.IsEnabled());
    EXPECT_FALSE(dma.IsRunning());
    EXPECT_FALSE(board.sai_dma_req_enabled);
  }
}

TEST(SaiDmaEngineTest, StopExecutesStrictTeardownOrderAndZeroesBuffer) {
  test::VirtualBoardState board;
  test::MockSaiTx sai(board);
  test::MockCircularDma dma(board);
  std::array<SampleQ31, 16> buf{};

  SaiAudioDmaEngine<test::MockSaiTx, test::MockCircularDma> engine(sai, dma,
                                                                   buf);
  const auto res = engine.Start();
  ASSERT_TRUE(res.has_value());

  buf.fill(0x00ABCDEF);
  board.call_log.clear();

  engine.Stop();

  EXPECT_FALSE(engine.IsRunning());
  EXPECT_FALSE(sai.IsEnabled());
  EXPECT_FALSE(dma.IsRunning());
  EXPECT_FALSE(board.sai_dma_req_enabled);
  EXPECT_EQ(board.sai_disable_dma_before_sai_disable_violations, 0U);
  EXPECT_EQ(board.dma_stop_before_sai_disable_violations, 0U);
  EXPECT_EQ(board.TotalViolations(), 0U);

  const std::vector<std::string> expected_stop_log{
      "sai_disable",
      "sai_disable_dma_req",
      "dma_stop",
  };
  EXPECT_EQ(board.call_log, expected_stop_log);

  for (const SampleQ31 sample : buf) {
    EXPECT_EQ(sample, 0);
  }

  // Idempotent second Stop() must remain violation-free.
  engine.Stop();
  EXPECT_FALSE(engine.IsRunning());
  EXPECT_EQ(board.TotalViolations(), 0U);
}

TEST(SaiDmaEngineTest, HalfAndTransferCompleteWriteCorrectHalvesAndHeartbeat) {
  test::VirtualBoardState board;
  test::MockSaiTx sai(board);
  test::MockCircularDma dma(board);
  std::array<SampleQ31, 16> buf{};

  SaiAudioDmaEngine<test::MockSaiTx, test::MockCircularDma> engine(sai, dma,
                                                                   buf);
  const auto res = engine.Start();
  ASSERT_TRUE(res.has_value());
  EXPECT_EQ(engine.GetHeartbeatCount(), 0U);

  engine.HandleHalfTransfer([&buf](DmaHalf half, std::span<SampleQ31> slice) {
    EXPECT_EQ(half, DmaHalf::kFirstHalf);
    EXPECT_EQ(slice.size(), 8U);
    EXPECT_EQ(slice.data(), buf.data());
    std::ranges::fill(slice, SampleQ31{111});
  });

  EXPECT_EQ(engine.GetHeartbeatCount(), 1U);
  for (size_t i = 0U; i < 8U; ++i) {
    EXPECT_EQ(buf[i], 111);
  }
  for (size_t i = 8U; i < 16U; ++i) {
    EXPECT_EQ(buf[i], 0);
  }

  engine.HandleTransferComplete(
      [&buf](DmaHalf half, std::span<SampleQ31> slice) {
        EXPECT_EQ(half, DmaHalf::kSecondHalf);
        EXPECT_EQ(slice.size(), 8U);
        EXPECT_EQ(slice.data(), buf.data() + 8U);
        std::ranges::fill(slice, SampleQ31{222});
      });

  EXPECT_EQ(engine.GetHeartbeatCount(), 2U);
  for (size_t i = 0U; i < 8U; ++i) {
    EXPECT_EQ(buf[i], 111);
  }
  for (size_t i = 8U; i < 16U; ++i) {
    EXPECT_EQ(buf[i], 222);
  }
}

TEST(SaiDmaEngineTest, ErrorHandlingAndClearingCounters) {
  test::VirtualBoardState board;
  test::MockSaiTx sai(board);
  test::MockCircularDma dma(board);
  std::array<SampleQ31, 16> buf{};

  SaiAudioDmaEngine<test::MockSaiTx, test::MockCircularDma> engine(sai, dma,
                                                                   buf);

  EXPECT_EQ(engine.GetDmaErrorCount(), 0U);
  EXPECT_EQ(engine.GetSaiErrorCount(), 0U);
  EXPECT_EQ(board.sai_error_clears, 0U);

  engine.HandleDmaError(DmaErrorFlags::kNone);
  EXPECT_EQ(board.sai_error_clears, 1U);
  EXPECT_EQ(engine.GetDmaErrorCount(), 0U);

  const DmaErrorFlags dma_flags =
      DmaErrorFlags::kTransferError | DmaErrorFlags::kFifoError;
  engine.HandleDmaError(dma_flags);
  EXPECT_EQ(board.sai_error_clears, 2U);
  EXPECT_EQ(engine.GetDmaErrorCount(), 1U);

  engine.HandleSaiError();
  EXPECT_EQ(board.sai_error_clears, 3U);
  EXPECT_EQ(engine.GetSaiErrorCount(), 1U);

  engine.ClearErrorCounters();
  EXPECT_EQ(engine.GetDmaErrorCount(), 0U);
  EXPECT_EQ(engine.GetSaiErrorCount(), 0U);
}

} // namespace
} // namespace clak2::pal
