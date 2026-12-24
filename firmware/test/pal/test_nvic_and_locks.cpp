#include <gtest/gtest.h>

#include <cstdint>

#include "clak2/pal/dma.hpp"
#include "clak2/pal/nvic.hpp"
#include "clak2/pal/timer.hpp"
#include "mocks/virtual_hardware.hpp"

namespace clak2::pal {
namespace {

static_assert(NvicDriver<test::MockNvic>);

TEST(NvicAndLocksTest, InterruptPriorityHierarchy) {
  static_assert(InterruptPriority::kCompFault == 0U);
  static_assert(InterruptPriority::kCompFault < InterruptPriority::kUsbOtgHs);
  static_assert(InterruptPriority::kUsbOtgHs < InterruptPriority::kSaiAudioDma);
  static_assert(InterruptPriority::kSaiAudioDma ==
                InterruptPriority::kSaiError);
  static_assert(InterruptPriority::kSaiAudioDma <
                InterruptPriority::kDtsThermal);
  static_assert(InterruptPriority::kDtsThermal < InterruptPriority::kSysTick);
  static_assert(InterruptPriority::kSysTick < InterruptPriority::kAdcDma);
  static_assert(InterruptPriority::kAdcDma < InterruptPriority::kLpuart);
  static_assert(InterruptPriority::kBasepriMaskUsb == 0x10U);
  static_assert(InterruptPriority::kBasepriMaskSaiDma == 0x20U);

  EXPECT_EQ(InterruptPriority::kCompFault, 0U);
  EXPECT_LT(InterruptPriority::kCompFault, InterruptPriority::kUsbOtgHs);
  EXPECT_LT(InterruptPriority::kUsbOtgHs, InterruptPriority::kSaiAudioDma);
  EXPECT_EQ(InterruptPriority::kSaiAudioDma, InterruptPriority::kSaiError);
  EXPECT_LT(InterruptPriority::kSaiAudioDma, InterruptPriority::kDtsThermal);
  EXPECT_LT(InterruptPriority::kDtsThermal, InterruptPriority::kSysTick);
  EXPECT_LT(InterruptPriority::kSysTick, InterruptPriority::kAdcDma);
  EXPECT_LT(InterruptPriority::kAdcDma, InterruptPriority::kLpuart);
  EXPECT_EQ(InterruptPriority::kBasepriMaskUsb, 0x10U);
  EXPECT_EQ(InterruptPriority::kBasepriMaskSaiDma, 0x20U);
}

TEST(NvicAndLocksTest, ScopedUsbBasepriLockSetsAndRestoresBasepri) {
  test::MockNvic::Reset();
  EXPECT_EQ(test::MockNvic::GetBasepri(), 0U);

  {
    const ScopedUsbBasepriLock<test::MockNvic> lock;
    EXPECT_EQ(lock.GetPreviousBasepri(), 0U);
    EXPECT_EQ(test::MockNvic::GetBasepri(), 0x10U);
    EXPECT_EQ(test::MockNvic::priority0_mask_violations, 0U);
    EXPECT_EQ(test::MockNvic::basepri_weakened_violations, 0U);
  }

  EXPECT_EQ(test::MockNvic::GetBasepri(), 0U);
  EXPECT_EQ(test::MockNvic::priority0_mask_violations, 0U);
}

TEST(NvicAndLocksTest, NestedSaiToUsbBasepriLockRestoresCleanly) {
  test::MockNvic::Reset();
  EXPECT_EQ(test::MockNvic::GetBasepri(), 0U);

  {
    const ScopedSaiDmaBasepriLock<test::MockNvic> outer_sai_lock;
    EXPECT_EQ(outer_sai_lock.GetPreviousBasepri(), 0U);
    EXPECT_EQ(test::MockNvic::GetBasepri(), 0x20U);

    {
      const ScopedUsbBasepriLock<test::MockNvic> inner_usb_lock;
      EXPECT_EQ(inner_usb_lock.GetPreviousBasepri(), 0x20U);
      EXPECT_EQ(test::MockNvic::GetBasepri(), 0x10U);
      EXPECT_EQ(test::MockNvic::basepri_weakened_violations, 0U);
    }

    EXPECT_EQ(test::MockNvic::GetBasepri(), 0x20U);
  }

  EXPECT_EQ(test::MockNvic::GetBasepri(), 0U);
  EXPECT_EQ(test::MockNvic::basepri_weakened_violations, 0U);
}

TEST(NvicAndLocksTest, NestedUsbToSaiLockDoesNotWeakenStricterMask) {
  test::MockNvic::Reset();
  EXPECT_EQ(test::MockNvic::GetBasepri(), 0U);

  {
    const ScopedUsbBasepriLock<test::MockNvic> outer_usb_lock;
    EXPECT_EQ(outer_usb_lock.GetPreviousBasepri(), 0U);
    EXPECT_EQ(test::MockNvic::GetBasepri(), 0x10U);
    const uint32_t calls_before_inner = test::MockNvic::set_basepri_max_calls;

    {
      const ScopedSaiDmaBasepriLock<test::MockNvic> inner_sai_lock;
      EXPECT_EQ(inner_sai_lock.GetPreviousBasepri(), 0x10U);
      EXPECT_EQ(test::MockNvic::set_basepri_max_calls, calls_before_inner + 1U);
      EXPECT_EQ(test::MockNvic::basepri_weakened_violations, 1U);
      // Stricter mask (0x10) must be preserved, never weakened to 0x20.
      EXPECT_EQ(test::MockNvic::GetBasepri(), 0x10U);
    }

    EXPECT_EQ(test::MockNvic::GetBasepri(), 0x10U);
  }

  EXPECT_EQ(test::MockNvic::GetBasepri(), 0U);
}

TEST(NvicAndLocksTest, HasElapsedMsWrapAround) {
  static_assert(HasElapsedMs(5U, 0xFFFFFFF0U, 20U));
  static_assert(HasElapsedMs(5U, 0xFFFFFFF0U, 21U));
  static_assert(!HasElapsedMs(5U, 0xFFFFFFF0U, 22U));

  EXPECT_TRUE(HasElapsedMs(5U, 0xFFFFFFF0U, 20U));
  EXPECT_TRUE(HasElapsedMs(5U, 0xFFFFFFF0U, 21U));
  EXPECT_FALSE(HasElapsedMs(5U, 0xFFFFFFF0U, 22U));
}

TEST(NvicAndLocksTest, DmaErrorFlagsBitwiseOperatorsAndHasAnyError) {
  static_assert(!HasAnyError(DmaErrorFlags::kNone));
  static_assert(HasAnyError(DmaErrorFlags::kTransferError));
  static_assert(HasAnyError(DmaErrorFlags::kDirectModeError));
  static_assert(HasAnyError(DmaErrorFlags::kFifoError));

  const DmaErrorFlags combined =
      DmaErrorFlags::kTransferError | DmaErrorFlags::kFifoError;

  EXPECT_FALSE(HasAnyError(DmaErrorFlags::kNone));
  EXPECT_TRUE(HasAnyError(combined));
  EXPECT_EQ(combined & DmaErrorFlags::kTransferError,
            DmaErrorFlags::kTransferError);
  EXPECT_EQ(combined & DmaErrorFlags::kFifoError, DmaErrorFlags::kFifoError);
  EXPECT_EQ(combined & DmaErrorFlags::kDirectModeError, DmaErrorFlags::kNone);
  EXPECT_FALSE(HasAnyError(combined & DmaErrorFlags::kDirectModeError));
}

} // namespace
} // namespace clak2::pal
