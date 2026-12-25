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

template <size_t N> struct DescriptorBuilder {
  std::array<uint8_t, N> data{};
  size_t pos = 0U;

  constexpr void Push(uint8_t byte) noexcept { data[pos++] = byte; }

  constexpr void PushBytes(std::span<const uint8_t> bytes) noexcept {
    for (const uint8_t byte : bytes) {
      Push(byte);
    }
  }

  constexpr void PushU16Le(uint16_t val) noexcept {
    Push(LoByte(val));
    Push(HiByte(val));
  }

  constexpr void PushU24Le(uint32_t val) noexcept {
    Push(Byte0(val));
    Push(Byte1(val));
    Push(Byte2(val));
  }

  constexpr void PushUtf16Le(std::span<const char16_t> chars) noexcept {
    for (const char16_t ch : chars) {
      PushU16Le(static_cast<uint16_t>(ch));
    }
  }
};

constexpr size_t AsStreamingAltLen(size_t num_rates) noexcept {
  return 9U + 7U + (8U + (num_rates * 3U)) + 9U + 7U + 9U;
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
inline constexpr size_t kAsAlt1StreamingLen = AsStreamingAltLen(2U);
inline constexpr size_t kAsAlt2StreamingLen = AsStreamingAltLen(1U);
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

template <size_t N>
consteval void AppendAsEndpointBlock(DescriptorBuilder<N> &out,
                                     uint16_t max_packet_size) noexcept {
  // Standard AS Isochronous Data OUT Endpoint Descriptor (9 B)
  out.PushBytes(std::to_array<uint8_t>({
      9U,
      kDescEndpoint,
      kEpOutAudio,
      kEpAttrIsoAsync,
      LoByte(max_packet_size),
      HiByte(max_packet_size),
      1U,
      0U,
      kEpInFeedback,
  }));

  // CS AS Isochronous Data Endpoint Descriptor (7 B)
  out.PushBytes(std::to_array<uint8_t>({
      7U,
      kDescCsEndpoint,
      kCsEpGeneral,
      kCsEpAttrSampleFreqCtrl,
      0U,
      0x00U,
      0x00U,
  }));

  // Standard AS Isochronous Synch Feedback IN Endpoint Descriptor (9 B)
  out.PushBytes(std::to_array<uint8_t>({
      9U,
      kDescEndpoint,
      kEpInFeedback,
      kEpAttrIsoFeedback,
      kFeedbackPacketSize,
      0U,
      1U,
      kFeedbackRefreshExp,
      0U,
  }));
}

template <size_t N>
consteval void
AppendAsStreamingAlt(DescriptorBuilder<N> &out, uint8_t alt_setting,
                     uint8_t subframe_size, uint8_t bit_resolution,
                     uint16_t max_packet_size,
                     std::span<const uint32_t> sample_rates) noexcept {
  // Standard AS Interface Descriptor (9 B)
  out.PushBytes(std::to_array<uint8_t>({
      9U,
      kDescInterface,
      kItfAudioStreaming,
      alt_setting,
      2U,
      kUsbClassAudio,
      kSubClassAudioStreaming,
      0x00U,
      0U,
  }));

  // CS AS General Descriptor (7 B)
  out.PushBytes(std::to_array<uint8_t>({
      7U,
      kDescCsInterface,
      kAsGeneral,
      kEntityInputTerminal,
      1U,
      LoByte(kPcmFormatTag),
      HiByte(kPcmFormatTag),
  }));

  // Type I Format Descriptor (8 + 3 * sample_rates.size() B)
  const auto format_desc_len =
      static_cast<uint8_t>(8U + (sample_rates.size() * 3U));
  out.PushBytes(std::to_array<uint8_t>({
      format_desc_len,
      kDescCsInterface,
      kAsFormatType,
      kFormatTypeI,
      2U,
      subframe_size,
      bit_resolution,
      static_cast<uint8_t>(sample_rates.size()),
  }));
  for (const uint32_t rate : sample_rates) {
    out.PushU24Le(rate);
  }

  AppendAsEndpointBlock(out, max_packet_size);
}

[[nodiscard]] consteval auto MakeConfigDescriptor() noexcept {
  DescriptorBuilder<kConfigTotalLen> out{};

  // Configuration Descriptor (9 B)
  out.PushBytes(std::to_array<uint8_t>({
      9U,
      kDescConfig,
      LoByte(static_cast<uint16_t>(kConfigTotalLen)),
      HiByte(static_cast<uint16_t>(kConfigTotalLen)),
      kTotalInterfaces,
      1U,
      0U,
      kAttrSelfPowered,
      50U,
  }));

  // Interface Association Descriptor for UAC1 Audio function (8 B)
  out.PushBytes(std::to_array<uint8_t>({
      8U,
      kDescIad,
      kItfAudioControl,
      2U,
      kUsbClassAudio,
      kSubClassAudioControl,
      0x00U,
      0U,
  }));

  // Standard AC Interface Descriptor (9 B)
  out.PushBytes(std::to_array<uint8_t>({
      9U,
      kDescInterface,
      kItfAudioControl,
      0U,
      0U,
      kUsbClassAudio,
      kSubClassAudioControl,
      0x00U,
      0U,
  }));

  // Class-Specific AC Interface Header Descriptor (9 B)
  out.PushBytes(std::to_array<uint8_t>({
      9U,
      kDescCsInterface,
      kAcHeader,
      0x00U,
      0x01U,
      LoByte(static_cast<uint16_t>(kCsAcTotalLen)),
      HiByte(static_cast<uint16_t>(kCsAcTotalLen)),
      1U,
      kItfAudioStreaming,
  }));

  // Input Terminal Descriptor (12 B)
  out.PushBytes(std::to_array<uint8_t>({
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
  }));

  // Feature Unit Descriptor (13 B): Master Mute only (L/R = 0x0000)
  out.PushBytes(std::to_array<uint8_t>({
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
  }));

  // Output Terminal Descriptor (9 B)
  out.PushBytes(std::to_array<uint8_t>({
      9U,
      kDescCsInterface,
      kAcOutputTerminal,
      kEntityOutputTerminal,
      LoByte(kTermSpeaker),
      HiByte(kTermSpeaker),
      0U,
      kEntityFeatureUnit,
      0U,
  }));

  // Standard AS Interface Descriptor - Alt 0 (Zero Bandwidth, 9 B)
  out.PushBytes(std::to_array<uint8_t>({
      9U,
      kDescInterface,
      kItfAudioStreaming,
      kAltZeroBandwidth,
      0U,
      kUsbClassAudio,
      kSubClassAudioStreaming,
      0x00U,
      0U,
  }));

  // AS Alt 1 (24-bit packed, 96/48 kHz; 96 kHz listed first to hint preference)
  constexpr std::array<uint32_t, 2U> kAlt1SampleRates = {
      kAudioSampleRate96k,
      kAudioSampleRate48k,
  };
  AppendAsStreamingAlt(out, kAlt24BitPacked, 3U, 24U, kEpOutMaxPacketAlt1,
                       kAlt1SampleRates);

  // AS Alt 2 (16-bit, 48 kHz)
  constexpr std::array<uint32_t, 1U> kAlt2SampleRates = {
      kAudioSampleRate48k,
  };
  AppendAsStreamingAlt(out, kAlt16Bit, 2U, 16U, kEpOutMaxPacketAlt2,
                       kAlt2SampleRates);

  // Vendor-Specific Bulk Interface Descriptor (WebUSB DSP Control, 9 B)
  // followed by Bulk OUT (7 B) and Bulk IN (7 B) endpoints.
  out.PushBytes(std::to_array<uint8_t>({
      9U,
      kDescInterface,
      kItfVendorWebUsb,
      0U,
      2U,
      kUsbClassVendor,
      0x00U,
      0x00U,
      4U,
      7U,
      kDescEndpoint,
      kEpOutVendor,
      kEpAttrBulk,
      LoByte(kEpVendorMaxPacket),
      HiByte(kEpVendorMaxPacket),
      0U,
      7U,
      kDescEndpoint,
      kEpInVendor,
      kEpAttrBulk,
      LoByte(kEpVendorMaxPacket),
      HiByte(kEpVendorMaxPacket),
      0U,
  }));

  return out;
}

template <size_t NameN, size_t DataN>
[[nodiscard]] consteval auto
MakeMsOs20Descriptor(std::array<char16_t, NameN> prop_name,
                     std::array<char16_t, DataN> prop_guid) noexcept {
  static_assert(NameN >= 2U, "MS OS 2.0 property name must be non-empty");
  static_assert(DataN >= 2U, "MS OS 2.0 property GUID must be non-empty");

  constexpr uint16_t kSetHeaderLen = 10U;
  constexpr uint16_t kConfigSubsetHeaderLen = 8U;
  constexpr uint16_t kFuncSubsetHeaderLen = 8U;
  constexpr uint16_t kCompatIdDescLen = 20U;

  constexpr uint16_t kDescTypeSetHeader = 0x0000U;
  constexpr uint16_t kDescTypeConfigSubset = 0x0001U;
  constexpr uint16_t kDescTypeFuncSubset = 0x0002U;
  constexpr uint16_t kDescTypeCompatId = 0x0003U;
  constexpr uint16_t kDescTypeRegProp = 0x0004U;
  constexpr uint16_t kRegMultiSz = 0x0007U;

  constexpr auto kPropNameBytes = static_cast<uint16_t>(NameN * 2U);
  // REG_MULTI_SZ requires a double-null terminator; DataN includes one null.
  constexpr auto kPropDataBytes = static_cast<uint16_t>((DataN + 1U) * 2U);
  constexpr auto kRegPropLen =
      static_cast<uint16_t>(8U + kPropNameBytes + 2U + kPropDataBytes);
  constexpr auto kFuncSubsetLen = static_cast<uint16_t>(
      kFuncSubsetHeaderLen + kCompatIdDescLen + kRegPropLen);
  constexpr auto kConfigSubsetLen =
      static_cast<uint16_t>(kConfigSubsetHeaderLen + kFuncSubsetLen);
  constexpr auto kTotalLen =
      static_cast<uint16_t>(kSetHeaderLen + kConfigSubsetLen);

  DescriptorBuilder<kTotalLen> out{};

  // Set header (10 B): length, type 0x0000, Windows 8.1+, total length
  out.PushU16Le(kSetHeaderLen);
  out.PushU16Le(kDescTypeSetHeader);
  out.PushBytes(std::to_array<uint8_t>({0x00U, 0x00U, 0x03U, 0x06U}));
  out.PushU16Le(kTotalLen);

  // Configuration subset header (8 B): config 0
  out.PushU16Le(kConfigSubsetHeaderLen);
  out.PushU16Le(kDescTypeConfigSubset);
  out.Push(0x00U);
  out.Push(0x00U);
  out.PushU16Le(kConfigSubsetLen);

  // Function subset header (8 B): scoped strictly to Interface 2 (Vendor)
  out.PushU16Le(kFuncSubsetHeaderLen);
  out.PushU16Le(kDescTypeFuncSubset);
  out.Push(kItfVendorWebUsb);
  out.Push(0x00U);
  out.PushU16Le(kFuncSubsetLen);

  // Compatible ID descriptor (20 B): "WINUSB\0\0" + 8-byte zero sub-ID
  out.PushU16Le(kCompatIdDescLen);
  out.PushU16Le(kDescTypeCompatId);
  out.PushBytes(std::to_array<uint8_t>({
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
  }));

  // Registry property descriptor (132 B): DeviceInterfaceGUIDs (REG_MULTI_SZ)
  out.PushU16Le(kRegPropLen);
  out.PushU16Le(kDescTypeRegProp);
  out.PushU16Le(kRegMultiSz);
  out.PushU16Le(kPropNameBytes);
  out.PushUtf16Le(prop_name);
  out.PushU16Le(kPropDataBytes);
  out.PushUtf16Le(prop_guid);
  out.PushU16Le(0x0000U);

  return out;
}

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

inline constexpr auto kConfigBuilt = MakeConfigDescriptor();
static_assert(kConfigBuilt.pos == kConfigBuilt.data.size(),
              "Config descriptor builder byte count mismatch");
inline constexpr std::array<uint8_t, kConfigTotalLen> kConfigDescriptor =
    kConfigBuilt.data;

static_assert(kConfigDescriptor.size() == 208U,
              "Config descriptor size mismatch");
static_assert(kConfigDescriptor[2] ==
                  static_cast<uint8_t>(kConfigDescriptor.size() & 0xFFU),
              "Config descriptor wTotalLength LSB mismatch");
static_assert(kConfigDescriptor[3] ==
                  static_cast<uint8_t>((kConfigDescriptor.size() >> 8U) &
                                       0xFFU),
              "Config descriptor wTotalLength MSB mismatch");

inline constexpr auto kMsOs20Built = MakeMsOs20Descriptor(
    std::to_array(u"DeviceInterfaceGUIDs"),
    std::to_array(u"{975F44D9-0D08-43FD-8B3E-127CA8AFFF9D}"));
static_assert(kMsOs20Built.pos == kMsOs20Built.data.size(),
              "MS OS 2.0 descriptor builder byte count mismatch");
inline constexpr auto kMsOs20Descriptor = kMsOs20Built.data;
inline constexpr auto kMsOs20DescLen =
    static_cast<uint16_t>(kMsOs20Descriptor.size());

static_assert(kMsOs20Descriptor.size() == 0xB2U,
              "MS OS 2.0 descriptor must be 0xB2 (178) bytes");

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
      request->bmRequestType_bit.direction == TUSB_DIR_IN &&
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
