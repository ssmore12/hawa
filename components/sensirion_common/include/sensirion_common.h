#pragma once

#include <stdint.h>

/**
 * Sensirion CRC-8 (polynomial 0x31, init 0xFF), shared by the SCD41 and SPS30.
 * Every 16-bit word on the wire is followed by one CRC byte over those two bytes.
 * Check value: sensirion_crc8({0xBE, 0xEF}, 2) == 0x92.
 */
uint8_t sensirion_crc8(const uint8_t *data, uint16_t len);
