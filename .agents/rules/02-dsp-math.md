---
trigger: glob
description: Minimal v1 DSP pipeline, IEEE-754 single-precision safety, fast_math, and quantization rules for CLAK2.
globs: firmware/inc/clak2/dsp/**, firmware/src/dsp/**, firmware/test/dsp/**, inc/clak2/dsp/**, src/dsp/**, test/dsp/**
---

# CLAK2 DSP Pipeline & Numerical Rules [REQ-DSP-01..04]

1. **Minimal v1 Pipeline**: No 11-band SVF PEQ and no 8192-tap FFT convolution in v1. Process flow: non-finite sanitization -> 1st-order DC-blocking HPF -> 4-frame linear taper underrun concealment -> 24-bit-in-32-bit Q31 saturation (24-bit TPDF dither removed per `[REQ-DSP-03]`).
2. **Single-Precision & Safe Math Flags**: Compile with `-fno-math-errno -fno-trapping-math -ffp-contract=fast` (never `-ffast-math`, `-ffinite-math-only`, or `[[gnu::optimize("Ofast")]]`). Always suffix float literals with `f` and never use `double` in firmware.
3. **Bitwise IEEE-754 Guards**: Use `clak2::dsp::fast_math` (`is_finite`, `is_nan`, `sanitize_non_finite`) in hot DSP loops.
4. **Output Quantization & Saturation**: Flush non-finite values to `0` and hard-clamp stereo floats to `[-2147483648.0f, +2147483520.0f]` before converting to `int32_t` for `SAI2_Block_A` TX.
5. **Alignment Safety**: Never attach `[[assume(ptr % 32 == 0)]]` to arbitrarily sliced spans or ring-buffer views; use explicit `std::memcpy` / byte assembly for unaligned PCM unpacking.
