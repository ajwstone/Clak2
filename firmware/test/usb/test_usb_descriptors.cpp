#include "clak2/usb/usb_descriptors.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include <gtest/gtest.h>

namespace clak2::usb {
namespace {

[[nodiscard]] constexpr uint16_t ReadLe16(std::span<const uint8_t> data,
                                          size_t offset) noexcept {
  return static_cast<uint16_t>(
      static_cast<uint16_t>(data[offset]) |
      static_cast<uint16_t>(static_cast<uint16_t>(data[offset + 1U]) << 8U));
}

TEST(UsbDescriptorsTest, DeviceDescriptorMatchesUsb20FullSpeedSpec) {
  const std::span<const uint8_t> dev = GetDeviceDescriptor();
  ASSERT_EQ(dev.size(), size_t{18U});
  EXPECT_EQ(dev[0], uint8_t{18U});
  EXPECT_EQ(dev[1], uint8_t{0x01U});               // DEVICE descriptor type
  EXPECT_EQ(ReadLe16(dev, 2U), uint16_t{0x0200U}); // bcdUSB = 2.00
  EXPECT_EQ(dev[7], uint8_t{64U});                 // bMaxPacketSize0 = 64
  EXPECT_EQ(ReadLe16(dev, 8U), kUsbVendorId);
  EXPECT_EQ(ReadLe16(dev, 10U), kUsbProductId);
  EXPECT_EQ(dev[14], uint8_t{1U}); // iManufacturer
  EXPECT_EQ(dev[15], uint8_t{2U}); // iProduct
  EXPECT_EQ(dev[16], uint8_t{3U}); // iSerialNumber
  EXPECT_EQ(dev[17], uint8_t{1U}); // bNumConfigurations
}

TEST(UsbDescriptorsTest, ConfigDescriptorStructureAndEndpointsAreValid) {
  const std::span<const uint8_t> cfg = GetConfigDescriptor();
  ASSERT_GE(cfg.size(), size_t{9U});
  EXPECT_EQ(cfg[0], uint8_t{9U});
  EXPECT_EQ(cfg[1], uint8_t{0x02U}); // CONFIGURATION descriptor type
  EXPECT_EQ(static_cast<size_t>(ReadLe16(cfg, 2U)), cfg.size());
  EXPECT_EQ(cfg[4], kTotalInterfaces);

  bool seen_itf_ac = false;
  bool seen_itf_as_alt0 = false;
  bool seen_itf_as_alt1 = false;
  bool seen_itf_as_alt2 = false;

  uint8_t current_itf = 0xFFU;
  uint8_t current_alt = 0xFFU;

  bool alt1_saw_96k_48k_24bit = false;
  bool alt2_saw_48k_16bit = false;
  bool alt1_saw_out_ep = false;
  bool alt2_saw_out_ep = false;
  uint32_t alt1_sync_ep_count = 0U;
  uint32_t alt2_sync_ep_count = 0U;

  size_t offset = 0U;
  while (offset < cfg.size()) {
    const uint8_t len = cfg[offset];
    ASSERT_GE(len, uint8_t{2U});
    ASSERT_LE(offset + len, cfg.size());
    const uint8_t desc_type = cfg[offset + 1U];

    if (desc_type == 0x04U) {
      // Standard Interface Descriptor
      ASSERT_EQ(len, uint8_t{9U});
      current_itf = cfg[offset + 2U];
      current_alt = cfg[offset + 3U];
      const uint8_t num_eps = cfg[offset + 4U];
      if (current_itf == kItfAudioControl) {
        EXPECT_EQ(current_alt, uint8_t{0U});
        EXPECT_EQ(num_eps, uint8_t{0U});
        seen_itf_ac = true;
      } else if (current_itf == kItfAudioStreaming) {
        if (current_alt == kAltZeroBandwidth) {
          EXPECT_EQ(num_eps, uint8_t{0U});
          seen_itf_as_alt0 = true;
        } else if (current_alt == kAlt24BitPacked) {
          EXPECT_EQ(num_eps, uint8_t{2U});
          seen_itf_as_alt1 = true;
        } else if (current_alt == kAlt16Bit) {
          EXPECT_EQ(num_eps, uint8_t{2U});
          seen_itf_as_alt2 = true;
        } else {
          ADD_FAILURE() << "Unexpected AS alt setting: "
                        << static_cast<uint32_t>(current_alt);
        }
      } else {
        ADD_FAILURE() << "Unexpected interface number: "
                      << static_cast<uint32_t>(current_itf);
      }
    } else if (desc_type == 0x24U && current_itf == kItfAudioStreaming) {
      // Class-specific AS descriptor
      const uint8_t subtype = cfg[offset + 2U];
      if (subtype == 0x02U) {
        if (current_alt == kAlt24BitPacked) {
          // Type I Format Descriptor (14 B): 96 kHz listed first, then 48 kHz
          ASSERT_EQ(len, uint8_t{14U});
          EXPECT_EQ(cfg[offset + 3U], uint8_t{0x01U}); // FORMAT_TYPE_I
          EXPECT_EQ(cfg[offset + 4U], uint8_t{2U});    // bNrChannels = 2
          EXPECT_EQ(cfg[offset + 5U], uint8_t{3U});    // bSubframeSize = 3
          EXPECT_EQ(cfg[offset + 6U], uint8_t{24U});   // bBitResolution = 24
          EXPECT_EQ(cfg[offset + 7U], uint8_t{2U});    // bSamFreqType = 2
          // tSamFreq[0] = 96000 Hz (0x017700 LE)
          EXPECT_EQ(cfg[offset + 8U], uint8_t{0x00U});
          EXPECT_EQ(cfg[offset + 9U], uint8_t{0x77U});
          EXPECT_EQ(cfg[offset + 10U], uint8_t{0x01U});
          // tSamFreq[1] = 48000 Hz (0x00BB80 LE)
          EXPECT_EQ(cfg[offset + 11U], uint8_t{0x80U});
          EXPECT_EQ(cfg[offset + 12U], uint8_t{0xBBU});
          EXPECT_EQ(cfg[offset + 13U], uint8_t{0x00U});
          alt1_saw_96k_48k_24bit = true;
        } else if (current_alt == kAlt16Bit) {
          // Type I Format Descriptor (11 B): 48 kHz only
          ASSERT_EQ(len, uint8_t{11U});
          EXPECT_EQ(cfg[offset + 3U], uint8_t{0x01U}); // FORMAT_TYPE_I
          EXPECT_EQ(cfg[offset + 4U], uint8_t{2U});    // bNrChannels = 2
          EXPECT_EQ(cfg[offset + 5U], uint8_t{2U});    // bSubframeSize = 2
          EXPECT_EQ(cfg[offset + 6U], uint8_t{16U});   // bBitResolution = 16
          EXPECT_EQ(cfg[offset + 7U], uint8_t{1U});    // bSamFreqType = 1
          EXPECT_EQ(cfg[offset + 8U], uint8_t{0x80U});
          EXPECT_EQ(cfg[offset + 9U], uint8_t{0xBBU});
          EXPECT_EQ(cfg[offset + 10U], uint8_t{0x00U});
          alt2_saw_48k_16bit = true;
        }
      }
    } else if (desc_type == 0x05U && current_itf == kItfAudioStreaming) {
      // Standard AS Audio Endpoint Descriptor (9 B)
      ASSERT_EQ(len, uint8_t{9U});
      const uint8_t ep_addr = cfg[offset + 2U];
      const uint16_t max_pkt = ReadLe16(cfg, offset + 4U);
      if (ep_addr == kEpOutAudio) {
        if (current_alt == kAlt24BitPacked) {
          EXPECT_EQ(max_pkt, kEpOutMaxPacketAlt1);
          EXPECT_EQ(max_pkt, uint16_t{582U});
          alt1_saw_out_ep = true;
        } else if (current_alt == kAlt16Bit) {
          EXPECT_EQ(max_pkt, kEpOutMaxPacketAlt2);
          EXPECT_EQ(max_pkt, uint16_t{196U});
          alt2_saw_out_ep = true;
        }
      } else if (ep_addr == kEpInFeedback) {
        EXPECT_EQ(max_pkt, static_cast<uint16_t>(kFeedbackPacketSize));
        EXPECT_EQ(cfg[offset + 7U], uint8_t{1U}); // bRefresh = 1
        if (current_alt == kAlt24BitPacked) {
          ++alt1_sync_ep_count;
        } else if (current_alt == kAlt16Bit) {
          ++alt2_sync_ep_count;
        }
      }
    }

    offset += len;
  }

  EXPECT_EQ(offset, cfg.size());
  EXPECT_EQ(cfg.size(), size_t{177U});
  EXPECT_TRUE(seen_itf_ac);
  EXPECT_TRUE(seen_itf_as_alt0);
  EXPECT_TRUE(seen_itf_as_alt1);
  EXPECT_TRUE(seen_itf_as_alt2);
  EXPECT_TRUE(alt1_saw_96k_48k_24bit);
  EXPECT_TRUE(alt2_saw_48k_16bit);
  EXPECT_TRUE(alt1_saw_out_ep);
  EXPECT_TRUE(alt2_saw_out_ep);
  EXPECT_EQ(alt1_sync_ep_count, 1U);
  EXPECT_EQ(alt2_sync_ep_count, 1U);
}

TEST(UsbDescriptorsTest, StringDescriptorsAndSerialFormatting) {
  const std::span<const uint16_t> langid = GetStringDescriptor(0U);
  ASSERT_EQ(langid.size(), size_t{2U});
  EXPECT_EQ(langid[0], uint16_t{0x0304U});
  EXPECT_EQ(langid[1], uint16_t{0x0409U});

  const std::span<const uint16_t> manufacturer = GetStringDescriptor(1U);
  ASSERT_GT(manufacturer.size(), size_t{1U});
  EXPECT_EQ(static_cast<uint32_t>(manufacturer[0] >> 8U), 0x03U);
  EXPECT_EQ(static_cast<size_t>(manufacturer[0] & 0xFFU),
            manufacturer.size() * 2U);

  const std::span<const uint16_t> product = GetStringDescriptor(2U);
  ASSERT_GT(product.size(), size_t{1U});
  EXPECT_EQ(static_cast<uint32_t>(product[0] >> 8U), 0x03U);
  EXPECT_EQ(static_cast<size_t>(product[0] & 0xFFU), product.size() * 2U);

  SetSerialFromUid(0xDEADBEEFU);
  const std::span<const uint16_t> serial = GetStringDescriptor(3U);
  ASSERT_EQ(serial.size(), size_t{9U});
  EXPECT_EQ(serial[0], uint16_t{0x0312U});

  constexpr std::array<uint16_t, 8U> kExpectedDeadBeef = {
      u'D', u'E', u'A', u'D', u'B', u'E', u'E', u'F',
  };
  for (size_t i = 0U; i < kExpectedDeadBeef.size(); ++i) {
    EXPECT_EQ(serial[1U + i], kExpectedDeadBeef[i]);
  }

  SetSerialFromUid(0x0123ABCDU);
  const std::span<const uint16_t> serial2 = GetStringDescriptor(3U);
  ASSERT_EQ(serial2.size(), size_t{9U});
  constexpr std::array<uint16_t, 8U> kExpectedHex = {
      u'0', u'1', u'2', u'3', u'A', u'B', u'C', u'D',
  };
  for (size_t i = 0U; i < kExpectedHex.size(); ++i) {
    EXPECT_EQ(serial2[1U + i], kExpectedHex[i]);
  }

  EXPECT_TRUE(GetStringDescriptor(4U).empty());
  EXPECT_TRUE(GetStringDescriptor(255U).empty());
}

} // namespace
} // namespace clak2::usb
