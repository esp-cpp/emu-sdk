# Building game cores: include() this from a plain CMake project configured
# with the target's toolchain file (cmake/toolchain-<target>.cmake), then
#
#   emu_sdk_add_core(nes
#     VERSION "1.2.3"
#     SOURCES a.c b.cpp ...
#     INCLUDE_DIRS ...
#     DEFINITIONS ...
#     OPTIONS ...            # compile options for all sources
#     LIBRARIES ...          # the core's own static libraries
#     FAST_CODE_SOURCES ...  # sources (of SOURCES) whose code goes to internal RAM
#     FAST_DATA_SOURCES ...  # sources whose .data and .bss go to internal RAM
#     COMPAT)                # build port/ glue written for the firmwares (compat/)
#
# (Single functions and variables: include/emu/fast.h. Internal RAM is
# scarce: place what profiling shows is hot.)
#
# builds <name>.core (the file for the SD card) and, next to
# it, <name>.elf (symbols, for backtraces), <name>.map and <name>.imports.txt
# (what it imports from the firmware).
cmake_minimum_required(VERSION 3.20)

set(EMU_SDK_DIR "${CMAKE_CURRENT_LIST_DIR}/.." CACHE INTERNAL "")
find_package(Python3 REQUIRED COMPONENTS Interpreter)

# the SDK version the cores are built against (include/emu/sdk.hpp; a
# change reconfigures the core's project: the ABI symbols a core may import
# depend on it)
file(STRINGS "${EMU_SDK_DIR}/include/emu/sdk.hpp" _emu_sdk_v REGEX "#define EMU_SDK_VERSION_(MAJOR|MINOR) ")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${EMU_SDK_DIR}/include/emu/sdk.hpp")
string(REGEX REPLACE ".*MAJOR ([0-9]+).*MINOR ([0-9]+).*" "\\1.\\2" EMU_SDK_VERSION "${_emu_sdk_v}")

# the toolchain major version the SDK pins: a core's C library types and
# libstdc++ must be the firmware's
set(EMU_SDK_GCC_MAJOR 15)
if(NOT CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL ${EMU_SDK_GCC_MAJOR}
   OR CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL ${EMU_SDK_GCC_MAJOR}.999)
  message(FATAL_ERROR "emu-sdk ${EMU_SDK_VERSION} cores build with GCC ${EMU_SDK_GCC_MAJOR}.x "
                      "(the firmware's toolchain), not ${CMAKE_CXX_COMPILER_VERSION}")
endif()
if(NOT EMU_SDK_TARGET)
  message(FATAL_ERROR "configure with the SDK's toolchain file (cmake/toolchain-<target>.cmake)")
endif()

function(emu_sdk_add_core name)
  cmake_parse_arguments(A "COMPAT" "VERSION" "SOURCES;INCLUDE_DIRS;DEFINITIONS;OPTIONS;LIBRARIES;FAST_CODE_SOURCES;FAST_DATA_SOURCES" ${ARGN})
  set(objs ${name}_core_objs)
  set(compat_sources)
  set(compat_include)
  if(A_COMPAT)
    # (after the core's own include dirs: a core may replace one of them)
    file(GLOB compat_sources "${EMU_SDK_DIR}/compat/src/*.cpp" "${EMU_SDK_DIR}/compat/src/*.c")
    set(compat_include "${EMU_SDK_DIR}/compat/include")
  endif()
  add_library(${objs} OBJECT ${A_SOURCES} ${compat_sources} "${EMU_SDK_DIR}/core/crt.cpp")
  target_include_directories(${objs} PRIVATE "${EMU_SDK_DIR}/include" ${A_INCLUDE_DIRS} ${compat_include})
  # errno is the firmware's thread-local variable: a core reaches it through
  # __errno() (an import) instead
  target_compile_definitions(${objs} PRIVATE __PICOLIBC_ERRNO_FUNCTION=__errno EMU_SDK_CORE_BUILD=1 ${A_DEFINITIONS})
  if(A_COMPAT)
    # (port glue written for ESP-IDF firmwares picks its ESP code paths by it)
    target_compile_definitions(${objs} PRIVATE ESP_PLATFORM=1)
  endif()
  target_compile_options(${objs} PRIVATE
    -O2 -ggdb -ffunction-sections -fdata-sections -fno-common
    # (the target's own, from its toolchain file)
    ${EMU_SDK_TARGET_CORE_OPTIONS}
    $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++23>
    ${A_OPTIONS})

  set(out "${CMAKE_CURRENT_BINARY_DIR}/${name}.core")
  set(abi "${EMU_SDK_DIR}/abi/libc.abi" "${EMU_SDK_DIR}/abi/emu.abi")
  set(ld "${EMU_SDK_DIR}/core/${EMU_SDK_TARGET}.ld")
  add_custom_command(
    OUTPUT "${out}" "${CMAKE_CURRENT_BINARY_DIR}/${name}.elf"
    COMMAND "${Python3_EXECUTABLE}" "${EMU_SDK_DIR}/tools/mkcore.py"
            --name ${name} --target ${EMU_SDK_TARGET} --sdk-version ${EMU_SDK_VERSION}
            "--version=${A_VERSION}" --cxx "${CMAKE_CXX_COMPILER}"
            "--flags=${EMU_SDK_TARGET_FLAGS} -fno-rtti"
            --abi "${EMU_SDK_DIR}/abi/libc.abi" --abi "${EMU_SDK_DIR}/abi/emu.abi" --ld "${ld}"
            "$<$<BOOL:${A_LIBRARIES}>:--lib;$<JOIN:${A_LIBRARIES},;--lib;>>"
            "$<$<BOOL:${A_FAST_CODE_SOURCES}>:--fast-code;$<JOIN:${A_FAST_CODE_SOURCES},;--fast-code;>>"
            "$<$<BOOL:${A_FAST_DATA_SOURCES}>:--fast-data;$<JOIN:${A_FAST_DATA_SOURCES},;--fast-data;>>"
            --out "${out}" "$<TARGET_OBJECTS:${objs}>"
    DEPENDS ${objs} "$<TARGET_OBJECTS:${objs}>" "${EMU_SDK_DIR}/tools/mkcore.py" ${abi} "${ld}" ${A_LIBRARIES}
    COMMAND_EXPAND_LISTS
    VERBATIM
    COMMENT "Linking the ${name} core")
  add_custom_target(${name}_core ALL DEPENDS "${out}")
endfunction()
