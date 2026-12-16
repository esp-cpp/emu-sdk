# Toolchain for building game cores for the ESP32-P4 (a plain CMake project,
# no ESP-IDF needed: cmake -DCMAKE_TOOLCHAIN_FILE=<sdk>/cmake/toolchain-esp32p4.cmake).
#
# The compiler: riscv32-esp-elf-gcc on the PATH (ESP-IDF's export.sh puts it
# there), or EMU_SDK_TOOLCHAIN_DIR (its bin/ directory). Cores must be built
# with the toolchain major version the SDK pins (cmake/emu_core.cmake): the
# C library's types (FILE, struct stat, time_t) and libstdc++ come from it.
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR riscv32)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(_emu_sdk_prefix "riscv32-esp-elf-")
if(DEFINED ENV{EMU_SDK_TOOLCHAIN_DIR})
  set(_emu_sdk_prefix "$ENV{EMU_SDK_TOOLCHAIN_DIR}/riscv32-esp-elf-")
endif()
set(CMAKE_C_COMPILER "${_emu_sdk_prefix}gcc")
set(CMAKE_CXX_COMPILER "${_emu_sdk_prefix}g++")
set(CMAKE_ASM_COMPILER "${_emu_sdk_prefix}gcc")

# The chip (the firmware's: ESP-IDF's toolchain-esp32p4.cmake), and picolibc
# (ESP-IDF 6's C library) with the multilib the firmware links
set(EMU_SDK_TARGET esp32p4)
set(EMU_SDK_TARGET_FLAGS
    "-march=rv32imafc_zicsr_zifencei_zaamo_zalrsc_xesploop_xespv2p1 -mabi=ilp32f -mtune=esp-base -specs=picolibc.specs")
# and for a core's code: no gp-relative small data (gp is the firmware's)
set(EMU_SDK_TARGET_CORE_OPTIONS -msmall-data-limit=0)
set(CMAKE_C_FLAGS_INIT "${EMU_SDK_TARGET_FLAGS}")
set(CMAKE_CXX_FLAGS_INIT "${EMU_SDK_TARGET_FLAGS} -fno-rtti -fno-exceptions")
set(CMAKE_ASM_FLAGS_INIT "${EMU_SDK_TARGET_FLAGS}")
