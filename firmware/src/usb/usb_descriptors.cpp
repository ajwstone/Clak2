#include "clak2/usb/usb_descriptors.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/common.hpp"
#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include <algorithm>

#include "tusb.h"
#endif

namespace clak2::usb {
namespace {

inline constexpr uint8_t kDescDevice = 0x01U;
inline constexpr uint8_t kDescConfig = 0x02U;
inline constexpr uint8_t kDescString = 0x03U;
inline constexpr uint8_t kDescInterface = 0x04U;
inline constexpr uint8_t kDescEndpoint = 0x05U;
inline constexpr uint8_t kDescIad = 0x0BU;
inline constexpr uint8_t kDescBos = 0x0FU;
inline constexpr uint8_t kDescDeviceCapability = 0x10U;
inline constexpr uint8_t kDescCsInterface = 0x24U;
inline constexpr uint8_t kDescCsEndpoint = 0x25U;

inline constexpr uint8_t kDevCapPlatform = 0x05U;
inline constexpr uint8_t kUsbClassMisc = 0xEFU;
inline constexpr uint8_t kSubClassCommon = 0x02U;
inline constexpr uint8_t kProtocolIad = 0x01U;
inline constexpr uint8_t kUsbClassVendor = 0xFFU;
inline constexpr uint8_t kEpAttrBulk = 0x02U;

inline constexpr uint8_t kUsbClassAudio = 0x01U;
inline constexpr uint8_t kSubClassAudioControl = 0x01U;
inline constexpr uint8_t kSubClassAudioStreaming = 0x02U;

inline constexpr uint8_t kAcHeader = 0x01U;
inline constexpr uint8_t kAcInputTerminal = 0x02U;
inline constexpr uint8_t kAcOutputTerminal = 0x03U;
inline constexpr uint8_t kAcFeatureUnit = 0x06U;

inline constexpr uint8_t kAsGeneral = 0x01U;
inline constexpr uint8_t kAsFormatType = 0x02U;
inline constexpr uint8_t kFormatTypeI = 0x01U;
inline constexpr uint16_t kPcmFormatTag = 0x0001U;

inline constexpr uint8_t kAttrSelfPowered = 0xC0U;
inline constexpr uint8_t kEpAttrIsoAsync = 0x05U;
inline constexpr uint8_t kEpAttrIsoFeedback = 0x01U;
inline constexpr uint8_t kCsEpGeneral = 0x01U;
inline constexpr uint8_t kCsEpAttrSampleFreqCtrl = 0x01U;

inline constexpr uint16_t kTermUsbStreaming = 0x0101U;
inline constexpr uint16_t kTermSpeaker = 0x0301U;
inline constexpr uint16_t kChannelConfigStereo = 0x0003U;
inline constexpr uint16_t kFuControlMute = 0x0001U;
inline constexpr uint16_t kLangIdEnUs = 0x0409U;

constexpr uint8_t LoByte(uint16_t val) noexcept {
  return static_cast<uint8_t>(val & 0x00FFU);
}

constexpr uint8_t HiByte(uint16_t val) noexcept {
  return static_cast<uint8_t>((val >> 8U) & 0x00FFU);
}

constexpr uint8_t Byte0(uint32_t val) noexcept {
  return static_cast<uint8_t>(val & 0xFFU);
}

constexpr uint8_t Byte1(uint32_t val) noexcept {
  return static_cast<uint8_t>((val >> 8U) & 0xFFU);
}

constexpr uint8_t Byte2(uint32_t val) noexcept {
  return static_cast<uint8_t>((val >> 16U) & 0xFFU);
}

constexpr uint16_t MakeStringHeader(size_t char_count) noexcept {
  const auto byte_len = static_cast<uint8_t>(2U + (char_count * 2U));
  return static_cast<uint16_t>((static_cast<uint16_t>(kDescString) << 8U) |
                               byte_len);
}

template <size_t N>
[[nodiscard]] consteval std::array<uint16_t, N>
MakeUsbStringDesc(std::array<char16_t, N> str) noexcept {
  static_assert(N >= 2U, "USB string descriptor must be non-empty");
  std::array<uint16_t, N> desc{};
  desc[0] = MakeStringHeader(N - 1U);
  for (size_t i = 0U; i < N - 1U; ++i) {
    desc[1U + i] = static_cast<uint16_t>(str[i]);
  }
  return desc;
}

inline constexpr size_t kConfigHeaderLen = 9U;
inline constexpr size_t kAudioIadLen = 8U;
inline constexpr size_t kAcInterfaceLen = 9U;
inline constexpr size_t kCsAcHeaderLen = 9U;
inline constexpr size_t kInputTerminalLen = 12U;
inline constexpr size_t kFeatureUnitLen = 13U;
inline constexpr size_t kOutputTerminalLen = 9U;
inline constexpr size_t kCsAcTotalLen =
    kCsAcHeaderLen + kInputTerminalLen + kFeatureUnitLen + kOutputTerminalLen;
inline constexpr size_t kAsAlt0Len = 9U;
inline constexpr size_t kAsAlt1StreamingLen = 9U + 7U + 14U + 9U + 7U + 9U;
inline constexpr size_t kAsAlt2StreamingLen = 9U + 7U + 11U + 9U + 7U + 9U;
inline constexpr size_t kVendorItfLen = 9U + 7U + 7U;
inline constexpr size_t kConfigTotalLen =
    kConfigHeaderLen + kAudioIadLen + kAcInterfaceLen + kCsAcTotalLen +
    kAsAlt0Len + kAsAlt1StreamingLen + kAsAlt2StreamingLen + kVendorItfLen;

static_assert(kCsAcTotalLen == 43U, "UAC1 CS AC section must be 43 bytes");
static_assert(kAsAlt1StreamingLen == 55U,
              "UAC1 AS Alt 1 streaming section must be 55 B");
static_assert(kAsAlt2StreamingLen == 52U,
              "UAC1 AS Alt 2 streaming section must be 52 B");
static_assert(kVendorItfLen == 23U, "Vendor bulk interface must be 23 B");
static_assert(kConfigTotalLen == 208U, "Total config descriptor must be 208 B");

inline constexpr std::array<uint8_t, 18U> kDeviceDescriptor = {
    18U,                   // bLength
    kDescDevice,           // bDescriptorType (DEVICE)
    0x10U,                 // bcdUSB LSB (2.10 for BOS / WebUSB / MS OS 2.0)
    0x02U,                 // bcdUSB MSB
    kUsbClassMisc,         // bDeviceClass (Miscellaneous)
    kSubClassCommon,       // bDeviceSubClass (Common Class)
    kProtocolIad,          // bDeviceProtocol (Interface Association Descriptor)
    64U,                   // bMaxPacketSize0
    LoByte(kUsbVendorId),  // idVendor LSB
    HiByte(kUsbVendorId),  // idVendor MSB
    LoByte(kUsbProductId), // idProduct LSB
    HiByte(kUsbProductId), // idProduct MSB
    0x10U,                 // bcdDevice LSB (2.10)
    0x02U,                 // bcdDevice MSB
    1U,                    // iManufacturer
    2U,                    // iProduct
    3U,                    // iSerialNumber
    1U,                    // bNumConfigurations
};

inline constexpr std::array<uint8_t, kConfigTotalLen> kConfigDescriptor = {
    // Configuration Descriptor (9 B)
    9U,
    kDescConfig,
    LoByte(static_cast<uint16_t>(kConfigTotalLen)),
    HiByte(static_cast<uint16_t>(kConfigTotalLen)),
    kTotalInterfaces,
    1U,
    0U,
    kAttrSelfPowered,
    50U,

    // Interface Association Descriptor for UAC1 Audio function (8 B)
    8U,
    kDescIad,
    kItfAudioControl,
    2U,
    kUsbClassAudio,
    kSubClassAudioControl,
    0x00U,
    0U,

    // Standard AC Interface Descriptor (9 B)
    9U,
    kDescInterface,
    kItfAudioControl,
    0U,
    0U,
    kUsbClassAudio,
    kSubClassAudioControl,
    0x00U,
    0U,

    // Class-Specific AC Interface Header Descriptor (9 B)
    9U,
    kDescCsInterface,
    kAcHeader,
    0x00U,
    0x01U,
    LoByte(static_cast<uint16_t>(kCsAcTotalLen)),
    HiByte(static_cast<uint16_t>(kCsAcTotalLen)),
    1U,
    kItfAudioStreaming,

    // Input Terminal Descriptor (12 B)
    12U,
    kDescCsInterface,
    kAcInputTerminal,
    kEntityInputTerminal,
    LoByte(kTermUsbStreaming),
    HiByte(kTermUsbStreaming),
    0U,
    2U,
    LoByte(kChannelConfigStereo),
    HiByte(kChannelConfigStereo),
    0U,
    0U,

    // Feature Unit Descriptor (13 B): Master Mute only (L/R = 0x0000)
    13U,
    kDescCsInterface,
    kAcFeatureUnit,
    kEntityFeatureUnit,
    kEntityInputTerminal,
    2U,
    LoByte(kFuControlMute),
    HiByte(kFuControlMute),
    0x00U,
    0x00U,
    0x00U,
    0x00U,
    0U,

    // Output Terminal Descriptor (9 B)
    9U,
    kDescCsInterface,
    kAcOutputTerminal,
    kEntityOutputTerminal,
    LoByte(kTermSpeaker),
    HiByte(kTermSpeaker),
    0U,
    kEntityFeatureUnit,
    0U,

    // Standard AS Interface Descriptor - Alt 0 (Zero Bandwidth, 9 B)
    9U,
    kDescInterface,
    kItfAudioStreaming,
    kAltZeroBandwidth,
    0U,
    kUsbClassAudio,
    kSubClassAudioStreaming,
    0x00U,
    0U,

    // Standard AS Interface Descriptor - Alt 1 (24-bit packed, 96/48 kHz, 9 B)
    9U,
    kDescInterface,
    kItfAudioStreaming,
    kAlt24BitPacked,
    2U,
    kUsbClassAudio,
    kSubClassAudioStreaming,
    0x00U,
    0U,
    // CS AS General Descriptor (7 B)
    7U,
    kDescCsInterface,
    kAsGeneral,
    kEntityInputTerminal,
    1U,
    LoByte(kPcmFormatTag),
    HiByte(kPcmFormatTag),
    // Type I Format Descriptor (14 B): 96 kHz listed first to hint preference
    14U,
    kDescCsInterface,
    kAsFormatType,
    kFormatTypeI,
    2U,
    3U,
    24U,
    2U,
    Byte0(kAudioSampleRate96k),
    Byte1(kAudioSampleRate96k),
    Byte2(kAudioSampleRate96k), // tSamFreq[0] = 96000 Hz (0x017700 LE)
    Byte0(kAudioSampleRate48k),
    Byte1(kAudioSampleRate48k),
    Byte2(kAudioSampleRate48k), // tSamFreq[1] = 48000 Hz (0x00BB80 LE)
    // Standard AS Isochronous Data OUT Endpoint Descriptor (9 B)
    9U,
    kDescEndpoint,
    kEpOutAudio,
    kEpAttrIsoAsync,
    LoByte(kEpOutMaxPacketAlt1),
    HiByte(kEpOutMaxPacketAlt1),
    1U,
    0U,
    kEpInFeedback,
    // CS AS Isochronous Data Endpoint Descriptor (7 B)
    7U,
    kDescCsEndpoint,
    kCsEpGeneral,
    kCsEpAttrSampleFreqCtrl,
    0U,
    0x00U,
    0x00U,
    // Standard AS Isochronous Synch Feedback IN Endpoint Descriptor (9 B)
    9U,
    kDescEndpoint,
    kEpInFeedback,
    kEpAttrIsoFeedback,
    kFeedbackPacketSize,
    0U,
    1U,
    kFeedbackRefreshExp,
    0U,

    // Standard AS Interface Descriptor - Alt 2 (16-bit, 48 kHz, 9 B)
    9U,
    kDescInterface,
    kItfAudioStreaming,
    kAlt16Bit,
    2U,
    kUsbClassAudio,
    kSubClassAudioStreaming,
    0x00U,
    0U,
    // CS AS General Descriptor (7 B)
    7U,
    kDescCsInterface,
    kAsGeneral,
    kEntityInputTerminal,
    1U,
    LoByte(kPcmFormatTag),
    HiByte(kPcmFormatTag),
    // Type I Format Descriptor (11 B)
    11U,
    kDescCsInterface,
    kAsFormatType,
    kFormatTypeI,
    2U,
    2U,
    16U,
    1U,
    Byte0(kAudioSampleRate48k),
    Byte1(kAudioSampleRate48k),
    Byte2(kAudioSampleRate48k),
    // Standard AS Isochronous Data OUT Endpoint Descriptor (9 B)
    9U,
    kDescEndpoint,
    kEpOutAudio,
    kEpAttrIsoAsync,
    LoByte(kEpOutMaxPacketAlt2),
    HiByte(kEpOutMaxPacketAlt2),
    1U,
    0U,
    kEpInFeedback,
    // CS AS Isochronous Data Endpoint Descriptor (7 B)
    7U,
    kDescCsEndpoint,
    kCsEpGeneral,
    kCsEpAttrSampleFreqCtrl,
    0U,
    0x00U,
    0x00U,
    // Standard AS Isochronous Synch Feedback IN Endpoint Descriptor (9 B)
    9U,
    kDescEndpoint,
    kEpInFeedback,
    kEpAttrIsoFeedback,
    kFeedbackPacketSize,
    0U,
    1U,
    kFeedbackRefreshExp,
    0U,

    // Vendor-Specific Bulk Interface Descriptor (WebUSB DSP Control, 9 B)
    9U,
    kDescInterface,
    kItfVendorWebUsb,
    0U,
    2U,
    kUsbClassVendor,
    0x00U,
    0x00U,
    4U,
    // Bulk OUT Endpoint Descriptor (7 B)
    7U,
    kDescEndpoint,
    kEpOutVendor,
    kEpAttrBulk,
    LoByte(kEpVendorMaxPacket),
    HiByte(kEpVendorMaxPacket),
    0U,
    // Bulk IN Endpoint Descriptor (7 B)
    7U,
    kDescEndpoint,
    kEpInVendor,
    kEpAttrBulk,
    LoByte(kEpVendorMaxPacket),
    HiByte(kEpVendorMaxPacket),
    0U,
};

static_assert(kConfigDescriptor.size() == 208U,
              "Config descriptor size mismatch");
static_assert(kConfigDescriptor[2] ==
                  static_cast<uint8_t>(kConfigDescriptor.size() & 0xFFU),
              "Config descriptor wTotalLength LSB mismatch");
static_assert(kConfigDescriptor[3] ==
                  static_cast<uint8_t>((kConfigDescriptor.size() >> 8U) &
                                       0xFFU),
              "Config descriptor wTotalLength MSB mismatch");

inline constexpr uint16_t kMsOs20DescLen = 0x00B2U;
inline constexpr uint16_t kBosTotalLen = 5U + 24U + 28U;

inline constexpr std::array<uint8_t, kBosTotalLen> kBosDescriptor = {
    // BOS Header (5 B): 2 platform capability descriptors
    5U,
    kDescBos,
    LoByte(kBosTotalLen),
    HiByte(kBosTotalLen),
    2U,

    // WebUSB Platform Capability Descriptor (24 B)
    // UUID {3408b638-09a9-47a0-8bfd-a0768815b665}
    24U,
    kDescDeviceCapability,
    kDevCapPlatform,
    0x00U,
    0x38U,
    0xB6U,
    0x08U,
    0x34U,
    0xA9U,
    0x09U,
    0xA0U,
    0x47U,
    0x8BU,
    0xFDU,
    0xA0U,
    0x76U,
    0x88U,
    0x15U,
    0xB6U,
    0x65U,
    0x00U,
    0x01U,
    kVendorReqWebUsb,
    0x00U,

    // Microsoft OS 2.0 Platform Capability Descriptor (28 B)
    // UUID {D8DD60DF-4589-4CC7-9CD2-659D9E648A9F}
    28U,
    kDescDeviceCapability,
    kDevCapPlatform,
    0x00U,
    0xDFU,
    0x60U,
    0xDDU,
    0xD8U,
    0x89U,
    0x45U,
    0xC7U,
    0x4CU,
    0x9CU,
    0xD2U,
    0x65U,
    0x9DU,
    0x9EU,
    0x64U,
    0x8AU,
    0x9FU,
    0x00U,
    0x00U,
    0x03U,
    0x06U,
    LoByte(kMsOs20DescLen),
    HiByte(kMsOs20DescLen),
    kVendorReqMsOs20,
    0x00U,
};

static_assert(kBosDescriptor.size() == 57U, "BOS descriptor must be 57 B");

inline constexpr std::array<uint8_t, kMsOs20DescLen> kMsOs20Descriptor = {
    // Set header (10 B): length, type 0x0000, Windows 8.1+, total length
    0x0AU,
    0x00U,
    0x00U,
    0x00U,
    0x00U,
    0x00U,
    0x03U,
    0x06U,
    LoByte(kMsOs20DescLen),
    HiByte(kMsOs20DescLen),

    // Configuration subset header (8 B): config 0
    0x08U,
    0x00U,
    0x01U,
    0x00U,
    0x00U,
    0x00U,
    LoByte(kMsOs20DescLen - 0x0AU),
    HiByte(kMsOs20DescLen - 0x0AU),

    // Function subset header (8 B): scoped strictly to Interface 2 (Vendor)
    0x08U,
    0x00U,
    0x02U,
    0x00U,
    kItfVendorWebUsb,
    0x00U,
    LoByte(kMsOs20DescLen - 0x12U),
    HiByte(kMsOs20DescLen - 0x12U),

    // Compatible ID descriptor (20 B): "WINUSB\0\0"
    0x14U,
    0x00U,
    0x03U,
    0x00U,
    'W',
    'I',
    'N',
    'U',
    'S',
    'B',
    0x00U,
    0x00U,
    0x00U,
    0x00U,
    0x00U,
    0x00U,
    0x00U,
    0x00U,
    0x00U,
    0x00U,

    // Registry property descriptor (132 B): DeviceInterfaceGUIDs (REG_MULTI_SZ)
    LoByte(kMsOs20DescLen - 0x2EU),
    HiByte(kMsOs20DescLen - 0x2EU),
    0x04U,
    0x00U,
    0x07U,
    0x00U,
    0x2AU,
    0x00U,
    'D',
    0x00U,
    'e',
    0x00U,
    'v',
    0x00U,
    'i',
    0x00U,
    'c',
    0x00U,
    'e',
    0x00U,
    'I',
    0x00U,
    'n',
    0x00U,
    't',
    0x00U,
    'e',
    0x00U,
    'r',
    0x00U,
    'f',
    0x00U,
    'a',
    0x00U,
    'c',
    0x00U,
    'e',
    0x00U,
    'G',
    0x00U,
    'U',
    0x00U,
    'I',
    0x00U,
    'D',
    0x00U,
    's',
    0x00U,
    0x00U,
    0x00U,
    0x50U,
    0x00U,
    '{',
    0x00U,
    '9',
    0x00U,
    '7',
    0x00U,
    '5',
    0x00U,
    'F',
    0x00U,
    '4',
    0x00U,
    '4',
    0x00U,
    'D',
    0x00U,
    '9',
    0x00U,
    '-',
    0x00U,
    '0',
    0x00U,
    'D',
    0x00U,
    '0',
    0x00U,
    '8',
    0x00U,
    '-',
    0x00U,
    '4',
    0x00U,
    '3',
    0x00U,
    'F',
    0x00U,
    'D',
    0x00U,
    '-',
    0x00U,
    '8',
    0x00U,
    'B',
    0x00U,
    '3',
    0x00U,
    'E',
    0x00U,
    '-',
    0x00U,
    '1',
    0x00U,
    '2',
    0x00U,
    '7',
    0x00U,
    'C',
    0x00U,
    'A',
    0x00U,
    '8',
    0x00U,
    'A',
    0x00U,
    'F',
    0x00U,
    'F',
    0x00U,
    'F',
    0x00U,
    '9',
    0x00U,
    'D',
    0x00U,
    '}',
    0x00U,
    0x00U,
    0x00U,
    0x00U,
    0x00U,
};

static_assert(kMsOs20Descriptor.size() == 0xB2U,
              "MS OS 2.0 descriptor must be 0xB2 (178) bytes");

inline constexpr std::array<uint16_t, 2U> kStringLangId = {
    MakeStringHeader(1U),
    kLangIdEnUs,
};

inline constexpr auto kStringManufacturer =
    MakeUsbStringDesc(std::to_array(u"CLAK2"));

inline constexpr auto kStringProduct =
    MakeUsbStringDesc(std::to_array(u"CLAK2 USB DAC"));

inline constexpr auto kStringVendorWebUsb =
    MakeUsbStringDesc(std::to_array(u"CLAK2 DSP Control"));

constinit auto g_string_serial = MakeUsbStringDesc(std::to_array(u"00000000"));

} // namespace

std::span<const uint8_t> GetDeviceDescriptor() noexcept {
  return kDeviceDescriptor;
}

std::span<const uint8_t> GetConfigDescriptor() noexcept {
  return kConfigDescriptor;
}

std::span<const uint8_t> GetBosDescriptor() noexcept { return kBosDescriptor; }

std::span<const uint8_t> GetMsOs20Descriptor() noexcept {
  return kMsOs20Descriptor;
}

void SetSerialFromUid(uint32_t uid0) noexcept {
  static constexpr std::array<char, 16U> kHexDigits = {
      '0', '1', '2', '3', '4', '5', '6', '7',
      '8', '9', 'A', 'B', 'C', 'D', 'E', 'F',
  };
  for (size_t i = 0U; i < 8U; ++i) {
    const auto shift = static_cast<uint32_t>((7U - i) * 4U);
    const auto nibble = static_cast<size_t>((uid0 >> shift) & 0x0FU);
    g_string_serial[1U + i] =
        static_cast<uint16_t>(static_cast<uint8_t>(kHexDigits[nibble]));
  }
}

std::span<const uint16_t> GetStringDescriptor(uint8_t index) noexcept {
  switch (index) {
  case 0U:
    return kStringLangId;
  case 1U:
    return kStringManufacturer;
  case 2U:
    return kStringProduct;
  case 3U:
    return g_string_serial;
  case 4U:
    return kStringVendorWebUsb;
  default:
    return {};
  }
}

} // namespace clak2::usb

#if CLAK2_ARM_TARGET
namespace {
std::array<uint8_t, clak2::usb::kMsOs20DescLen> g_ms_os_20_tx_buf{};
} // namespace

extern "C" {

uint8_t const *tud_descriptor_device_cb(void) {
  return clak2::usb::GetDeviceDescriptor().data();
}

uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
  (void)index;
  return clak2::usb::GetConfigDescriptor().data();
}

uint8_t const *tud_descriptor_bos_cb(void) {
  return clak2::usb::GetBosDescriptor().data();
}

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
  (void)langid;
  const auto desc = clak2::usb::GetStringDescriptor(index);
  return desc.empty() ? nullptr : desc.data();
}

bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage,
                                tusb_control_request_t const *request) {
  if (stage != CONTROL_STAGE_SETUP) {
    return true;
  }
  if (request->bmRequestType_bit.type == TUSB_REQ_TYPE_VENDOR &&
      request->bRequest == clak2::usb::kVendorReqMsOs20 &&
      request->wIndex == 7U) {
    const auto desc = clak2::usb::GetMsOs20Descriptor();
    std::copy_n(desc.begin(), g_ms_os_20_tx_buf.size(),
                g_ms_os_20_tx_buf.begin());
    return tud_control_xfer(rhport, request, g_ms_os_20_tx_buf.data(),
                            static_cast<uint16_t>(g_ms_os_20_tx_buf.size()));
  }
  return false;
}

} // extern "C"
#endif
