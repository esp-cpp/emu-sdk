# The firmware side. In the CMakeLists.txt of the ESP-IDF component that
# implements the services of include/emu/sdk.hpp (with this SDK as a
# component in the project):
#
#   include(<the SDK>/cmake/emu_host.cmake)
#   emu_sdk_host_exports(${COMPONENT_LIB})
#
# adds the export table (tools/gen_exports.py: every symbol of abi/*.abi, which
# the loader resolves a core's imports against) to that component, and makes
# the link keep it.
set(EMU_SDK_DIR "${CMAKE_CURRENT_LIST_DIR}/.." CACHE INTERNAL "")

function(emu_sdk_host_exports lib)
  idf_build_get_property(python PYTHON)
  idf_build_get_property(target IDF_TARGET)
  set(abi "${EMU_SDK_DIR}/abi/libc.abi" "${EMU_SDK_DIR}/abi/emu.abi")
  set(out "${CMAKE_CURRENT_BINARY_DIR}/emu_sdk_exports.S")
  execute_process(COMMAND ${python} "${EMU_SDK_DIR}/tools/gen_exports.py" --target ${target} "${out}" ${abi}
                  COMMAND_ERROR_IS_FATAL ANY)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${abi} "${EMU_SDK_DIR}/tools/gen_exports.py")
  target_sources(${lib} PRIVATE "${out}")
  # (only the loader references the table, and it is linked after this
  # component's archive)
  target_link_libraries(${lib} INTERFACE "-u emu_sdk_exports")
endfunction()

# A firmware that ships cores builds them with itself: after project() in the
# project's CMakeLists.txt,
#
#   include(<the SDK>/cmake/emu_host.cmake)
#   emu_sdk_build_core(nes SOURCE_DIR <the core's CMake project> OUTPUT nes_core_file)
#
# builds that project (cmake/emu_core.cmake, with the toolchain file of the
# build's IDF target) as an external project, in every build (its own build
# decides what changed), and sets nes_core_file to the core file it writes.
# The target <name>_sdk_core builds it. A project that makes several cores
# (one emulator for two consoles) names them: CORES gb gbc (OUTPUT gets each
# file).
function(emu_sdk_build_core name)
  cmake_parse_arguments(A "" "SOURCE_DIR;OUTPUT" "CMAKE_ARGS;CORES" ${ARGN})
  if(NOT A_CORES)
    set(A_CORES ${name})
  endif()
  idf_build_get_property(target IDF_TARGET)
  set(toolchain "${EMU_SDK_DIR}/cmake/toolchain-${target}.cmake")
  if(NOT EXISTS "${toolchain}")
    message(FATAL_ERROR "emu-sdk: cores cannot be built for ${target} yet (no cmake/toolchain-${target}.cmake)")
  endif()
  include(ExternalProject)
  set(bin "${CMAKE_BINARY_DIR}/emu_sdk_cores/${name}")
  set(outputs)
  foreach(core ${A_CORES})
    list(APPEND outputs "${bin}/${core}.core")
  endforeach()
  # (espp for cores that build it in: the firmware's own, from the component
  # manager)
  set(espp)
  if(EXISTS "${CMAKE_SOURCE_DIR}/managed_components/espp__task")
    set(espp "-DEMU_SDK_ESPP_DIR=${CMAKE_SOURCE_DIR}/managed_components")
  endif()
  # (a core whose project is elsewhere since the last build: CMake refuses a build
  # folder that was another one's)
  if(EXISTS "${bin}/CMakeCache.txt")
    file(STRINGS "${bin}/CMakeCache.txt" was REGEX "^CMAKE_HOME_DIRECTORY:INTERNAL=")
    string(REGEX REPLACE "^[^=]*=" "" was "${was}")
    get_filename_component(was "${was}" REALPATH)
    get_filename_component(is "${A_SOURCE_DIR}" REALPATH)
    if(NOT was STREQUAL is)
      file(REMOVE_RECURSE "${bin}")
    endif()
  endif()
  ExternalProject_Add(${name}_sdk_core
    SOURCE_DIR "${A_SOURCE_DIR}"
    BINARY_DIR "${bin}"
    CMAKE_ARGS "-DEMU_SDK_DIR=${EMU_SDK_DIR}" "-DCMAKE_TOOLCHAIN_FILE=${toolchain}"
               "-DEMU_SDK_SOURCE_ROOT=${CMAKE_SOURCE_DIR}" ${espp} ${A_CMAKE_ARGS}
    BUILD_ALWAYS ON
    INSTALL_COMMAND ""
    BUILD_BYPRODUCTS ${outputs})
  set(${A_OUTPUT} ${outputs} PARENT_SCOPE)
endfunction()

# A firmware that ships cores: after project() in the project's CMakeLists.txt,
#
#   emu_sdk_ship_cores(OUTPUT core_files CORES nes <its project> gb,gbc <its project> ...)
#
# (a comma list: the cores one project makes, built once)
# builds each (emu_sdk_build_core, with the cache settings the firmware gives
# a project in EMU_SDK_CORE_ARGS_<name>: e.g. where the game files a core is
# made from are), sets core_files to their files (for the
# firmware's own packaging: where they go on the card is its choice), and gives
# the firmware's link, per core (tools/core_symbols.py):
# - emu_sdk_core_size_<name>, the file's size (declare it as
#   extern "C" const char emu_sdk_core_size_<name>[] and take its address);
# - emu_sdk_core_crc_<name>, its image's CRC-32, so the firmware's ELF
#   changes whenever a core it ships does.
function(emu_sdk_ship_cores)
  cmake_parse_arguments(A "" "OUTPUT" "CORES" ${ARGN})
  set(files)
  set(targets)
  list(LENGTH A_CORES n)
  math(EXPR last "${n} - 1")
  foreach(i RANGE 0 ${last} 2)
    math(EXPR j "${i} + 1")
    list(GET A_CORES ${i} names)
    list(GET A_CORES ${j} dir)
    string(REPLACE "," ";" names "${names}")
    list(GET names 0 name)
    emu_sdk_build_core(${name} SOURCE_DIR "${dir}" OUTPUT made CORES ${names} CMAKE_ARGS ${EMU_SDK_CORE_ARGS_${name}})
    list(APPEND files ${made})
    list(APPEND targets ${name}_sdk_core)
  endforeach()
  idf_build_get_property(python PYTHON)
  idf_build_get_property(elf EXECUTABLE)
  set(ld "${CMAKE_BINARY_DIR}/emu_sdk_cores.ld")
  add_custom_command(OUTPUT "${ld}"
    COMMAND ${python} "${EMU_SDK_DIR}/tools/core_symbols.py" "${ld}" ${files}
    DEPENDS ${files} ${targets} "${EMU_SDK_DIR}/tools/core_symbols.py"
    VERBATIM)
  add_custom_target(emu_sdk_core_symbols DEPENDS "${ld}")
  add_dependencies(${elf} emu_sdk_core_symbols)
  target_link_options(${elf} PRIVATE "-Wl,-T,${ld}")
  set_property(TARGET ${elf} APPEND PROPERTY LINK_DEPENDS "${ld}")
  set(${A_OUTPUT} ${files} PARENT_SCOPE)
endfunction()
