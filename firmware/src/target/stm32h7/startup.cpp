#include <array>
#include <cstddef>
#include <cstdint>

#include "clak2/bsp/pin_mapping.hpp"
#include "clak2/platform.hpp"
#include "clak2/target/stm32h7/fault_diag.hpp"

#include "stm32h7xx.h"

static_assert(PWR_BASE == 0x58024800UL, "Verify STM32H7B0 PWR_BASE");
static_assert(offsetof(PWR_TypeDef, CSR1) == 0x04U, "Verify PWR->CSR1 offset");
static_assert(offsetof(PWR_TypeDef, CR3) == 0x0CU, "Verify PWR->CR3 offset");
static_assert(PWR_CR3_LDOEN == 0x00000002UL, "Verify PWR_CR3_LDOEN mask");
static_assert(PWR_CSR1_ACTVOSRDY == 0x00002000UL,
              "Verify PWR_CSR1_ACTVOSRDY mask");

// Linker-provided memory boundary symbols
extern "C" {
extern uint32_t _sstack;
extern uint32_t _estack;
extern uint32_t _eemergency_stack;
extern uint32_t _svector_flash;
extern uint32_t _evector_flash;
extern uint32_t _svector_itcm;
extern uint32_t _sitcm_text_load;
extern uint32_t _sitcm_text;
extern uint32_t _eitcm_text;
extern uint32_t _saxi_text_load;
extern uint32_t _saxi_text;
extern uint32_t _eaxi_text;
extern uint32_t _srodata_load;
extern uint32_t _srodata;
extern uint32_t _erodata;
extern uint32_t _sdata_load;
extern uint32_t _sdata;
extern uint32_t _edata;
extern uint32_t _sbss;
extern uint32_t _ebss;
extern uint32_t _sdma_buffers;
extern uint32_t _edma_buffers;

using InitFn = void (*)();
extern InitFn _preinit_array_start[];
extern InitFn _preinit_array_end[];
extern InitFn _init_array_start[];
extern InitFn _init_array_end[];

int clak2_app_main();

// Required by TinyUSB dwc2_stm32.h and CMSIS; updated to 122.88 MHz by
// Stm32H7Clock::InitializeSystemClocks().
uint32_t SystemCoreClock = 64'000'000U;

// Preserved across warm reset in DTCM `.noinit` (0x2001FDC0, exact 64 bytes).
CLAK2_USED CLAK2_SECTION(
    ".noinit") volatile clak2::target::stm32h7::FaultDiagnostics g_fault_diag;
} // extern "C"

namespace {

using clak2::target::stm32h7::FaultKind;
using clak2::target::stm32h7::kFaultDiagMagic;

CLAK2_NO_LOOP_BUILTIN void CopyWords(uint32_t *dst, const uint32_t *src,
                                     const uint32_t *dst_end) noexcept {
  while (dst < dst_end) {
    *dst = *src;
    ++dst;
    ++src;
  }
}

CLAK2_NO_LOOP_BUILTIN void ZeroWords(uint32_t *dst,
                                     const uint32_t *dst_end) noexcept {
  while (dst < dst_end) {
    *dst = 0U;
    ++dst;
  }
}

CLAK2_NO_LOOP_BUILTIN void PaintStackWords(uint32_t *dst,
                                           const uint32_t *dst_end) noexcept {
  constexpr uint32_t kStackCanary = 0xDEADBEEFU;
  while (dst < dst_end) {
    *dst = kStackCanary;
    ++dst;
  }
}

void ConfigureMpu8Regions() noexcept {
  __DMB();
  ARM_MPU_Disable();

  // Region 0: 4 GB default hole guard (unmapped 0x60000000..0xDFFFFFFF).
  // SRD = 0x87 disables subregions 0,1,2,7 so only hole 3..6 triggers fault.
  ARM_MPU_SetRegionEx(0U, ARM_MPU_RBAR(0U, 0x00000000UL),
                      ARM_MPU_RASR(1U, ARM_MPU_AP_NONE, 0U, 1U, 0U, 0U, 0x87U,
                                   ARM_MPU_REGION_SIZE_4GB));

  // Region 1: 112 KB internal Flash Sectors 0..13 (Write-Through, PRIV_RO,
  // Exec). SRD = 0x80 disables subregion 7 (Sectors 14-15 @ 0x0801C000).
  ARM_MPU_SetRegionEx(1U, ARM_MPU_RBAR(1U, 0x08000000UL),
                      ARM_MPU_RASR(0U, ARM_MPU_AP_PRO, 0U, 0U, 1U, 0U, 0x80U,
                                   ARM_MPU_REGION_SIZE_128KB));

  // Region 2: 1 KB DTCM stack overflow guard at 0x20000000 (NO_ACCESS, XN).
  ARM_MPU_SetRegionEx(2U, ARM_MPU_RBAR(2U, 0x20000000UL),
                      ARM_MPU_RASR(1U, ARM_MPU_AP_NONE, 0U, 0U, 0U, 0U, 0x00U,
                                   ARM_MPU_REGION_SIZE_1KB));

  // Region 3: 1 MB AXI SRAM (Normal WBWA D-Cached, CPU-only, XN).
  ARM_MPU_SetRegionEx(3U, ARM_MPU_RBAR(3U, 0x24000000UL),
                      ARM_MPU_RASR(1U, ARM_MPU_AP_FULL, 1U, 0U, 1U, 1U, 0x00U,
                                   ARM_MPU_REGION_SIZE_1MB));

  // Region 4: 128 KB AHB SRAM1+2 (Normal Non-Cacheable DMA1 buffers, XN).
  ARM_MPU_SetRegionEx(4U, ARM_MPU_RBAR(4U, 0x30000000UL),
                      ARM_MPU_RASR(1U, ARM_MPU_AP_FULL, 1U, 0U, 0U, 0U, 0x00U,
                                   ARM_MPU_REGION_SIZE_128KB));

  // Region 5: 64 KB AXI SRAM RO+Exec (0x24000000..0x2400FFFF, WBWA, PRIV_RO,
  // Exec). Overrides bottom 64 KB of Region 3 for W^X on .axi_text.
  ARM_MPU_SetRegionEx(5U, ARM_MPU_RBAR(5U, 0x24000000UL),
                      ARM_MPU_RASR(0U, ARM_MPU_AP_PRO, 1U, 0U, 1U, 1U, 0x00U,
                                   ARM_MPU_REGION_SIZE_64KB));

  // Region 6: 8 KB DTCM_RO (0x2001C000..0x2001DFFF, PRIV_RO, XN) for .rodata.
  ARM_MPU_SetRegionEx(6U, ARM_MPU_RBAR(6U, 0x2001C000UL),
                      ARM_MPU_RASR(1U, ARM_MPU_AP_PRO, 1U, 0U, 0U, 0U, 0x00U,
                                   ARM_MPU_REGION_SIZE_8KB));

  // Region 7: 16 KB NVM Flash Sectors 14-15 (0x0801C000..0x0801FFFF, Normal
  // Non-Cacheable, RW, XN) for 128-bit AXI Flash programming & clean readback.
  ARM_MPU_SetRegionEx(7U, ARM_MPU_RBAR(7U, 0x0801C000UL),
                      ARM_MPU_RASR(1U, ARM_MPU_AP_FULL, 1U, 0U, 0U, 0U, 0x00U,
                                   ARM_MPU_REGION_SIZE_16KB));

  ARM_MPU_Enable(MPU_CTRL_PRIVDEFENA_Msk);
  __DSB();
  __ISB();
}

void RecordFaultAndHalt(FaultKind kind, const uint32_t *stacked_frame,
                        uint32_t sp_val) noexcept {
  // Immediately assert hardware-safe rail shutdown and DAC mute.
  clak2::bsp::pins::ExecuteEmergencyRailShutdown();
  clak2::bsp::pins::ExecuteEmergencyHardwareMute();

  const uint32_t prev_count =
      (g_fault_diag.magic == kFaultDiagMagic) ? g_fault_diag.reset_count : 0U;
  g_fault_diag.magic = kFaultDiagMagic;
  g_fault_diag.kind = kind;
  g_fault_diag.cfsr = SCB->CFSR;
  g_fault_diag.hfsr = SCB->HFSR;
  g_fault_diag.mmfar = SCB->MMFAR;
  g_fault_diag.bfar = SCB->BFAR;
  g_fault_diag.afsr = SCB->AFSR;
  g_fault_diag.sp = sp_val;
  g_fault_diag.reset_count = prev_count + 1U;
  g_fault_diag.icsr = SCB->ICSR;
  if (stacked_frame != nullptr && sp_val >= 0x20000400U &&
      sp_val <= 0x2001FFE0U) {
    g_fault_diag.lr = stacked_frame[5];
    g_fault_diag.pc = stacked_frame[6];
    g_fault_diag.psr = stacked_frame[7];
  } else {
    g_fault_diag.lr = 0U;
    g_fault_diag.pc = 0U;
    g_fault_diag.psr = 0U;
  }
  __DSB();

  // Spin without feeding IWDG1 so hardware watchdog forces clean recovery.
  while (true) {
    __NOP();
  }
}

} // namespace

extern "C" {

// Runs immediately after Reset_Handler's register-only ExitRun0Mode().
void clak2_boot_init() noexcept {
  // 1. Enable Cortex-M7 single-precision FPU (CP10 & CP11 full access).
  const uint32_t cpacr = SCB->CPACR;
  SCB->CPACR = cpacr | (0xFU << 20U);
  __DSB();
  __ISB();

  // Enable FPU Flush-to-Zero (FZ, bit 24) and Default NaN (DN, bit 25) so
  // silent-tail IIR subnormals never stall Cortex-M7 in thread mode or ISRs.
  constexpr uint32_t kFpuFzDnMask = (1UL << 24U) | (1UL << 25U);
  const uint32_t fpdscr = FPU->FPDSCR;
  FPU->FPDSCR = fpdscr | kFpuFzDnMask;
  __set_FPSCR(__get_FPSCR() | kFpuFzDnMask);
  __DSB();
  __ISB();

  // 2. Clock AHB SRAM1 & SRAM2 (0x30000000) BEFORE zeroing .dma_buffers.
  const uint32_t ahb2 = RCC->AHB2ENR;
  RCC->AHB2ENR = ahb2 | RCC_AHB2ENR_AHBSRAM1EN | RCC_AHB2ENR_AHBSRAM2EN;
  const uint32_t ahb2_rb = RCC->AHB2ENR;
  (void)ahb2_rb;
  __DSB();

  // 3. Relocate vector table and .itcm_text hot code into zero-wait ITCM,
  // .axi_text into write-protected AXISRAM_RX, and .rodata into 0-wait
  // write-protected DTCM_RO (all before MPU and caches are enabled).
  const auto vec_words = static_cast<size_t>(&_evector_flash - &_svector_flash);
  CopyWords(&_svector_itcm, &_svector_flash, &_svector_itcm + vec_words);
  CopyWords(&_sitcm_text, &_sitcm_text_load, &_eitcm_text);
  CopyWords(&_saxi_text, &_saxi_text_load, &_eaxi_text);
  CopyWords(&_srodata, &_srodata_load, &_erodata);

  // 4. Initialize .data, zero .bss and .dma_buffers, paint unused stack.
  CopyWords(&_sdata, &_sdata_load, &_edata);
  ZeroWords(&_sbss, &_ebss);
  ZeroWords(&_sdma_buffers, &_edma_buffers);

  uint32_t cur_sp = 0U;
  asm volatile("mrs %0, msp" : "=r"(cur_sp));
  const auto *stack_end = reinterpret_cast<const uint32_t *>(cur_sp & ~0x7UL);
  if (stack_end > &_sstack && stack_end <= &_estack) {
    PaintStackWords(&_sstack, stack_end - 8U);
  }

  // 5. Point VTOR to ITCM vector table at 0x00000000.
  SCB->VTOR = 0x00000000UL;
  __DSB();
  __ISB();

  // 6. Configure 8-region MPU STRICTLY BEFORE enabling I-Cache and D-Cache.
  ConfigureMpu8Regions();
  const uint32_t shcsr = SCB->SHCSR;
  SCB->SHCSR = shcsr | SCB_SHCSR_BUSFAULTENA_Msk | SCB_SHCSR_USGFAULTENA_Msk;
  __DSB();
  __ISB();
  SCB_EnableICache();
  SCB_EnableDCache();

  // 7. Run static C++ constructors and enter main().
  for (InitFn *fn = _preinit_array_start; fn < _preinit_array_end; ++fn) {
    (*fn)();
  }
  for (InitFn *fn = _init_array_start; fn < _init_array_end; ++fn) {
    (*fn)();
  }

  __DSB();
  __ISB();
  __enable_irq();

  (void)clak2_app_main();
  while (true) {
    __WFI();
  }
}

// Naked Reset_Handler executes ExitRun0Mode() strictly in registers BEFORE any
// RAM or stack write [REQ-BOOT-01].
CLAK2_NAKED void Reset_Handler() noexcept {
  asm volatile(
      "cpsid i\n"
      "ldr sp, =_estack\n"
      "ldr r0, =0x58024800\n" // PWR_BASE
      "ldr r1, [r0, #0x0C]\n" // PWR->CR3 (reset 0x06 illegal if kept)
      "bic r1, r1, #0x3D\n"   // clear SMPSLEVEL|SMPSEXTHP|SCUEN/SMPSEN|BYPASS
      "orr r1, r1, #0x02\n"   // PWR_CR3_LDOEN = 1 (legal LDO-only)
      "str r1, [r0, #0x0C]\n"
      "ldr r2, =2000000\n"
      "1:\n"
      "ldr r1, [r0, #0x04]\n" // PWR->CSR1
      "tst r1, #0x2000\n"     // PWR_CSR1_ACTVOSRDY
      "bne 2f\n"
      "subs r2, r2, #1\n"
      "bne 1b\n"
      "2:\n"
      "dsb\n"
      "isb\n"
      "bl clak2_boot_init\n"
      "3:\n"
      "b 3b\n");
}

void clak2_fault_capture_c(FaultKind kind, uint32_t *stacked_frame,
                           uint32_t orig_sp) noexcept {
  RecordFaultAndHalt(kind, stacked_frame, orig_sp);
}

#define CLAK2_DEFINE_FAULT_HANDLER(name, kind_expr)                            \
  CLAK2_NAKED void name() noexcept {                                           \
    asm volatile("cpsid i\n"                                                   \
                 "tst lr, #4\n"                                                \
                 "ite eq\n"                                                    \
                 "mrseq r1, msp\n"                                             \
                 "mrsne r1, psp\n"                                             \
                 "mov r2, r1\n"                                                \
                 "ldr sp, =_eemergency_stack\n"                                \
                 "mov r0, %0\n"                                                \
                 "b clak2_fault_capture_c\n"                                   \
                 :                                                             \
                 : "i"(static_cast<uint32_t>(kind_expr)));                     \
  }

CLAK2_DEFINE_FAULT_HANDLER(Default_Handler, FaultKind::kUnexpectedIrq)
CLAK2_DEFINE_FAULT_HANDLER(NMI_Handler, FaultKind::kNmi)
CLAK2_DEFINE_FAULT_HANDLER(HardFault_Handler, FaultKind::kHardFault)
CLAK2_DEFINE_FAULT_HANDLER(MemManage_Handler, FaultKind::kMemManage)
CLAK2_DEFINE_FAULT_HANDLER(BusFault_Handler, FaultKind::kBusFault)
CLAK2_DEFINE_FAULT_HANDLER(UsageFault_Handler, FaultKind::kUsageFault)

// Weak aliases for application-implemented IRQs.
[[gnu::weak, gnu::alias("Default_Handler")]] void SVC_Handler();
[[gnu::weak, gnu::alias("Default_Handler")]] void DebugMon_Handler();
[[gnu::weak, gnu::alias("Default_Handler")]] void PendSV_Handler();
[[gnu::weak, gnu::alias("Default_Handler")]] void SysTick_Handler();
[[gnu::weak, gnu::alias("Default_Handler")]] void DMA1_Stream0_IRQHandler();
[[gnu::weak, gnu::alias("Default_Handler")]] void DMA1_Stream1_IRQHandler();
[[gnu::weak, gnu::alias("Default_Handler")]] void OTG_HS_IRQHandler();
[[gnu::weak, gnu::alias("Default_Handler")]] void SAI2_IRQHandler();
[[gnu::weak, gnu::alias("Default_Handler")]] void COMP_IRQHandler();
[[gnu::weak, gnu::alias("Default_Handler")]] void LPUART1_IRQHandler();
[[gnu::weak, gnu::alias("Default_Handler")]] void DTS_IRQHandler();

using VectorFn = void (*)();

// Complete 171-entry STM32H7B0VBT6 vector table (16 core + 155 external IRQs).
CLAK2_USED CLAK2_SECTION(
    ".isr_vector") const std::array<VectorFn, 171> g_pfnVectors = {
    reinterpret_cast<VectorFn>(&_estack), // 0: Initial MSP
    Reset_Handler,                        // 1: Reset
    NMI_Handler,                          // 2: NMI
    HardFault_Handler,                    // 3: HardFault
    MemManage_Handler,                    // 4: MemManage
    BusFault_Handler,                     // 5: BusFault
    UsageFault_Handler,                   // 6: UsageFault
    nullptr,                              // 7: Reserved
    nullptr,                              // 8: Reserved
    nullptr,                              // 9: Reserved
    nullptr,                              // 10: Reserved
    SVC_Handler,                          // 11: SVCall
    DebugMon_Handler,                     // 12: DebugMon
    nullptr,                              // 13: Reserved
    PendSV_Handler,                       // 14: PendSV
    SysTick_Handler,                      // 15: SysTick
    // External IRQs 0..154 (slot = 16 + IRQn)
    Default_Handler,         // IRQ 0: WWDG
    Default_Handler,         // IRQ 1: PVD_PVM
    Default_Handler,         // IRQ 2: RTC_TAMP_STAMP_CSS_LSE
    Default_Handler,         // IRQ 3: RTC_WKUP
    Default_Handler,         // IRQ 4: FLASH
    Default_Handler,         // IRQ 5: RCC
    Default_Handler,         // IRQ 6: EXTI0
    Default_Handler,         // IRQ 7: EXTI1
    Default_Handler,         // IRQ 8: EXTI2
    Default_Handler,         // IRQ 9: EXTI3
    Default_Handler,         // IRQ 10: EXTI4
    DMA1_Stream0_IRQHandler, // IRQ 11: DMA1_Stream0 (ADC1)
    DMA1_Stream1_IRQHandler, // IRQ 12: DMA1_Stream1 (SAI2_A)
    Default_Handler,         // IRQ 13: DMA1_Stream2
    Default_Handler,         // IRQ 14: DMA1_Stream3
    Default_Handler,         // IRQ 15: DMA1_Stream4
    Default_Handler,         // IRQ 16: DMA1_Stream5
    Default_Handler,         // IRQ 17: DMA1_Stream6
    Default_Handler,         // IRQ 18: ADC
    Default_Handler,         // IRQ 19: FDCAN1_IT0
    Default_Handler,         // IRQ 20: FDCAN2_IT0
    Default_Handler,         // IRQ 21: FDCAN1_IT1
    Default_Handler,         // IRQ 22: FDCAN2_IT1
    Default_Handler,         // IRQ 23: EXTI9_5
    Default_Handler,         // IRQ 24: TIM1_BRK
    Default_Handler,         // IRQ 25: TIM1_UP
    Default_Handler,         // IRQ 26: TIM1_TRG_COM
    Default_Handler,         // IRQ 27: TIM1_CC
    Default_Handler,         // IRQ 28: TIM2
    Default_Handler,         // IRQ 29: TIM3
    Default_Handler,         // IRQ 30: TIM4
    Default_Handler,         // IRQ 31: I2C1_EV
    Default_Handler,         // IRQ 32: I2C1_ER
    Default_Handler,         // IRQ 33: I2C2_EV
    Default_Handler,         // IRQ 34: I2C2_ER
    Default_Handler,         // IRQ 35: SPI1
    Default_Handler,         // IRQ 36: SPI2
    Default_Handler,         // IRQ 37: USART1
    Default_Handler,         // IRQ 38: USART2
    Default_Handler,         // IRQ 39: USART3
    Default_Handler,         // IRQ 40: EXTI15_10
    Default_Handler,         // IRQ 41: RTC_Alarm
    Default_Handler,         // IRQ 42: DFSDM2
    Default_Handler,         // IRQ 43: TIM8_BRK_TIM12
    Default_Handler,         // IRQ 44: TIM8_UP_TIM13
    Default_Handler,         // IRQ 45: TIM8_TRG_COM_TIM14
    Default_Handler,         // IRQ 46: TIM8_CC
    Default_Handler,         // IRQ 47: DMA1_Stream7
    Default_Handler,         // IRQ 48: FMC
    Default_Handler,         // IRQ 49: SDMMC1
    Default_Handler,         // IRQ 50: TIM5
    Default_Handler,         // IRQ 51: SPI3
    Default_Handler,         // IRQ 52: UART4
    Default_Handler,         // IRQ 53: UART5
    Default_Handler,         // IRQ 54: TIM6_DAC
    Default_Handler,         // IRQ 55: TIM7
    Default_Handler,         // IRQ 56: DMA2_Stream0
    Default_Handler,         // IRQ 57: DMA2_Stream1
    Default_Handler,         // IRQ 58: DMA2_Stream2
    Default_Handler,         // IRQ 59: DMA2_Stream3
    Default_Handler,         // IRQ 60: DMA2_Stream4
    nullptr,                 // IRQ 61: Reserved
    nullptr,                 // IRQ 62: Reserved
    Default_Handler,         // IRQ 63: FDCAN_CAL
    Default_Handler,         // IRQ 64: DFSDM1_FLT4
    Default_Handler,         // IRQ 65: DFSDM1_FLT5
    Default_Handler,         // IRQ 66: DFSDM1_FLT6
    Default_Handler,         // IRQ 67: DFSDM1_FLT7
    Default_Handler,         // IRQ 68: DMA2_Stream5
    Default_Handler,         // IRQ 69: DMA2_Stream6
    Default_Handler,         // IRQ 70: DMA2_Stream7
    Default_Handler,         // IRQ 71: USART6
    Default_Handler,         // IRQ 72: I2C3_EV
    Default_Handler,         // IRQ 73: I2C3_ER
    Default_Handler,         // IRQ 74: OTG_HS_EP1_OUT
    Default_Handler,         // IRQ 75: OTG_HS_EP1_IN
    Default_Handler,         // IRQ 76: OTG_HS_WKUP
    OTG_HS_IRQHandler,       // IRQ 77: OTG_HS
    Default_Handler,         // IRQ 78: DCMI_PSSI
    Default_Handler,         // IRQ 79: CRYP
    Default_Handler,         // IRQ 80: HASH_RNG
    Default_Handler,         // IRQ 81: FPU
    Default_Handler,         // IRQ 82: UART7
    Default_Handler,         // IRQ 83: UART8
    Default_Handler,         // IRQ 84: SPI4
    Default_Handler,         // IRQ 85: SPI5
    Default_Handler,         // IRQ 86: SPI6
    Default_Handler,         // IRQ 87: SAI1
    Default_Handler,         // IRQ 88: LTDC
    Default_Handler,         // IRQ 89: LTDC_ER
    Default_Handler,         // IRQ 90: DMA2D
    SAI2_IRQHandler,         // IRQ 91: SAI2
    Default_Handler,         // IRQ 92: OCTOSPI1
    Default_Handler,         // IRQ 93: LPTIM1
    Default_Handler,         // IRQ 94: CEC
    Default_Handler,         // IRQ 95: I2C4_EV
    Default_Handler,         // IRQ 96: I2C4_ER
    Default_Handler,         // IRQ 97: SPDIF_RX
    nullptr,                 // IRQ 98: Reserved
    nullptr,                 // IRQ 99: Reserved
    nullptr,                 // IRQ 100: Reserved
    nullptr,                 // IRQ 101: Reserved
    Default_Handler,         // IRQ 102: DMAMUX1_OVR
    nullptr,                 // IRQ 103: Reserved
    nullptr,                 // IRQ 104: Reserved
    nullptr,                 // IRQ 105: Reserved
    nullptr,                 // IRQ 106: Reserved
    nullptr,                 // IRQ 107: Reserved
    nullptr,                 // IRQ 108: Reserved
    nullptr,                 // IRQ 109: Reserved
    Default_Handler,         // IRQ 110: DFSDM1_FLT0
    Default_Handler,         // IRQ 111: DFSDM1_FLT1
    Default_Handler,         // IRQ 112: DFSDM1_FLT2
    Default_Handler,         // IRQ 113: DFSDM1_FLT3
    nullptr,                 // IRQ 114: Reserved
    Default_Handler,         // IRQ 115: SWPMI1
    Default_Handler,         // IRQ 116: TIM15
    Default_Handler,         // IRQ 117: TIM16
    Default_Handler,         // IRQ 118: TIM17
    Default_Handler,         // IRQ 119: MDIOS_WKUP
    Default_Handler,         // IRQ 120: MDIOS
    Default_Handler,         // IRQ 121: JPEG
    Default_Handler,         // IRQ 122: MDMA
    nullptr,                 // IRQ 123: Reserved
    Default_Handler,         // IRQ 124: SDMMC2
    Default_Handler,         // IRQ 125: HSEM1
    nullptr,                 // IRQ 126: Reserved
    Default_Handler,         // IRQ 127: DAC2
    Default_Handler,         // IRQ 128: DMAMUX2_OVR
    Default_Handler,         // IRQ 129: BDMA2_Channel0
    Default_Handler,         // IRQ 130: BDMA2_Channel1
    Default_Handler,         // IRQ 131: BDMA2_Channel2
    Default_Handler,         // IRQ 132: BDMA2_Channel3
    Default_Handler,         // IRQ 133: BDMA2_Channel4
    Default_Handler,         // IRQ 134: BDMA2_Channel5
    Default_Handler,         // IRQ 135: BDMA2_Channel6
    Default_Handler,         // IRQ 136: BDMA2_Channel7
    COMP_IRQHandler,         // IRQ 137: COMP
    Default_Handler,         // IRQ 138: LPTIM2
    Default_Handler,         // IRQ 139: LPTIM3
    Default_Handler,         // IRQ 140: UART9
    Default_Handler,         // IRQ 141: USART10
    LPUART1_IRQHandler,      // IRQ 142: LPUART1
    Default_Handler,         // IRQ 143: WWDG_RST
    Default_Handler,         // IRQ 144: CRS
    Default_Handler,         // IRQ 145: ECC
    nullptr,                 // IRQ 146: Reserved
    DTS_IRQHandler,          // IRQ 147: DTS
    nullptr,                 // IRQ 148: Reserved
    Default_Handler,         // IRQ 149: WAKEUP_PIN
    Default_Handler,         // IRQ 150: OCTOSPI2
    Default_Handler,         // IRQ 151: OTFDEC1
    Default_Handler,         // IRQ 152: OTFDEC2
    Default_Handler,         // IRQ 153: GFXMMU
    Default_Handler,         // IRQ 154: BDMA1
};

} // extern "C"
