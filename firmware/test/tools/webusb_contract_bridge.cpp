#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "clak2/dsp/dsp_pipeline.hpp"
#include "clak2/pal/flash_nvm.hpp"
#include "clak2/pal/vendor_bulk.hpp"
#include "clak2/svc/preset_nvm_store.hpp"
#include "clak2/svc/webusb_protocol.hpp"

/// @file webusb_contract_bridge.cpp
/// @brief Host-only stdin/stdout bridge exercising the real C++23
/// WebUsbDspService, DspPipeline, dsp_codec, and PresetNvmStore so Node tests
/// can verify byte-for-byte JS <-> C++ wire interoperability.

namespace {

using namespace clak2;

class InMemoryFlashNvm {
public:
  InMemoryFlashNvm() noexcept {
    for (auto &sector : sectors_) {
      sector.fill(0xFFU);
    }
  }

  [[nodiscard]] bool
  ReadWord128Safe(uint8_t sector_idx, size_t byte_offset,
                  std::span<uint8_t, pal::kNvmWordBytes> out) const noexcept {
    if (!IsValid(sector_idx, byte_offset)) {
      return false;
    }
    const auto &sec = sectors_[sector_idx];
    std::copy_n(sec.begin() + static_cast<ptrdiff_t>(byte_offset),
                pal::kNvmWordBytes, out.begin());
    return true;
  }

  [[nodiscard]] bool
  ProgramWord128(uint8_t sector_idx, size_t byte_offset,
                 std::span<const uint8_t, pal::kNvmWordBytes> data) noexcept {
    if (!IsValid(sector_idx, byte_offset)) {
      return false;
    }
    auto &sec = sectors_[sector_idx];
    for (size_t i = 0U; i < pal::kNvmWordBytes; ++i) {
      sec[byte_offset + i] =
          static_cast<uint8_t>(sec[byte_offset + i] & data[i]);
    }
    return true;
  }

  [[nodiscard]] bool EraseSector(uint8_t sector_idx) noexcept {
    if (sector_idx >= pal::kNvmSectorCount) {
      return false;
    }
    sectors_[sector_idx].fill(0xFFU);
    return true;
  }

private:
  [[nodiscard]] static constexpr bool IsValid(uint8_t sector_idx,
                                              size_t byte_offset) noexcept {
    return sector_idx < pal::kNvmSectorCount &&
           (byte_offset % pal::kNvmWordBytes) == 0U &&
           byte_offset <= (pal::kNvmSectorBytes - pal::kNvmWordBytes);
  }

  std::array<std::array<uint8_t, pal::kNvmSectorBytes>, pal::kNvmSectorCount>
      sectors_{};
};

static_assert(pal::FlashNvmDriver<InMemoryFlashNvm>);

class LoopbackBulkTransport {
public:
  [[nodiscard]] bool IsMounted() const noexcept { return true; }

  size_t Read(std::span<uint8_t> dst) noexcept {
    const size_t n = std::min(dst.size(), rx_.size());
    std::copy_n(rx_.begin(), n, dst.begin());
    rx_.erase(rx_.begin(), rx_.begin() + static_cast<ptrdiff_t>(n));
    return n;
  }

  size_t Write(std::span<const uint8_t> src) noexcept {
    tx_.insert(tx_.end(), src.begin(), src.end());
    return src.size();
  }

  void Flush() noexcept {}

  void PushRx(std::span<const uint8_t> bytes) {
    rx_.insert(rx_.end(), bytes.begin(), bytes.end());
  }

  [[nodiscard]] bool HasRx() const noexcept { return !rx_.empty(); }

  std::vector<uint8_t> TakeTx() {
    std::vector<uint8_t> out{};
    out.swap(tx_);
    return out;
  }

private:
  std::vector<uint8_t> rx_{};
  std::vector<uint8_t> tx_{};
};

static_assert(pal::VendorBulkTransport<LoopbackBulkTransport>);

struct BridgeNvmCtx {
  svc::PresetNvmStore<InMemoryFlashNvm> *store{nullptr};
  uint32_t now_ms{10'000U};
};

svc::WebUsbStatus MapSaveResult(svc::NvmSaveResult result) noexcept {
  switch (result) {
  case svc::NvmSaveResult::kSaved:
    return svc::WebUsbStatus::kOk;
  case svc::NvmSaveResult::kNoChange:
    return svc::WebUsbStatus::kNoChange;
  case svc::NvmSaveResult::kRateLimited:
    return svc::WebUsbStatus::kRateLimited;
  case svc::NvmSaveResult::kFlashError:
    return svc::WebUsbStatus::kFlashError;
  }
  return svc::WebUsbStatus::kFlashError;
}

svc::NvmSaveOutcome HandleBridgeNvmSave(void *ctx,
                                        const dsp::DspConfig &cfg) noexcept {
  auto *bctx = static_cast<BridgeNvmCtx *>(ctx);
  const auto res = bctx->store->Save(cfg, bctx->now_ms);
  return svc::NvmSaveOutcome{
      .status = MapSaveResult(res),
      .writes = bctx->store->GetWriteCount(),
      .erases = bctx->store->GetEraseCount(),
  };
}

int HexNibble(char ch) noexcept {
  if (ch >= '0' && ch <= '9') {
    return ch - '0';
  }
  const char lo =
      static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  if (lo >= 'a' && lo <= 'f') {
    return 10 + (lo - 'a');
  }
  return -1;
}

bool DecodeHex(std::string_view hex, std::vector<uint8_t> &out) {
  out.clear();
  if ((hex.size() % 2U) != 0U) {
    return false;
  }
  out.reserve(hex.size() / 2U);
  for (size_t i = 0U; i < hex.size(); i += 2U) {
    const int hi = HexNibble(hex[i]);
    const int lo = HexNibble(hex[i + 1U]);
    if (hi < 0 || lo < 0) {
      return false;
    }
    out.push_back(static_cast<uint8_t>((hi << 4) | lo));
  }
  return true;
}

std::string EncodeHex(std::span<const uint8_t> bytes) {
  static constexpr std::array<char, 16> kHex = {
      '0', '1', '2', '3', '4', '5', '6', '7',
      '8', '9', 'a', 'b', 'c', 'd', 'e', 'f',
  };
  std::string out{};
  out.reserve(bytes.size() * 2U);
  for (const uint8_t b : bytes) {
    out.push_back(kHex[(b >> 4U) & 0x0FU]);
    out.push_back(kHex[b & 0x0FU]);
  }
  return out;
}

} // namespace

int main() {
  InMemoryFlashNvm flash{};
  svc::PresetNvmStore<InMemoryFlashNvm> store(flash);
  dsp::DspPipeline dsp{};
  dsp.SetSampleRate(kAudioSampleRate96k);
  dsp::DspConfig boot_cfg{};
  (void)store.Load(boot_cfg);

  LoopbackBulkTransport transport{};
  svc::WebUsbDspService svc{};
  BridgeNvmCtx nvm_ctx{.store = &store, .now_ms = 10'000U};
  const svc::NvmSaveCallback nvm_cb{.ctx = &nvm_ctx,
                                    .fn = &HandleBridgeNvmSave};

  std::string line{};
  std::vector<uint8_t> rx_bytes{};
  while (std::getline(std::cin, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (line == "QUIT") {
      return 0;
    }
    if (line.starts_with("TIME ")) {
      nvm_ctx.now_ms = static_cast<uint32_t>(std::stoul(line.substr(5U)));
      std::cout << "OK\n" << std::flush;
      continue;
    }
    if (line.starts_with("FRAME ")) {
      if (!DecodeHex(std::string_view{line}.substr(6U), rx_bytes)) {
        std::cout << "ERR bad_hex\n" << std::flush;
        continue;
      }
      transport.PushRx(rx_bytes);
      for (size_t iter = 0U; iter < 64U; ++iter) {
        const svc::WebUsbInfoSnapshot info{
            .flags = svc::kWebUsbFlagHasNvm,
            .sample_rate_hz = kAudioSampleRate96k,
            .streaming = true,
            .vol_reg = 48U,
            .power_state = 3U,
            .dma_cycles = 38065U,
            .isr_cycles = 41256U,
            .usb_cycles = 2625U,
            .stack_used_bytes = 824U,
            .underruns = 0U,
            .nvm_writes = store.GetWriteCount(),
            .nvm_erases = store.GetEraseCount(),
        };
        const bool had_rx = transport.HasRx();
        svc.Poll(transport, dsp, info, nvm_cb);
        if (!had_rx && !transport.HasRx()) {
          break;
        }
      }
      const auto tx = transport.TakeTx();
      if (tx.empty()) {
        std::cout << "EMPTY\n" << std::flush;
      } else {
        std::cout << "RSP " << EncodeHex(tx) << "\n" << std::flush;
      }
      continue;
    }
    std::cout << "ERR unknown_cmd\n" << std::flush;
  }
  return 0;
}
