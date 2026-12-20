#pragma once

// ESP32-S3 DevKitC-1 defaults. Check the exact board and harness before power-up.
// Onboard addressable RGB LED: v1.1 uses GPIO38; v1.0 uses GPIO48.
// The alternate image overrides CEM_RGB_GPIO at build time.
#define CEM_TWAI_TX_GPIO 4
#define CEM_TWAI_RX_GPIO 5
#define CEM_FRAM_SDA_GPIO 8
#define CEM_FRAM_SCL_GPIO 9
#ifndef CEM_RGB_GPIO
#define CEM_RGB_GPIO 38
#endif
// DevKitC-1 onboard BOOT button. Press only after normal firmware startup;
// holding it during reset selects the ROM download mode.
#define CEM_BUTTON_GPIO 0
#define CEM_FRAM_I2C_ADDRESS 0x50
// ESP32-S3 master I2C remains at 400 kHz in both search modes.
#define CEM_I2C_HZ 400000
#define CEM_CAN_BITRATE 500000
#define CEM_PIN_REVEAL_WINDOW_MS 30000
#define CEM_CANDIDATE_LIMIT 16777216u
