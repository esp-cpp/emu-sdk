/* The ESP32-S3's longjmp for game cores, in the place of the C library's (tools/mkcore.py links with --wrap=longjmp).
 *
 * That one reads which register window is the current one and then says that no other is in use. If another task runs in
 * between, the window may be another one afterwards, and the registers of a function that is over are written to wherever its
 * stack pointer happened to be: a double exception, minutes later. (The Phantom Menace leaves some hundred interrupts a
 * second by a longjmp, PICO-8's Lua its errors.) Here no interrupt comes between the two. A firmware's own has the same change:
 * this is ESP-IDF's (components/esp_rom/patches/esp_rom_longjmp.S). */
/*
    Copyright (c) 2001-2006 by Tensilica Inc.

    Permission is hereby granted, free of charge, to any person obtaining
    a copy of this software and associated documentation files (the
    "Software"), to deal in the Software without restriction, including
    without limitation the rights to use, copy, modify, merge, publish,
    distribute, sublicense, and/or sell copies of the Software, and to
    permit persons to whom the Software is furnished to do so, subject to
    the following conditions:

    The above copyright notice and this permission notice shall be included
    in all copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
    EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
    MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
    IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
    CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
    TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
    SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
*/
#ifdef __XTENSA__
/* (in C, as not every core's project has the assembler's language) void longjmp(jmp_buf env, int val): */
__asm__(
    ".section .text.longjmp, \"ax\"\n"
    ".global __wrap_longjmp\n"
    ".type __wrap_longjmp, @function\n"
    ".align 4\n"
    "__wrap_longjmp:\n"
    "    entry sp, 16\n"
    "    rsr a7, PS\n"
    "    movi a5, 0x10\n"
    "    or a5, a7, a5\n" /* PS.EXCM: no interrupt from here ... */
    "    wsr a5, PS\n"
    "    rsr a5, WINDOWBASE\n"
    "    movi a4, 1\n"
    "    ssl a5\n"
    "    sll a4, a4\n"
    "    wsr a4, WINDOWSTART\n"
    "    rsync\n"
    "    wsr a7, PS\n" /* ... to here */
    "    l32i a0, a2, 64\n"
    "    addi a7, a1, -16\n"
    "    l32i a4, a2, 0\n"
    "    l32i a5, a2, 4\n"
    "    s32i a4, a7, 0\n"
    "    s32i a5, a7, 4\n"
    "    l32i a4, a2, 8\n"
    "    l32i a5, a2, 12\n"
    "    s32i a4, a7, 8\n"
    "    s32i a5, a7, 12\n"
    "    extui a7, a0, 30, 2\n"
    "    blti a7, 2, .Lendlj\n"
    "    l32i a8, a2, 52\n"
    "    slli a4, a7, 4\n"
    "    sub a6, a8, a4\n"
    "    addi a5, a2, 16\n"
    "    addi a8, a8, -16\n"
    ".Lljloop:\n"
    "    l32i a7, a5, 0\n"
    "    l32i a4, a5, 4\n"
    "    s32i a7, a6, 0\n"
    "    s32i a4, a6, 4\n"
    "    l32i a7, a5, 8\n"
    "    l32i a4, a5, 12\n"
    "    s32i a7, a6, 8\n"
    "    s32i a4, a6, 12\n"
    "    addi a5, a5, 16\n"
    "    addi a6, a6, 16\n"
    "    blt a6, a8, .Lljloop\n"
    ".Lendlj:\n"
    "    l32i a7, a2, 4\n"
    "    addi a7, a7, -16\n"
    "    l32i a4, a2, 48\n"
    "    l32i a5, a2, 52\n"
    "    s32i a4, a7, 0\n"
    "    s32i a5, a7, 4\n"
    "    l32i a4, a2, 56\n"
    "    l32i a5, a2, 60\n"
    "    s32i a4, a7, 8\n"
    "    s32i a5, a7, 12\n"
    "    movi a2, 1\n"
    "    movnez a2, a3, a3\n"
    "    retw\n"
    ".size __wrap_longjmp, . - __wrap_longjmp\n"
);
#endif
