/* A core for the ESP32-P4: linked at the P4's core window, a fixed virtual
 * address above the 32 MB of PSRAM the heap maps. The loader maps heap
 * pages there while the core runs (host/loader.cpp), so the core's code and
 * data are wherever the heap has room, and its addresses never depend on the
 * firmware's link. The window's address and size are part of the SDK's ABI.
 *
 * In order: code, read-only data, initialised data (the image the core
 * file holds), then .bss (zeroed by the loader). No gp-relative addressing
 * (gp is the firmware's: link with --no-relax-gp, no __global_pointer$), no
 * thread-local storage (tp's block is laid out by the firmware's link). */
MEMORY
{
  core_window (rwx) : ORIGIN = 0x4A000000, LENGTH = 16M
  /* the fast sections' placeholders: the loader moves them (see below) */
  fast_code (rx) : ORIGIN = 0x4FF00000, LENGTH = 256K
  fast_data (rw) : ORIGIN = 0x4FF80000, LENGTH = 256K
}

ENTRY(emu_sdk_core_entry)

SECTIONS
{
  /* The fast sections (include/emu/fast.h): first, so their input sections
   * match here before the general rules below. Linked at placeholder
   * addresses (4 KB-aligned: the loader keeps their addresses' low 12 bits, which RISC-V's
 * lui / auipc pairs split off); the loader
   * puts them in internal RAM and adjusts the references to them (mkcore.py
   * keeps the link's relocations for that). The INCLUDEd files are
   * mkcore.py's: the input sections of FAST_CODE_SOURCES / FAST_DATA_SOURCES. */
  .emu_fast_text :
  {
    __emu_fast_text_start = ABSOLUTE(.);
    *(.emu_fast_text .emu_fast_text.*)
    INCLUDE emu_fast_code.ld
    . = ALIGN(16);
    __emu_fast_text_end = ABSOLUTE(.);
  } > fast_code

  .emu_fast_data :
  {
    __emu_fast_data_start = ABSOLUTE(.);
    *(.emu_fast_data .emu_fast_data.*)
    INCLUDE emu_fast_data.ld
    . = ALIGN(16);
    __emu_fast_data_end = ABSOLUTE(.);
  } > fast_data

  .emu_fast_bss (NOLOAD) : ALIGN(16)
  {
    __emu_fast_bss_start = ABSOLUTE(.);
    *(.bss.emu_fast .bss.emu_fast.*)
    INCLUDE emu_fast_bss.ld
    . = ALIGN(16);
    __emu_fast_bss_end = ABSOLUTE(.);
  } > fast_data
  .text :
  {
    __emu_base = ABSOLUTE(.);
    KEEP(*(.emu_core_entry))
    *(.text.unlikely .text.unlikely.*)
    *(.text.startup .text.startup.*)
    *(.text .text.* .gnu.linkonce.t.*)
  } > core_window

  .rodata ALIGN(16) :
  {
    *(.rodata .rodata.* .gnu.linkonce.r.*)
    *(.srodata .srodata.*)
    KEEP(*(.rodata.emu_import_names))
    . = ALIGN(4);
    __init_array_start = ABSOLUTE(.);
    KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*) SORT_BY_INIT_PRIORITY(.ctors.*)))
    KEEP(*(.init_array .ctors))
    __init_array_end = ABSOLUTE(.);
    /* (1.6) global destructors (the ESP toolchains build without
       __cxa_atexit): run backwards when the core is unloaded */
    . = ALIGN(4);
    __fini_array_start = ABSOLUTE(.);
    KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*) SORT_BY_INIT_PRIORITY(.dtors.*)))
    KEEP(*(.fini_array .dtors))
    __fini_array_end = ABSOLUTE(.);
  } > core_window

  .data ALIGN(16) :
  {
    KEEP(*(.data.emu_import_slots))
    *(.data .data.* .gnu.linkonce.d.*)
    *(.sdata .sdata.* .sdata2 .sdata2.*)
    . = ALIGN(16);
    __emu_image_end = ABSOLUTE(.);
  } > core_window

  .bss (NOLOAD) : ALIGN(16)
  {
    __emu_bss_start = ABSOLUTE(.);
    *(.sbss .sbss.* .bss .bss.* COMMON .scommon)
    . = ALIGN(16);
    __emu_bss_end = ABSOLUTE(.);
  } > core_window

  .tdata : { *(.tdata .tdata.*) }
  .tbss : { *(.tbss .tbss.*) }
  ASSERT(SIZEOF(.tdata) == 0 && SIZEOF(.tbss) == 0,
         "a core cannot have thread-local variables (the firmware lays out the thread-local block)")

  /DISCARD/ :
  {
    /* no exceptions in a core: unwind tables are dead weight */
    *(.eh_frame .eh_frame_hdr .gcc_except_table .gcc_except_table.*)
    *(.note.GNU-stack)
  }
}
