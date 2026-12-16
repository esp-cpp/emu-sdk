# Toolchain for building game cores for the ESP32-S3 (a plain CMake project,
# no ESP-IDF needed: cmake -DCMAKE_TOOLCHAIN_FILE=<sdk>/cmake/toolchain-esp32s3.cmake).
#
# The compiler: xtensa-esp32s3-elf-gcc on the PATH (ESP-IDF's export.sh puts it
# there), or EMU_SDK_TOOLCHAIN_DIR (its bin/ directory). Cores must be built
# with the toolchain major version the SDK pins (cmake/emu_core.cmake): the
# C library's types (FILE, struct stat, time_t) and libstdc++ come from it.
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR xtensa)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(_emu_sdk_prefix "xtensa-esp32s3-elf-")
if(DEFINED ENV{EMU_SDK_TOOLCHAIN_DIR})
  set(_emu_sdk_prefix "$ENV{EMU_SDK_TOOLCHAIN_DIR}/xtensa-esp32s3-elf-")
endif()
set(CMAKE_C_COMPILER "${_emu_sdk_prefix}gcc")
set(CMAKE_CXX_COMPILER "${_emu_sdk_prefix}g++")
set(CMAKE_ASM_COMPILER "${_emu_sdk_prefix}gcc")

# The chip, as ESP-IDF builds the firmware: calls through registers (a core's
# code and the firmware's are far apart), atomics as library calls (the S3's
# compare-and-swap does not work on PSRAM, where a core's data is), and
# picolibc (ESP-IDF 6's C library)
set(EMU_SDK_TARGET esp32s3)
set(EMU_SDK_TARGET_FLAGS "-mlongcalls -mdisable-hardware-atomics -specs=picolibc.specs")
set(CMAKE_C_FLAGS_INIT "${EMU_SDK_TARGET_FLAGS}")
set(CMAKE_CXX_FLAGS_INIT "${EMU_SDK_TARGET_FLAGS} -fno-rtti -fno-exceptions")
set(CMAKE_ASM_FLAGS_INIT "${EMU_SDK_TARGET_FLAGS}")
