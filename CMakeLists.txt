# emu-sdk as an ESP-IDF component: the firmware side (the loader, the
# services that are the same on every firmware, the atomics cores call; the
# board's services are the firmware's own, see cmake/emu_host.cmake). Cores are built
# by a plain CMake project instead: cmake/emu_core.cmake.
idf_component_register(
  SRCS "host/loader.cpp" "host/services.cpp" "host/core_settings.cpp" "host/core_types.cpp" "host/threads.cpp" "host/atomics.c"
  INCLUDE_DIRS "include"
  PRIV_REQUIRES esp_mm heap esp_timer esp_rom log freertos esp_system esp_hw_support pthread)
