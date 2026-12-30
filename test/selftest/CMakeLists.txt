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
# With -DEMU_SDK_ESPP_DIR=<espp's components/, or a project's
# managed_components/>: espp's Task, Timer and Logger built in, and checked
set(espp)
set(defs)
if(EMU_SDK_ESPP_DIR)
  set(espp ESPP task timer logger)
  set(defs SELFTEST_ESPP=1)
endif()
emu_sdk_add_core(selftest
  VERSION "1"
  SOURCES "${CMAKE_CURRENT_LIST_DIR}/selftest.cpp"
  DEFINITIONS ${defs}
  ${espp}
  FAST_CODE_FUNCTIONS emu_selftest_fast_by_name
  # (a call it makes renamed in its own objects: emu_selftest_before_rename)
  REDEFINE_SYMS "${CMAKE_CURRENT_LIST_DIR}/redefine.syms"
  # (every check calls the real function: no folding of C library calls,
  # no eliding an allocation and its free)
  OPTIONS -Wall -Wextra -fno-builtin -fno-malloc-dce)
