# Hardware Reference Datasheets

Third-party vendor datasheets and reference manuals are intentionally **not tracked in git** to keep the repository lightweight and respect vendor copyrights.

To follow along or run the offline hardware-doc search tooling locally, download the PDFs below from their official vendor sources and place them in this directory (`hardware/reference/`).

| Doc ID / Part | Title & Revision | Local Filename | SHA-256 | Official Source |
| :--- | :--- | :--- | :--- | :--- |
| `RM0455` | STM32H7A3/7B3 and STM32H7B0 Value line Reference Manual (RM0455 Rev 12) | `rm0455-stm32h7a37b3-and-stm32h7b0-value-line-advanced-armbased-32bit-mcus-stmicroelectronics.pdf` | `ef05ba72ee58f009e2ff5c79a876213c7de8f2ea81361cd470471f91439241c5` | [ST RM0455 PDF](https://www.st.com/resource/en/reference_manual/rm0455-stm32h7a37b3-and-stm32h7b0-value-line-advanced-armbased-32bit-mcus-stmicroelectronics.pdf) |
| `DS13196` | STM32H7B0xB Datasheet (DS13196 Rev 7) | `stm32h7b0vb.pdf` | `e7743cc5e4af9bbb7385815e0ba75974a1816c7900c9e8414d9c7b40bfd20b3f` | [ST DS13196 PDF](https://www.st.com/resource/en/datasheet/stm32h7b0vb.pdf) ([product page](https://www.st.com/en/microcontrollers-microprocessors/stm32h7b0vb.html)) |
| `PM0253` | STM32F7/H7 Cortex-M7 Programming Manual (PM0253 Rev 5) | `pm0253-stm32f7-series-and-stm32h7-series-cortexm7-processor-programming-manual-stmicroelectronics.pdf` | `6fd4bf47a4d6a01441fe6fa11ea3e86772f0e72e3ce9c1b21b0c715ec7f619b4` | [ST PM0253 PDF](https://www.st.com/resource/en/programming_manual/pm0253-stm32f7-series-and-stm32h7-series-cortexm7-processor-programming-manual-stmicroelectronics.pdf) |
| `PCM5122` | TI PCM512x 2-VRMS DirectPath Stereo DAC (SLAS763C Rev C) | `pcm5122.pdf` | `189307ed36285264d1f0d2bdc11a4f0aba704f9eaf9125f7e4bc3c053513d07c` | [TI PCM5122 PDF](https://www.ti.com/lit/ds/symlink/pcm5122.pdf) |
| `OPA1622` | TI OPA1622 SoundPlus Audio Op-Amp (SBOS727B Rev B) | `opa1622.pdf` | `097e1655692f114972033b9cd6cfcd924a4004a0ceaf878009e4dd1bbc5623ac` | [TI OPA1622 PDF](https://www.ti.com/lit/ds/symlink/opa1622.pdf) |
| `TPS65131` | TI TPS6513x Dual Positive/Negative DC-DC Converter (Rev E) | `tps65131.pdf` | `9b01060b311daafbcd5078c015c836bab5fb0745594a447dacb472e0708ce796` | [TI TPS65131 PDF](https://www.ti.com/lit/ds/symlink/tps65131.pdf) |
| `TPS7A8300` | TI TPS7A8300 2-A Low-Noise RF LDO Regulator (Rev F) | `tps7a8300.pdf` | `84131092a593a2ef17e4860fae821d229d225433d4f9311c4122b6ed7fd0db03` | [TI TPS7A8300 PDF](https://www.ti.com/lit/ds/symlink/tps7a8300.pdf) |
| `LM358` | onsemi LM358 Single-Supply Dual Op-Amp | `LM358-D.PDF` | `a04e7d41dff19b89737d8468ba910c39f309cc5899ede24db807841ba216f6b9` | [onsemi LM358 PDF](https://www.onsemi.com/pub/Collateral/LM358-D.PDF) |

## Indexing Locally

Once the PDFs are placed in `hardware/reference/`, build the local SQLite FTS5 index (gitignored under `firmware/.cache/hw_docs.sqlite`) and list indexed documents:

```bash
python3 firmware/scripts/index_hardware_docs.py --ref-dir hardware/reference --manifest hardware/reference/manifest.json
python3 firmware/scripts/query_hardware_docs.py list
```
