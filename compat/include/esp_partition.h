// emu-sdk compat: ESP-IDF's esp_partition.h. A core has no flash partitions
// (its files are on the SD card); ports that include it without using it build.
#pragma once
#include <stddef.h>
#include <stdint.h>
