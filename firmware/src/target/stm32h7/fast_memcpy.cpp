#include <cstddef>
#include <cstdint>

namespace {

// Unaligned 32-bit wrapper (alignof == 1) forces Cortex-M7 single-word ldr/str
// and forbids ldmia/stmia/ldrd/strd, which fault on 2 mod 4 packed 24-bit PCM
// FIFO offsets (582 % 4 == 2).
struct [[gnu::packed]] UnalignedU32 {
  uint32_t value;
};

static_assert(sizeof(UnalignedU32) == 4U && alignof(UnalignedU32) == 1U);

} // namespace

// Fast ITCM-resident override replacing Picolibc's byte-by-byte _size memcpy.
// Used directly by TinyUSB's ff_pull_n/ff_push_n on audio FIFO transfers.
extern "C" {

static inline void CopyBytesFast(void *__restrict dst,
                                 const void *__restrict src,
                                 size_t n) noexcept {
  auto *d = static_cast<uint8_t *>(dst);
  const auto *s = static_cast<const uint8_t *>(src);

  while (n >= 16U) {
    const uint32_t w0 = reinterpret_cast<const UnalignedU32 *>(s)->value;
    const uint32_t w1 = reinterpret_cast<const UnalignedU32 *>(s + 4U)->value;
    const uint32_t w2 = reinterpret_cast<const UnalignedU32 *>(s + 8U)->value;
    const uint32_t w3 = reinterpret_cast<const UnalignedU32 *>(s + 12U)->value;
    reinterpret_cast<UnalignedU32 *>(d)->value = w0;
    reinterpret_cast<UnalignedU32 *>(d + 4U)->value = w1;
    reinterpret_cast<UnalignedU32 *>(d + 8U)->value = w2;
    reinterpret_cast<UnalignedU32 *>(d + 12U)->value = w3;
    s += 16U;
    d += 16U;
    n -= 16U;
  }
  while (n >= 4U) {
    reinterpret_cast<UnalignedU32 *>(d)->value =
        reinterpret_cast<const UnalignedU32 *>(s)->value;
    s += 4U;
    d += 4U;
    n -= 4U;
  }
  while (n > 0U) {
    *d++ = *s++;
    --n;
  }
}

// clang-tidy's misc-include-cleaner misattributes parameter/local names inside
// a user-defined `memcpy` override that conflicts with the builtin signature.
// NOLINTBEGIN(misc-include-cleaner,bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)
void *memcpy(void *__restrict dst, const void *__restrict src,
             size_t n) noexcept {
  CopyBytesFast(dst, src, n);
  return dst;
}

void __aeabi_memcpy(void *dst, const void *src, size_t n) noexcept {
  CopyBytesFast(dst, src, n);
}

[[gnu::alias("__aeabi_memcpy")]] void
__aeabi_memcpy4(void *dst, const void *src, size_t n) noexcept;
[[gnu::alias("__aeabi_memcpy")]] void
__aeabi_memcpy8(void *dst, const void *src, size_t n) noexcept;
// NOLINTEND(misc-include-cleaner,bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)

} // extern "C"
