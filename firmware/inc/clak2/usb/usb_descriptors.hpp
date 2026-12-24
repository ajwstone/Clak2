#pragma once

#include <cstdint>
#include <span>

/// @file usb_descriptors.hpp
/// @brief Self-contained UAC1 Full-Speed USB descriptor tables and accessors
/// for CLAK2.

namespace clak2::usb {

inline constexpr uint8_t kItfAudioControl = 0U;
inline constexpr uint8_t kItfAudioStreaming = 1U;
inline constexpr uint8_t kTotalInterfaces = 2U;

inline constexpr uint8_t kAltZeroBandwidth = 0U;
inline constexpr uint8_t kAlt24BitPacked = 1U;
inline constexpr uint8_t kAlt16Bit = 2U;

inline constexpr uint8_t kEpOutAudio = 0x01U;
inline constexpr uint8_t kEpInFeedback = 0x81U;

inline constexpr uint16_t kEpOutMaxPacketAlt1 = 582U;
inline constexpr uint16_t kEpOutMaxPacketAlt2 = 196U;
inline constexpr uint8_t kFeedbackPacketSize = 3U;
inline constexpr uint8_t kFeedbackRefreshExp = 1U;

inline constexpr uint8_t kEntityInputTerminal = 0x01U;
inline constexpr uint8_t kEntityFeatureUnit = 0x02U;
inline constexpr uint8_t kEntityOutputTerminal = 0x03U;

inline constexpr uint16_t kUsbVendorId = 0xCAFEU;
inline constexpr uint16_t kUsbProductId = 0x4010U;

/// @brief Returns the USB 2.0 Full-Speed Device Descriptor (18 bytes).
[[nodiscard]] std::span<const uint8_t> GetDeviceDescriptor() noexcept;

/// @brief Returns the UAC1 Full-Speed Configuration Descriptor (177 bytes).
[[nodiscard]] std::span<const uint8_t> GetConfigDescriptor() noexcept;

/// @brief Formats the 32-bit device UID word as an 8-hex-digit serial string.
void SetSerialFromUid(uint32_t uid0) noexcept;

/// @brief Returns the UTF-16LE USB String Descriptor for the given index
/// (0 = LANGID 0x0409, 1 = Manufacturer, 2 = Product, 3 = Serial; empty span
/// otherwise).
[[nodiscard]] std::span<const uint16_t>
GetStringDescriptor(uint8_t index) noexcept;

} // namespace clak2::usb
