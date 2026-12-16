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
}

ENTRY(emu_sdk_core_entry)

SECTIONS
{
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
