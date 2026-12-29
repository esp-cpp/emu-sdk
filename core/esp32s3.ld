/* A core for the ESP32-S3: linked at the S3's core window, MMU pages 320-383,
 * which nothing the firmware maps at boot reaches (flash code and read-only
 * data, then the PSRAM: 16 MB of it ends near page 312). The loader maps heap
 * pages there while the core runs (host/loader.cpp), and checks that the
 * pages are free. The window's address and size are part of the SDK's ABI.
 *
 * An S3 MMU entry serves the instruction bus and the data bus alike: entry n
 * is 0x42000000 + n * 64 KB for instructions and 0x3C000000 + n * 64 KB for
 * data. So the core's code is linked at the window's instruction-bus address
 * (0x43400000), and its data right after the code, at the data bus's view of
 * that spot (0x3D400000 + the code's size): the image (the core file) holds
 * the code, then the read-only and initialised data (their load addresses are
 * the instruction-bus view's: one contiguous image); .bss follows (zeroed by
 * the loader). A page may hold both: the instruction cache never runs the
 * data, and the data cache never writes the code.
 *
 * Literals stay in front of the code that loads them (l32r): each object
 * file's .literal.* sections precede its .text.* ones, in its own order. No
 * thread-local storage (the firmware lays out the thread-local block). */
MEMORY
{
  core_code (rx) : ORIGIN = 0x43400000, LENGTH = 4M
  core_data (rw) : ORIGIN = 0x3D400000, LENGTH = 4M
  /* the fast sections' placeholders: the loader moves them (see below) */
  fast_code (rx) : ORIGIN = 0x40380000, LENGTH = 256K
  fast_data (rw) : ORIGIN = 0x3FC90000, LENGTH = 256K
}

ENTRY(emu_sdk_core_entry)

SECTIONS
{
  /* The fast sections (include/emu/fast.h): first, so their input sections
   * match here before the general rules below. Linked at placeholder
   * addresses (the instruction bus's and the data bus's views of internal RAM: far from the
 * window, so no call between the two is a near one); the loader
   * puts them in internal RAM and adjusts the references to them (mkcore.py
   * keeps the link's relocations for that). The INCLUDEd files are
   * mkcore.py's: the input sections of FAST_CODE_SOURCES / FAST_DATA_SOURCES. */
  .emu_fast_text :
  {
    __emu_fast_text_start = ABSOLUTE(.);
    /* (each function's literals precede it: .emu_fast_text.N.literal, then .emu_fast_text.N) */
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
    KEEP(*(.emu_core_entry.literal .literal.emu_core_entry .emu_core_entry))
    *(.literal .text .literal.* .text.* .stub .gnu.linkonce.literal.* .gnu.linkonce.t.*)
    __emu_text_end = ABSOLUTE(.);
  } > core_code

  /* the data's offset in the image: right after the code */
  __emu_data_offset = ALIGN(__emu_text_end - ORIGIN(core_code), 16);

  .data ORIGIN(core_data) + __emu_data_offset : AT(ORIGIN(core_code) + __emu_data_offset)
  {
    __emu_data_start = ABSOLUTE(.);
    KEEP(*(.rodata.emu_import_names))
    *(.rodata .rodata.* .gnu.linkonce.r.*)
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
    . = ALIGN(4);
    KEEP(*(.data.emu_import_slots))
    *(.data .data.* .gnu.linkonce.d.*)
    *(.sdata .sdata.*)
    . = ALIGN(16);
    __emu_image_end = ABSOLUTE(.);
  } > core_data

  .bss (NOLOAD) : ALIGN(16)
  {
    __emu_bss_start = ABSOLUTE(.);
    *(.bss .bss.* .sbss .sbss.* COMMON)
    . = ALIGN(16);
    __emu_bss_end = ABSOLUTE(.);
  } > core_data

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
