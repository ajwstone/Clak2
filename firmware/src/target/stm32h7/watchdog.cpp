#include "clak2/target/stm32h7/watchdog.hpp"

#include <cstdint>

#include "clak2/platform.hpp"

namespace clak2::target::stm32h7 {

#if CLAK2_ARM_TARGET
static_assert(IWDG_RLR_RL_Msk == kIwdgMaxReload,
              "kIwdgMaxReload must match CMSIS IWDG_RLR_RL_Msk");
static_assert((IWDG_PR_PR_1 | IWDG_PR_PR_0) == 3U,
              "IWDG /32 prescaler encoding must equal PR = 3");
#endif

bool Stm32H7Watchdog::Start(uint32_t timeout_ms) noexcept {
  const uint32_t reload = ComputeIwdgReload(timeout_ms);
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    constexpr uint32_t kIwdgKeyEnable = 0xCCCCU;
    constexpr uint32_t kIwdgKeyWriteEnable = 0x5555U;
    constexpr uint32_t kIwdgKeyReload = 0xAAAAU;
    constexpr uint32_t kIwdgPrescalerDiv32 = 3U;
    constexpr uint32_t kIwdgSyncMaxSpins = 1'000'000U;

    IWDG1->KR = kIwdgKeyEnable;
    IWDG1->KR = kIwdgKeyWriteEnable;
    IWDG1->PR = kIwdgPrescalerDiv32;
    IWDG1->RLR = reload;

    bool synced = false;
    for (uint32_t spin = 0U; spin < kIwdgSyncMaxSpins; ++spin) {
      if ((IWDG1->SR & (IWDG_SR_PVU | IWDG_SR_RVU)) == 0U) {
        synced = true;
        break;
      }
    }

    IWDG1->KR = kIwdgKeyReload;
    started_ = synced;
    return synced;
#endif
  } else {
    (void)reload;
    started_ = true;
    return true;
  }
}

void Stm32H7Watchdog::Feed() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    constexpr uint32_t kIwdgKeyReload = 0xAAAAU;
    IWDG1->KR = kIwdgKeyReload;
#endif
  }
}

bool Stm32H7Watchdog::IsStarted() const noexcept { return started_; }

} // namespace clak2::target::stm32h7
