/* Linker script for CLAK2 (STM32H7B0VBT6, LQFP100, Cortex-M7) */
/* Memory map matches firmware/docs/architecture_map.md Section 2 exactly. */

ENTRY(Reset_Handler)

MEMORY
{
  ITCMRAM        (xrw) : ORIGIN = 0x00000000, LENGTH = 64K
  FLASH          (rx)  : ORIGIN = 0x08000000, LENGTH = 112K
  FLASH_NVM      (r)   : ORIGIN = 0x0801C000, LENGTH = 16K
  DTCM_GUARD     (r)   : ORIGIN = 0x20000000, LENGTH = 1K
  DTCM_STACK     (rw)  : ORIGIN = 0x20000400, LENGTH = 8K
  DTCM_STATIC    (rw)  : ORIGIN = 0x20002400, LENGTH = 105472
  DTCM_RO        (r)   : ORIGIN = 0x2001C000, LENGTH = 8K
  /* 0x2001E000..0x2001FDBF (7,616 B) unused: pads DTCM_RO to 8 KB MPU alignment */
  DTCM_NOINIT    (rw)  : ORIGIN = 0x2001FDC0, LENGTH = 64
  DTCM_EMERGENCY (rw)  : ORIGIN = 0x2001FE00, LENGTH = 512
  AXISRAM_RX     (rx)  : ORIGIN = 0x24000000, LENGTH = 64K
  AXISRAM        (rw)  : ORIGIN = 0x24010000, LENGTH = 960K
  AHBSRAM        (rw)  : ORIGIN = 0x30000000, LENGTH = 128K
}

_sstack = ORIGIN(DTCM_STACK);
_estack = ORIGIN(DTCM_STACK) + LENGTH(DTCM_STACK);
_snoinit = ORIGIN(DTCM_NOINIT);
_enoinit = ORIGIN(DTCM_NOINIT) + LENGTH(DTCM_NOINIT);
_semergency_stack = ORIGIN(DTCM_EMERGENCY);
_eemergency_stack = ORIGIN(DTCM_EMERGENCY) + LENGTH(DTCM_EMERGENCY);
_sflash_nvm = ORIGIN(FLASH_NVM);
_eflash_nvm = ORIGIN(FLASH_NVM) + LENGTH(FLASH_NVM);

SECTIONS
{
  /* Flash vector table (copied to ITCM 0x00000000 by clak2_boot_init) */
  .isr_vector :
  {
    . = ALIGN(4);
    _svector_flash = .;
    KEEP(*(.isr_vector))
    . = ALIGN(4);
    _evector_flash = .;
  } >FLASH

  /* Reserve first 1 KB of ITCM (0x00000000..0x000003FF) for relocated vector table */
  .itcm_vector (NOLOAD) :
  {
    . = ALIGN(1024);
    _svector_itcm = .;
    . = . + 1024;
    _evector_itcm = .;
  } >ITCMRAM

  /* Boot-time startup code executed directly from Flash before ITCM copy */
  .boot_text :
  {
    . = ALIGN(4);
    *(.boot_text)
    *(.boot_text*)
    *startup.cpp.obj(.text .text*)
    *startup.cpp.obj(.rodata .rodata*)
    KEEP(*(.init))
    KEEP(*(.fini))
    . = ALIGN(4);
  } >FLASH

  /* Cold non-ISR runtime code relocated from Flash into PRIV_RO AXISRAM_RX */
  _saxi_text_load = LOADADDR(.axi_text);
  .axi_text :
  {
    . = ALIGN(4);
    _saxi_text = .;
    *(.axi_text)
    *(.axi_text*)
    *libc.a:*libm_*.o(.text .text*)
    *libclang_rt.builtins.a:*floatdisf*.obj(.text .text*)
    *(.text.expf .text.tanf .text.__kernel_tanf .text.__rem_pio2f .text.mul64hi .text.__math_* .text.__ashldi3)
    *(.text.audiod_control_xfer_cb .text.audiod_open .text.audiod_fb_params_prepare .text.audiod_reset .text.audiod_init .text.audiod_deinit .text.audiod_verify_entity_exists .text.audiod_verify_ep_exists .text.dfifo_alloc .text.vendord_open .text.vendord_xfer_cb .text.vendord_reset .text.vendord_init .text.vendord_deinit .text.tu_edpt_stream_*)
    *(.text.tud_vendor_control_xfer_cb .text.tud_audio_set_itf_cb .text.tud_audio_set_req_entity_cb .text.tud_audio_get_req_entity_cb .text.tud_audio_get_req_ep_cb .text.tud_audio_buffer_and_schedule_control_xfer)
    *(.text.tud_control_xfer .text.tud_control_status .text.data_stage_xact .text.configuration_reset .text.usbd_edpt_iso_alloc .text.usbd_edpt_iso_activate .text.usbd_edpt_clear_stall .text.usbd_sof_enable .text.edpt_activate .text.reset_core)
    *(.text._GLOBAL__sub_I_*)
    . = ALIGN(4);
    _eaxi_text = .;
  } >AXISRAM_RX AT> FLASH

  /* Hot runtime & ISR code relocated into zero-wait 64 KB ITCM */
  _sitcm_text_load = LOADADDR(.itcm_text);
  .itcm_text :
  {
    . = ALIGN(4);
    _sitcm_text = .;
    *(.itcm_text)
    *(.itcm_text*)
    *(.text)
    *(.text*)
    *(.glue_7)
    *(.glue_7t)
    . = ALIGN(4);
    _eitcm_text = .;
    _etext = .;
  } >ITCMRAM AT> FLASH

  /* Read-only data relocated from Flash into 0-wait PRIV_RO DTCM_RO */
  _srodata_load = LOADADDR(.rodata);
  .rodata :
  {
    . = ALIGN(4);
    _srodata = .;
    *(.rodata)
    *(.rodata*)
    . = ALIGN(4);
    _erodata = .;
  } >DTCM_RO AT> FLASH

  .preinit_array :
  {
    . = ALIGN(4);
    PROVIDE_HIDDEN(_preinit_array_start = .);
    KEEP(*(.preinit_array*))
    PROVIDE_HIDDEN(_preinit_array_end = .);
    . = ALIGN(4);
  } >FLASH

  .init_array :
  {
    . = ALIGN(4);
    PROVIDE_HIDDEN(_init_array_start = .);
    KEEP(*(SORT(.init_array.*)))
    KEEP(*(.init_array*))
    PROVIDE_HIDDEN(_init_array_end = .);
    . = ALIGN(4);
  } >FLASH

  .fini_array :
  {
    . = ALIGN(4);
    PROVIDE_HIDDEN(__fini_array_start = .);
    KEEP(*(SORT(.fini_array.*)))
    KEEP(*(.fini_array*))
    PROVIDE_HIDDEN(__fini_array_end = .);
    . = ALIGN(4);
  } >FLASH

  /* Initialized data in DTCM_STATIC (CPU-private, zero-wait, no DMA) */
  _sdata_load = LOADADDR(.data);
  .data :
  {
    . = ALIGN(4);
    _sdata = .;
    *(.data)
    *(.data*)
    . = ALIGN(4);
    _edata = .;
  } >DTCM_STATIC AT> FLASH

  /* Zero-initialized data in DTCM_STATIC */
  .bss (NOLOAD) :
  {
    . = ALIGN(4);
    _sbss = .;
    __bss_start__ = _sbss;
    *(.bss)
    *(.bss*)
    *(COMMON)
    . = ALIGN(4);
    _ebss = .;
    __bss_end__ = _ebss;
  } >DTCM_STATIC

  /* Warm-reset fault diagnostics (preserved across reset) */
  .noinit (NOLOAD) :
  {
    . = ALIGN(4);
    KEEP(*(.noinit))
    KEEP(*(.noinit*))
    . = ALIGN(4);
  } >DTCM_NOINIT

  /* Dedicated emergency fault stack */
  .emergency_stack (NOLOAD) :
  {
    . = ALIGN(8);
    KEEP(*(.emergency_stack))
    . = ALIGN(8);
  } >DTCM_EMERGENCY

  /* DMA1-accessible Non-Cacheable AHB SRAM1+2 (0x30000000, MPU Region 4) */
  .dma_buffers (NOLOAD) :
  {
    . = ALIGN(32);
    _sdma_buffers = .;
    *(.dma_buffers)
    *(.dma_buffers*)
    . = ALIGN(32);
    _edma_buffers = .;
  } >AHBSRAM

  /* D-Cached CPU-only AXI SRAM expansion area (0x24010000, MPU Region 3) */
  .axi_sram (NOLOAD) :
  {
    . = ALIGN(32);
    _saxi_sram = .;
    *(.axi_sram)
    *(.axi_sram*)
    . = ALIGN(32);
    _eaxi_sram = .;
  } >AXISRAM

  /DISCARD/ :
  {
    *(.ARM.exidx*)
    *(.ARM.extab*)
    *(.eh_frame*)
    *(.comment)
  }

  /* DWARF debug sections (non-allocatable, required with --orphan-handling=error in Debug builds) */
  .debug_abbrev      0 : { *(.debug_abbrev) }
  .debug_addr        0 : { *(.debug_addr) }
  .debug_aranges     0 : { *(.debug_aranges) }
  .debug_frame       0 : { *(.debug_frame) }
  .debug_info        0 : { *(.debug_info .gnu.linkonce.wi.*) }
  .debug_line        0 : { *(.debug_line .debug_line.* .debug_line_end) }
  .debug_line_str    0 : { *(.debug_line_str) }
  .debug_loc         0 : { *(.debug_loc) }
  .debug_loclists    0 : { *(.debug_loclists) }
  .debug_macinfo     0 : { *(.debug_macinfo) }
  .debug_macro       0 : { *(.debug_macro) }
  .debug_pubnames    0 : { *(.debug_pubnames) }
  .debug_pubtypes    0 : { *(.debug_pubtypes) }
  .debug_ranges      0 : { *(.debug_ranges) }
  .debug_rnglists    0 : { *(.debug_rnglists) }
  .debug_str         0 : { *(.debug_str) }
  .debug_str_offsets 0 : { *(.debug_str_offsets) }
  .debug_types       0 : { *(.debug_types) }

  .stack_sizes 0 : { *(.stack_sizes) }
  .ARM.attributes 0 : { *(.ARM.attributes) }
  .symtab 0 : { *(.symtab) }
  .shstrtab 0 : { *(.shstrtab) }
  .strtab 0 : { *(.strtab) }
}

ASSERT(_sstack == 0x20000400, "_sstack must immediately follow 1 KB MPU stack guard");
ASSERT(_estack == 0x20002400, "_estack must be at top of 8 KB DTCM stack");
ASSERT(_snoinit == 0x2001FDC0, ".noinit must be pinned at 0x2001FDC0");
ASSERT(_eemergency_stack == 0x20020000, "DTCM_EMERGENCY must end at top of DTCM");
ASSERT((_sdma_buffers % 32) == 0, ".dma_buffers must be 32-byte cache-line aligned");
ASSERT((_evector_flash - _svector_flash) <= 1024, "Vector table must fit within 1 KB ITCM reservation");
ASSERT(((_eitcm_text - _sitcm_text) + 1024) <= 65536, "Relocated ITCM vector table + runtime code must fit in 64 KB ITCMRAM");
ASSERT(_saxi_text == 0x24000000, ".axi_text must start at AXISRAM_RX 0x24000000");
ASSERT((_eaxi_text - _saxi_text) <= 65536, ".axi_text must fit in 64 KB AXISRAM_RX");
ASSERT(_srodata == 0x2001C000, ".rodata must start at DTCM_RO 0x2001C000");
ASSERT((_erodata - _srodata) <= 8192, ".rodata must fit in 8 KB DTCM_RO");
