# emu-sdk's self-test core (selftest.cpp):
#
#   cmake -S test/selftest -B build-selftest -G Ninja -DEMU_SDK_DIR=<emu-sdk> \
#         -DCMAKE_TOOLCHAIN_FILE=<emu-sdk>/cmake/toolchain-<chip>.cmake
#   cmake --build build-selftest        # -> build-selftest/selftest.core
cmake_minimum_required(VERSION 3.20)
project(selftest-core C CXX ASM)
if(NOT EMU_SDK_DIR)
  set(EMU_SDK_DIR "${CMAKE_CURRENT_LIST_DIR}/../..")
endif()
include("${EMU_SDK_DIR}/cmake/emu_core.cmake")
emu_sdk_add_core(selftest
  VERSION "1"
  SOURCES "${CMAKE_CURRENT_LIST_DIR}/selftest.cpp"
  # (every check calls the real function: no folding of C library calls,
  # no eliding an allocation and its free)
  OPTIONS -Wall -Wextra -fno-builtin -fno-malloc-dce)
