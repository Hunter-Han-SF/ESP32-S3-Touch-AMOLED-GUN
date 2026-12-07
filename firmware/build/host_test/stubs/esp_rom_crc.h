/* Host stub for esp_rom_crc.h: standard CRC-32 (same polynomial as
 * esp_rom_crc32_le). */
#pragma once
#include <stddef.h>
#include <stdint.h>

uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *buf, size_t len);
