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
#     FAST_CODE_FUNCTIONS ...  # functions, by their names, whose code goes there (static ones, too; C++: mangled)
#     FAST_DATA_SOURCES ...  # sources whose .data and .bss go to internal RAM
#     REDEFINE_SYMS file     # rename symbols in the objects of SOURCES (objcopy
#                            # --redefine-syms; not in the SDK's own objects):
#                            # e.g. a port's malloc / new to its own allocator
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

# espp (https://github.com/esp-cpp/espp) components a core builds in
# (emu_sdk_add_core's ESPP): from EMU_SDK_ESPP_DIR, espp's components/ folder
# or an ESP-IDF project's managed_components/ (espp__<name>; a firmware's
# build passes its own). With what each needs. They build as for a firmware
# (ESP_PLATFORM), on compat/'s ESP-IDF headers: their threads are the
# firmware's POSIX threads (sdk.hpp: task::ThreadConfig).
set(EMU_SDK_ESPP_DIR "" CACHE PATH "espp's components/, or a project's managed_components/")
set(_emu_espp_needs_task base_component)
set(_emu_espp_needs_base_component logger)
set(_emu_espp_needs_logger format)
set(_emu_espp_needs_timer task)
# (not HighResolutionTimer: esp_timer's callback timers are not the SDK's)
set(_emu_espp_sources_timer src/timer.cpp)

function(_emu_sdk_espp out_sources out_include)
  set(todo ${ARGN})
  set(all)
  while(todo)
    list(POP_FRONT todo c)
    if(NOT c IN_LIST all)
      list(APPEND all ${c})
      list(APPEND todo ${_emu_espp_needs_${c}})
    endif()
  endwhile()
  set(sources)
  set(include)
  foreach(c ${all})
    if(EXISTS "${EMU_SDK_ESPP_DIR}/espp__${c}")
      set(dir "${EMU_SDK_ESPP_DIR}/espp__${c}")
    elseif(EXISTS "${EMU_SDK_ESPP_DIR}/${c}")
      set(dir "${EMU_SDK_ESPP_DIR}/${c}")
    else()
      message(FATAL_ERROR "emu-sdk: espp's ${c} is not in EMU_SDK_ESPP_DIR (${EMU_SDK_ESPP_DIR}): "
                          "set it to espp's components/ folder or a project's managed_components/")
    endif()
    list(APPEND include "${dir}/include")
    if(c STREQUAL "format")
      list(APPEND include "${dir}/detail/fmt/include")
    endif()
    if(DEFINED _emu_espp_sources_${c})
      foreach(f ${_emu_espp_sources_${c}})
        list(APPEND sources "${dir}/${f}")
      endforeach()
    else()
      file(GLOB found "${dir}/src/*.cpp" "${dir}/src/*.c")
      list(APPEND sources ${found})
    endif()
  endforeach()
  set(${out_sources} ${sources} PARENT_SCOPE)
  set(${out_include} ${include} PARENT_SCOPE)
endfunction()

# The names of the sources that end up in a core (__FILE__: an assert's, a
# log's) without the folders of the machine that builds it, so that the same
# sources give the same core file in every checkout (a save state that holds a
# core's memory as it is loads only in the very core that wrote it:
# sdk.hpp's host::core_id()). They start from EMU_SDK_SOURCE_ROOT: a firmware's build
# passes its project folder; else it is the folder above the core's project.
# (Only what the program sees: the .elf's debug information keeps the full
# names, for backtraces.)
set(EMU_SDK_SOURCE_ROOT "" CACHE PATH "the folder from which a core's sources are named in it")

function(_emu_sdk_source_names out_options out_folders)
  set(root "${EMU_SDK_SOURCE_ROOT}")
  if(NOT root)
    get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
  endif()
  # the toolchain's own headers, by both names GCC has for them: from its bin/
  # folder on, and without it
  get_filename_component(bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
  get_filename_component(toolchain "${bin}/.." ABSOLUTE)
  # (folder, its name in the core: GCC takes the last that fits, so a folder
  # inside another one comes after it)
  set(maps "${root}" "" "${EMU_SDK_DIR}" emu-sdk/ "${EMU_SDK_ESPP_DIR}" espp/ "${CMAKE_BINARY_DIR}" build/
      "${toolchain}" toolchain/ "${bin}/.." toolchain/)
  set(options)
  set(folders)
  while(maps)
    list(POP_FRONT maps folder name)
    if(folder)
      get_filename_component(whole "${folder}" ABSOLUTE)
      get_filename_component(real "${folder}" REALPATH) # (a folder reached through a link)
      set(all "${whole}" "${real}" "${folder}")
      list(REMOVE_DUPLICATES all)
      foreach(f ${all})
        list(APPEND options "-fmacro-prefix-map=${f}/=${name}")
      endforeach()
      list(APPEND folders ${all})
    endif()
  endwhile()
  list(REMOVE_DUPLICATES folders)
  set(${out_options} ${options} PARENT_SCOPE)
  set(${out_folders} ${folders} PARENT_SCOPE)
endfunction()

function(emu_sdk_add_core name)
  cmake_parse_arguments(A "COMPAT" "VERSION;REDEFINE_SYMS" "SOURCES;INCLUDE_DIRS;DEFINITIONS;OPTIONS;LIBRARIES;FAST_CODE_SOURCES;FAST_CODE_FUNCTIONS;FAST_DATA_SOURCES;ESPP" ${ARGN})
  set(objs ${name}_core_objs)
  set(compat_sources)
  set(compat_include)
  set(espp_sources)
  set(espp_include)
  if(A_COMPAT OR A_ESPP)
    # compat/: ESP-IDF's headers, on the SDK (after the core's own include
    # dirs: a core may replace one of them)
    file(GLOB compat_sources "${EMU_SDK_DIR}/compat/src/*.cpp" "${EMU_SDK_DIR}/compat/src/*.c")
    set(compat_include "${EMU_SDK_DIR}/compat/include")
  endif()
  if(A_ESPP)
    _emu_sdk_espp(espp_sources espp_include ${A_ESPP})
  elseif(A_COMPAT)
    # (espp's Task and fmt::print, the little of them ports use, when the core
    # does not build espp's own)
    file(GLOB lite "${EMU_SDK_DIR}/compat/espp-lite/src/*.cpp")
    list(APPEND compat_sources ${lite})
    list(APPEND compat_include "${EMU_SDK_DIR}/compat/espp-lite/include")
  endif()
  # the core's own objects and the SDK's (compat, crt), built alike: only the
  # core's are renamed (REDEFINE_SYMS)
  set(sdk_objs ${name}_core_sdk_objs)
  add_library(${objs} OBJECT ${A_SOURCES})
  set(runtime_sources "${EMU_SDK_DIR}/core/crt.cpp")
  if(EMU_SDK_TARGET STREQUAL "esp32s3")
    list(APPEND runtime_sources "${EMU_SDK_DIR}/core/longjmp_esp32s3.c")
  endif()
  add_library(${sdk_objs} OBJECT ${compat_sources} ${espp_sources} ${runtime_sources})
  set(redefine)
  if(A_REDEFINE_SYMS)
    get_filename_component(redefine "${A_REDEFINE_SYMS}" ABSOLUTE)
  endif()
  _emu_sdk_source_names(name_options build_folders)
  foreach(t ${objs} ${sdk_objs})
    target_include_directories(${t} PRIVATE "${EMU_SDK_DIR}/include" ${A_INCLUDE_DIRS} ${espp_include} ${compat_include})
    # errno is the firmware's thread-local variable: a core reaches it through
    # __errno() (an import) instead
    target_compile_definitions(${t} PRIVATE __PICOLIBC_ERRNO_FUNCTION=__errno EMU_SDK_CORE_BUILD=1 ${A_DEFINITIONS})
    if(A_COMPAT OR A_ESPP)
      # (port glue written for ESP-IDF firmwares, and espp, pick their ESP code
      # paths by it)
      target_compile_definitions(${t} PRIVATE ESP_PLATFORM=1)
    endif()
    if(A_ESPP)
      # fmt's errors without a std::system_error (compat/espp/fmt_config.h; a
      # header: CMake drops function-like definitions)
      target_compile_options(${t} PRIVATE "SHELL:-include \"${EMU_SDK_DIR}/compat/espp/fmt_config.h\"")
    endif()
    target_compile_options(${t} PRIVATE
      -O2 -ggdb -ffunction-sections -fdata-sections -fno-common
      ${name_options}
      # (the target's own, from its toolchain file)
      ${EMU_SDK_TARGET_CORE_OPTIONS}
      $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++23>
      ${A_OPTIONS})
  endforeach()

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
            "$<$<BOOL:${A_FAST_CODE_FUNCTIONS}>:--fast-function;$<JOIN:${A_FAST_CODE_FUNCTIONS},;--fast-function;>>"
            "$<$<BOOL:${A_FAST_DATA_SOURCES}>:--fast-data;$<JOIN:${A_FAST_DATA_SOURCES},;--fast-data;>>"
            "$<$<BOOL:${redefine}>:--redefine-syms=${redefine}>"
            "--build-folder;$<JOIN:${build_folders},;--build-folder;>"
            "--sdk-object;$<JOIN:$<TARGET_OBJECTS:${sdk_objs}>,;--sdk-object;>"
            --out "${out}" "$<TARGET_OBJECTS:${objs}>"
    DEPENDS ${objs} "$<TARGET_OBJECTS:${objs}>" ${sdk_objs} "$<TARGET_OBJECTS:${sdk_objs}>"
            "${EMU_SDK_DIR}/tools/mkcore.py" ${abi} "${ld}" ${A_LIBRARIES} ${redefine}
    COMMAND_EXPAND_LISTS
    VERBATIM
    COMMENT "Linking the ${name} core")
  add_custom_target(${name}_core ALL DEPENDS "${out}")
endfunction()
