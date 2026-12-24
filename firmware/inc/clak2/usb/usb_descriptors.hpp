#pragma once

#include <cstdint>
#include <span>

/// @file usb_descriptors.hpp
/// @brief Self-contained composite UAC1 + WebUSB Vendor Bulk Full-Speed USB
/// descriptor tables and accessors for CLAK2.

namespace clak2::usb {

inline constexpr uint8_t kItfAudioControl = 0U;
inline constexpr uint8_t kItfAudioStreaming = 1U;
inline constexpr uint8_t kItfVendorWebUsb = 2U;
inline constexpr uint8_t kTotalInterfaces = 3U;

inline constexpr uint8_t kAltZeroBandwidth = 0U;
inline constexpr uint8_t kAlt24BitPacked = 1U;
inline constexpr uint8_t kAlt16Bit = 2U;

inline constexpr uint8_t kEpOutAudio = 0x01U;
inline constexpr uint8_t kEpInFeedback = 0x81U;
inline constexpr uint8_t kEpOutVendor = 0x02U;
inline constexpr uint8_t kEpInVendor = 0x82U;
inline constexpr uint16_t kEpVendorMaxPacket = 64U;

inline constexpr uint8_t kVendorReqWebUsb = 0x01U;
inline constexpr uint8_t kVendorReqMsOs20 = 0x02U;

inline constexpr uint16_t kEpOutMaxPacketAlt1 = 582U;
inline constexpr uint16_t kEpOutMaxPacketAlt2 = 196U;
inline constexpr uint8_t kFeedbackPacketSize = 3U;
inline constexpr uint8_t kFeedbackRefreshExp = 1U;

inline constexpr uint8_t kEntityInputTerminal = 0x01U;
inline constexpr uint8_t kEntityFeatureUnit = 0x02U;
inline constexpr uint8_t kEntityOutputTerminal = 0x03U;

inline constexpr uint16_t kUsbVendorId = 0xCAFEU;
inline constexpr uint16_t kUsbProductId = 0x4010U;

/// @brief Returns the USB 2.1 Full-Speed Composite Device Descriptor (18 B).
[[nodiscard]] std::span<const uint8_t> GetDeviceDescriptor() noexcept;

/// @brief Returns the composite UAC1 + Vendor Bulk Config Descriptor (208 B).
[[nodiscard]] std::span<const uint8_t> GetConfigDescriptor() noexcept;

/// @brief Returns the Binary Object Store (BOS) Descriptor (57 B) carrying
/// WebUSB and Microsoft OS 2.0 platform capability descriptors.
[[nodiscard]] std::span<const uint8_t> GetBosDescriptor() noexcept;

/// @brief Returns the Microsoft OS 2.0 Descriptor Set (178 B) binding WinUSB
/// strictly to Interface 2 (Vendor Bulk).
[[nodiscard]] std::span<const uint8_t> GetMsOs20Descriptor() noexcept;

/// @brief Formats the 32-bit device UID word as an 8-hex-digit serial string.
void SetSerialFromUid(uint32_t uid0) noexcept;

/// @brief Returns the UTF-16LE USB String Descriptor for the given index
/// (0 = LANGID 0x0409, 1 = Manufacturer, 2 = Product, 3 = Serial,
/// 4 = Vendor WebUSB interface; empty span otherwise).
[[nodiscard]] std::span<const uint16_t>
GetStringDescriptor(uint8_t index) noexcept;

} // namespace clak2::usb
