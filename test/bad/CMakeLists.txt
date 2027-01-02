# Cores that must not build (tools/run_tests.py checks mkcore's message):
# BAD_CASE=firmware_only: calls a firmware function the ABI does not list
# BAD_CASE=tls: has a thread-local variable
# and one that builds, with a warning:
# BAD_CASE=names_folder: has a folder of this machine in it
cmake_minimum_required(VERSION 3.20)
project(bad-core C CXX ASM)
if(NOT EMU_SDK_DIR)
  set(EMU_SDK_DIR "${CMAKE_CURRENT_LIST_DIR}/../..")
endif()
include("${EMU_SDK_DIR}/cmake/emu_core.cmake")
emu_sdk_add_core(bad VERSION "0" SOURCES "${CMAKE_CURRENT_LIST_DIR}/${BAD_CASE}.cpp"
  DEFINITIONS "EMU_BAD_FOLDER=\"${CMAKE_CURRENT_LIST_DIR}/\"")
