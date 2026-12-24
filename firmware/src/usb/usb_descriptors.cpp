#include "clak2/usb/usb_descriptors.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/common.hpp"
#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include "tusb.h"
#endif

namespace clak2::usb {
namespace {

inline constexpr uint8_t kDescDevice = 0x01U;
inline constexpr uint8_t kDescConfig = 0x02U;
inline constexpr uint8_t kDescString = 0x03U;
inline constexpr uint8_t kDescInterface = 0x04U;
inline constexpr uint8_t kDescEndpoint = 0x05U;
inline constexpr uint8_t kDescCsInterface = 0x24U;
inline constexpr uint8_t kDescCsEndpoint = 0x25U;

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
inline constexpr size_t kConfigTotalLen =
    kConfigHeaderLen + kAcInterfaceLen + kCsAcTotalLen + kAsAlt0Len +
    kAsAlt1StreamingLen + kAsAlt2StreamingLen;

static_assert(kCsAcTotalLen == 43U, "UAC1 CS AC section must be 43 bytes");
static_assert(kAsAlt1StreamingLen == 55U,
              "UAC1 AS Alt 1 streaming section must be 55 B");
static_assert(kAsAlt2StreamingLen == 52U,
              "UAC1 AS Alt 2 streaming section must be 52 B");
static_assert(kConfigTotalLen == 177U, "Total config descriptor must be 177 B");

inline constexpr std::array<uint8_t, 18U> kDeviceDescriptor = {
    18U,                   // bLength
    kDescDevice,           // bDescriptorType (DEVICE)
    0x00U,                 // bcdUSB LSB (2.00)
    0x02U,                 // bcdUSB MSB
    0x00U,                 // bDeviceClass
    0x00U,                 // bDeviceSubClass
    0x00U,                 // bDeviceProtocol
    64U,                   // bMaxPacketSize0
    LoByte(kUsbVendorId),  // idVendor LSB
    HiByte(kUsbVendorId),  // idVendor MSB
    LoByte(kUsbProductId), // idProduct LSB
    HiByte(kUsbProductId), // idProduct MSB
    0x00U,                 // bcdDevice LSB (2.00)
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
};

static_assert(kConfigDescriptor.size() == 177U,
              "Config descriptor size mismatch");
static_assert(kConfigDescriptor[2] ==
                  static_cast<uint8_t>(kConfigDescriptor.size() & 0xFFU),
              "Config descriptor wTotalLength LSB mismatch");
static_assert(kConfigDescriptor[3] ==
                  static_cast<uint8_t>((kConfigDescriptor.size() >> 8U) &
                                       0xFFU),
              "Config descriptor wTotalLength MSB mismatch");

inline constexpr std::array<uint16_t, 2U> kStringLangId = {
    MakeStringHeader(1U),
    kLangIdEnUs,
};

inline constexpr auto kStringManufacturer =
    MakeUsbStringDesc(std::to_array(u"CLAK2"));

inline constexpr auto kStringProduct =
    MakeUsbStringDesc(std::to_array(u"CLAK2 USB DAC"));

constinit auto g_string_serial = MakeUsbStringDesc(std::to_array(u"00000000"));

} // namespace

std::span<const uint8_t> GetDeviceDescriptor() noexcept {
  return kDeviceDescriptor;
}

std::span<const uint8_t> GetConfigDescriptor() noexcept {
  return kConfigDescriptor;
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
  default:
    return {};
  }
}

} // namespace clak2::usb

#if CLAK2_ARM_TARGET
extern "C" {

uint8_t const *tud_descriptor_device_cb(void) {
  return clak2::usb::GetDeviceDescriptor().data();
}

uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
  (void)index;
  return clak2::usb::GetConfigDescriptor().data();
}

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
  (void)langid;
  const auto desc = clak2::usb::GetStringDescriptor(index);
  return desc.empty() ? nullptr : desc.data();
}

} // extern "C"
#endif
