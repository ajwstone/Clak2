---
trigger: glob
description: Layer 5 mock fidelity, power/clock-aware test doubles, and hardware fault injection rules.
globs: firmware/test/**/*.hpp, firmware/test/**/*.cpp, test/**/*.hpp, test/**/*.cpp
---

# Layer 5: Mock Fidelity & Simulation Boundary Rules [REQ-QA-02]

1. **No Tautological Mocks**: Test doubles (`MockSpiBus`, `MockDac`, `VirtualHardwareHarness`) must enforce physical hardware constraints rather than unconditionally returning success.
2. **Power-Rail-Aware Mocks**: `SPI2` (`PCM5122`) mocks must verify `RAIL_EN` has been asserted and settled before permitting register transactions.
3. **Clock-Aware Audio Mocks**: `SAI2_A` DMA mocks must verify `SAI` master clock config and `PCM5122` readiness before unmuting `DAC_XSMT`.
4. **Mandatory Fault Injection**: Test `SPI2` timeouts/NACKs, `DMA1` transfer/FIFO errors, `COMP1/2` rail drops (verifying atomic latch against superloop unmute races), `DTS` over-temp latches, and USB `ep_out_ff` underruns.
5. **GTest Macro Hygiene**: Assign expressions with template commas (e.g., `std::expected<void, Error>`) to a local variable before passing to `ASSERT_TRUE` / `EXPECT_EQ`.
