#ifndef TUSB_CONFIG_H_
#define TUSB_CONFIG_H_

#ifndef CFG_TUSB_MCU
#error "CFG_TUSB_MCU must be defined by the build system (e.g. OPT_MCU_STM32H7)"
#endif

// -----------------------------------------------------------------------------
// RootHub & Core Stack Configuration
// -----------------------------------------------------------------------------
#define BOARD_TUD_RHPORT 0
#define BOARD_TUD_MAX_SPEED OPT_MODE_FULL_SPEED

#define CFG_TUSB_RHPORT0_MODE (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)
#define CFG_TUSB_OS OPT_OS_NONE
#define CFG_TUSB_DEBUG 0

#define CFG_TUD_ENABLED 1
#define CFG_TUD_MAX_SPEED OPT_MODE_FULL_SPEED

// USB_OTG_HS embedded FS PHY uses DWC2 Slave/CPU-FIFO mode (no OTG DMA).
#ifndef CFG_TUD_DWC2_SLAVE_ENABLE
#define CFG_TUD_DWC2_SLAVE_ENABLE 1
#endif

#ifndef CFG_TUD_DWC2_DMA_ENABLE
#define CFG_TUD_DWC2_DMA_ENABLE 0
#endif

#define CFG_TUD_ENDPOINT0_SIZE 64

// -----------------------------------------------------------------------------
// Device Class Drivers (UAC1 Audio + WebUSB Vendor Bulk Control)
// -----------------------------------------------------------------------------
#define CFG_TUD_AUDIO 1
#define CFG_TUD_HID 0
#define CFG_TUD_CDC 0
#define CFG_TUD_MSC 0
#define CFG_TUD_MIDI 0
#define CFG_TUD_VENDOR 1

// Vendor bulk control endpoint (Interface 2: EP 0x02 OUT / EP 0x82 IN)
#define CFG_TUD_VENDOR_EPSIZE 64
#define CFG_TUD_VENDOR_RX_BUFSIZE 256
#define CFG_TUD_VENDOR_TX_BUFSIZE 256

// -----------------------------------------------------------------------------
// UAC1 Full-Speed Asynchronous Sink Audio Configuration
// -----------------------------------------------------------------------------
#define CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_RX 2
#define CFG_TUD_AUDIO_FUNC_1_N_BYTES_PER_SAMPLE_RX 3
#define CFG_TUD_AUDIO_FUNC_1_RESOLUTION_RX 24
#define CFG_TUD_AUDIO_FUNC_1_MAX_SAMPLE_RATE_FS 96000

// 97 frames * 6 bytes/frame @ 96 kHz (+1 frame async FS headroom) = 582 bytes
#define CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_FS 582U
#define CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_FS

// 4x packet software FIFO in DTCM (2328 B, CPU FIFO reads in DWC2 Slave mode)
#define CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ                                  \
  (4U * CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_FS)

#define CFG_TUD_AUDIO_FUNC_1_N_AS_INT 1

#define CFG_TUD_AUDIO_ENABLE_EP_OUT 1
#define CFG_TUD_AUDIO_ENABLE_FEEDBACK_EP 1
#define CFG_TUD_AUDIO_ENABLE_EP_IN 0
#define CFG_TUD_AUDIO_ENABLE_INTERRUPT_EP 0

#endif /* TUSB_CONFIG_H_ */
