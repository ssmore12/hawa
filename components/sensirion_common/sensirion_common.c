#include "sensirion_common.h"

#define CRC8_POLYNOMIAL 0x31
#define CRC8_INIT 0xFF

uint8_t sensirion_crc8(const uint8_t *data, uint16_t len) {
    uint8_t crc = CRC8_INIT;
    for (uint16_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (uint8_t bit = 8; bit > 0; bit--) {
            if (crc & 0x80) {
                crc = (crc << 1) ^ CRC8_POLYNOMIAL;
            } else {
                crc = (crc << 1);
            }
        }
    }
    return crc;
}
