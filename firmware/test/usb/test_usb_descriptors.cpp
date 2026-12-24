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
  EXPECT_EQ(ReadLe16(dev, 2U), uint16_t{0x0210U}); // bcdUSB = 2.10 (BOS)
  EXPECT_EQ(dev[4], uint8_t{0xEFU});               // Miscellaneous class
  EXPECT_EQ(dev[5], uint8_t{0x02U});               // Common subclass
  EXPECT_EQ(dev[6], uint8_t{0x01U});               // IAD protocol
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

  bool seen_iad_audio = false;
  bool seen_itf_ac = false;
  bool seen_itf_as_alt0 = false;
  bool seen_itf_as_alt1 = false;
  bool seen_itf_as_alt2 = false;
  bool seen_itf_vendor = false;
  bool seen_vendor_ep_out = false;
  bool seen_vendor_ep_in = false;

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

    if (desc_type == 0x0BU) {
      // Interface Association Descriptor (Audio function: interfaces 0..1)
      ASSERT_EQ(len, uint8_t{8U});
      EXPECT_EQ(cfg[offset + 2U], kItfAudioControl);
      EXPECT_EQ(cfg[offset + 3U], uint8_t{2U});
      EXPECT_EQ(cfg[offset + 4U], uint8_t{0x01U}); // Audio
      EXPECT_EQ(cfg[offset + 5U], uint8_t{0x01U}); // Audio Control
      seen_iad_audio = true;
    } else if (desc_type == 0x04U) {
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
      } else if (current_itf == kItfVendorWebUsb) {
        EXPECT_EQ(current_alt, uint8_t{0U});
        EXPECT_EQ(num_eps, uint8_t{2U});
        EXPECT_EQ(cfg[offset + 5U], uint8_t{0xFFU}); // Vendor-specific
        EXPECT_EQ(cfg[offset + 6U], uint8_t{0x00U});
        EXPECT_EQ(cfg[offset + 7U], uint8_t{0x00U});
        EXPECT_EQ(cfg[offset + 8U], uint8_t{4U}); // iInterface string index 4
        seen_itf_vendor = true;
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
    } else if (desc_type == 0x05U && current_itf == kItfVendorWebUsb) {
      // Standard Bulk Endpoint Descriptor (7 B)
      ASSERT_EQ(len, uint8_t{7U});
      const uint8_t ep_addr = cfg[offset + 2U];
      EXPECT_EQ(cfg[offset + 3U], uint8_t{0x02U}); // Bulk
      EXPECT_EQ(ReadLe16(cfg, offset + 4U), kEpVendorMaxPacket);
      EXPECT_EQ(cfg[offset + 6U], uint8_t{0U});
      if (ep_addr == kEpOutVendor) {
        seen_vendor_ep_out = true;
      } else if (ep_addr == kEpInVendor) {
        seen_vendor_ep_in = true;
      } else {
        ADD_FAILURE() << "Unexpected vendor EP addr: "
                      << static_cast<uint32_t>(ep_addr);
      }
    }

    offset += len;
  }

  EXPECT_EQ(offset, cfg.size());
  EXPECT_EQ(cfg.size(), size_t{208U});
  EXPECT_TRUE(seen_iad_audio);
  EXPECT_TRUE(seen_itf_ac);
  EXPECT_TRUE(seen_itf_as_alt0);
  EXPECT_TRUE(seen_itf_as_alt1);
  EXPECT_TRUE(seen_itf_as_alt2);
  EXPECT_TRUE(seen_itf_vendor);
  EXPECT_TRUE(seen_vendor_ep_out);
  EXPECT_TRUE(seen_vendor_ep_in);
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

  const std::span<const uint16_t> vendor_str = GetStringDescriptor(4U);
  ASSERT_GT(vendor_str.size(), size_t{1U});
  EXPECT_EQ(static_cast<uint32_t>(vendor_str[0] >> 8U), 0x03U);
  EXPECT_EQ(static_cast<size_t>(vendor_str[0] & 0xFFU), vendor_str.size() * 2U);

  EXPECT_TRUE(GetStringDescriptor(5U).empty());
  EXPECT_TRUE(GetStringDescriptor(255U).empty());
}

TEST(UsbDescriptorsTest, BosAndMsOs20DescriptorsAreValid) {
  const std::span<const uint8_t> bos = GetBosDescriptor();
  ASSERT_EQ(bos.size(), size_t{57U});
  EXPECT_EQ(bos[0], uint8_t{5U});
  EXPECT_EQ(bos[1], uint8_t{0x0FU}); // BOS descriptor
  EXPECT_EQ(static_cast<size_t>(ReadLe16(bos, 2U)), bos.size());
  EXPECT_EQ(bos[4], uint8_t{2U}); // 2 platform capabilities

  // WebUSB Platform Cap (offset 5, 24 B)
  EXPECT_EQ(bos[5], uint8_t{24U});
  EXPECT_EQ(bos[6], uint8_t{0x10U}); // DEVICE_CAPABILITY
  EXPECT_EQ(bos[7], uint8_t{0x05U}); // PLATFORM
  EXPECT_EQ(bos[27], kVendorReqWebUsb);

  // MS OS 2.0 Platform Cap (offset 29, 28 B)
  EXPECT_EQ(bos[29], uint8_t{28U});
  EXPECT_EQ(bos[30], uint8_t{0x10U}); // DEVICE_CAPABILITY
  EXPECT_EQ(bos[31], uint8_t{0x05U}); // PLATFORM
  EXPECT_EQ(ReadLe16(bos, 53U), uint16_t{0x00B2U});
  EXPECT_EQ(bos[55], kVendorReqMsOs20);

  const std::span<const uint8_t> msos = GetMsOs20Descriptor();
  ASSERT_EQ(msos.size(), size_t{0xB2U});
  EXPECT_EQ(ReadLe16(msos, 0U), uint16_t{0x000AU});
  EXPECT_EQ(ReadLe16(msos, 8U), uint16_t{0x00B2U});
  EXPECT_EQ(ReadLe16(msos, 18U), uint16_t{0x0008U}); // Function subset header
  EXPECT_EQ(msos[22], kItfVendorWebUsb);             // Scoped to Interface 2
  EXPECT_EQ(msos[30], uint8_t{'W'});
  EXPECT_EQ(msos[31], uint8_t{'I'});
  EXPECT_EQ(msos[32], uint8_t{'N'});
  EXPECT_EQ(msos[33], uint8_t{'U'});
  EXPECT_EQ(msos[34], uint8_t{'S'});
  EXPECT_EQ(msos[35], uint8_t{'B'});
}

} // namespace
} // namespace clak2::usb
