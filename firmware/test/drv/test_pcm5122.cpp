#include "clak2/drv/pcm5122.hpp"

#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

#include "mocks/virtual_hardware.hpp"

namespace clak2::drv {
namespace {

using TestDac = Pcm5122Driver<test::MockSpiBus, test::MockTimer>;

TEST(Pcm5122Test, DbToRegisterConversionCoversRangeAndSpecialFloats) {
  static_assert(DbToPcm5122Register(24.0f) == 0x00U);
  static_assert(DbToPcm5122Register(0.0f) == 0x30U);
  static_assert(DbToPcm5122Register(-30.0f) == 0x6CU);
  static_assert(DbToPcm5122Register(-103.0f) == 0xFEU);
  static_assert(DbToPcm5122Register(-103.5f) == 0xFFU);
  static_assert(DbToPcm5122Register(100.0f) == 0x00U);

  EXPECT_EQ(DbToPcm5122Register(24.0f), 0x00U);
  EXPECT_EQ(DbToPcm5122Register(0.0f), 0x30U);
  EXPECT_EQ(DbToPcm5122Register(-30.0f), 0x6CU);
  EXPECT_EQ(DbToPcm5122Register(-103.0f), 0xFEU);
  EXPECT_EQ(DbToPcm5122Register(-103.5f), 0xFFU);
  EXPECT_EQ(DbToPcm5122Register(-200.0f), 0xFFU);
  EXPECT_EQ(DbToPcm5122Register(std::numeric_limits<float>::quiet_NaN()),
            0xFFU);
  EXPECT_EQ(DbToPcm5122Register(std::numeric_limits<float>::infinity()), 0xFFU);
  EXPECT_EQ(DbToPcm5122Register(-std::numeric_limits<float>::infinity()),
            0xFFU);
  EXPECT_EQ(DbToPcm5122Register(100.0f), 0x00U);
}

TEST(Pcm5122Test, InitializeRejectedBeforeRailsSettled) {
  test::VirtualBoardState board{};
  test::MockSpiBus spi{board};
  test::MockTimer timer{board};
  TestDac dac{spi, timer};

  const auto init_res = dac.Initialize();
  ASSERT_FALSE(init_res.has_value());
  EXPECT_EQ(init_res.error(), Pcm5122Error::kBusNotReady);
  EXPECT_FALSE(dac.IsInitialized());
}

TEST(Pcm5122Test, InitializeHappyPathConfiguresRegistersAndTiming) {
  test::VirtualBoardState board{};
  board.ForceRailsSettledForUnitTest();
  test::MockSpiBus spi{board};
  test::MockTimer timer{board};
  TestDac dac{spi, timer};

  const auto init_res = dac.Initialize();
  ASSERT_TRUE(init_res.has_value());

  EXPECT_EQ(timer.total_delay_ms, 65U);
  EXPECT_EQ(spi.GetRegister(0x28U), 0x03U);
  EXPECT_EQ(spi.GetRegister(0x2BU), 0x01U);
  EXPECT_EQ(spi.GetRegister(0x3CU), 0x01U);
  EXPECT_EQ(spi.GetRegister(0x3DU), DbToPcm5122Register(-30.0f));
  EXPECT_TRUE(dac.IsInitialized());
  EXPECT_EQ(dac.GetLastVolumeRegister(), DbToPcm5122Register(-30.0f));
  EXPECT_EQ(spi.last_timeout_ms, pal::kDefaultSpiTimeoutMs);
  EXPECT_EQ(board.TotalViolations(), 0U);
}

TEST(Pcm5122Test, InitializePropagatesSpiTimeoutAndBusError) {
  test::VirtualBoardState board{};
  board.ForceRailsSettledForUnitTest();
  test::MockSpiBus spi{board};
  test::MockTimer timer{board};
  TestDac dac{spi, timer};

  spi.inject_error = pal::SpiError::kTimeout;
  const auto timeout_res = dac.Initialize();
  ASSERT_FALSE(timeout_res.has_value());
  EXPECT_EQ(timeout_res.error(), Pcm5122Error::kSpiTimeout);
  EXPECT_FALSE(dac.IsInitialized());

  spi.inject_error = pal::SpiError::kBusError;
  const auto bus_res = dac.Initialize();
  ASSERT_FALSE(bus_res.has_value());
  EXPECT_EQ(bus_res.error(), Pcm5122Error::kSpiBusError);
  EXPECT_FALSE(dac.IsInitialized());

  spi.inject_error = pal::SpiError::kNotReady;
  const auto not_ready_res = dac.Initialize();
  ASSERT_FALSE(not_ready_res.has_value());
  EXPECT_EQ(not_ready_res.error(), Pcm5122Error::kBusNotReady);
  EXPECT_FALSE(dac.IsInitialized());

  // Readback failure after init register writes succeed.
  spi.inject_error.reset();
  spi.inject_txrx_error = pal::SpiError::kTimeout;
  const auto read_err_res = dac.Initialize();
  ASSERT_FALSE(read_err_res.has_value());
  EXPECT_EQ(read_err_res.error(), Pcm5122Error::kSpiTimeout);
  EXPECT_FALSE(dac.IsInitialized());
  spi.inject_txrx_error.reset();
}

TEST(Pcm5122Test, InitializeFailsOnCorruptReadback) {
  for (const uint8_t reg : {uint8_t{0x28U}, uint8_t{0x2BU}, uint8_t{0x3CU}}) {
    test::VirtualBoardState board{};
    board.ForceRailsSettledForUnitTest();
    test::MockSpiBus spi{board};
    test::MockTimer timer{board};
    TestDac dac{spi, timer};

    spi.corrupt_readback_reg = reg;
    const auto init_res = dac.Initialize();
    ASSERT_FALSE(init_res.has_value());
    EXPECT_EQ(init_res.error(), Pcm5122Error::kReadbackMismatch);
    EXPECT_FALSE(dac.IsInitialized());
  }
}

TEST(Pcm5122Test, SetVolumeAndMuteRequireInitializationAndPropagateErrors) {
  test::VirtualBoardState board{};
  board.ForceRailsSettledForUnitTest();
  test::MockSpiBus spi{board};
  test::MockTimer timer{board};
  TestDac dac{spi, timer};

  const auto pre_vol_res = dac.SetVolume(kVolumeUnityReg);
  ASSERT_FALSE(pre_vol_res.has_value());
  EXPECT_EQ(pre_vol_res.error(), Pcm5122Error::kNotInitialized);

  const auto pre_mute_res = dac.Mute();
  ASSERT_FALSE(pre_mute_res.has_value());
  EXPECT_EQ(pre_mute_res.error(), Pcm5122Error::kNotInitialized);

  const auto init_res = dac.Initialize();
  ASSERT_TRUE(init_res.has_value());

  const auto vol_res = dac.SetVolume(kVolumeUnityReg);
  ASSERT_TRUE(vol_res.has_value());
  EXPECT_EQ(dac.GetLastVolumeRegister(), kVolumeUnityReg);
  EXPECT_EQ(spi.GetRegister(0x3DU), kVolumeUnityReg);

  spi.inject_error = pal::SpiError::kTimeout;
  const auto timeout_res = dac.SetVolume(0x60U);
  ASSERT_FALSE(timeout_res.has_value());
  EXPECT_EQ(timeout_res.error(), Pcm5122Error::kSpiTimeout);
  EXPECT_EQ(dac.GetLastVolumeRegister(), kVolumeUnityReg);

  spi.inject_error.reset();
  spi.ready = false;
  const auto bus_not_ready_res = dac.SetVolume(0x50U);
  ASSERT_FALSE(bus_not_ready_res.has_value());
  EXPECT_EQ(bus_not_ready_res.error(), Pcm5122Error::kBusNotReady);
  EXPECT_EQ(dac.GetLastVolumeRegister(), kVolumeUnityReg);
  spi.ready = true;

  const auto mute_res = dac.Mute();
  ASSERT_TRUE(mute_res.has_value());
  EXPECT_EQ(dac.GetLastVolumeRegister(), kVolumeMuteReg);
  EXPECT_EQ(spi.GetRegister(0x3DU), kVolumeMuteReg);
}

} // namespace
} // namespace clak2::drv
