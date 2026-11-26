#pragma once
namespace BoardConfig {
constexpr int SDA_PIN = 8;
constexpr int SCL_PIN = 9;
constexpr int IRQ_PIN = 4;
// Project's S3 SuperMini: discrete LED and WS2812 DIN share GPIO48.
constexpr int LED_PIN = 48;
constexpr bool DISCRETE_LED_ACTIVE_HIGH = true;
constexpr uint8_t STATUS_RGB_BRIGHTNESS = 24;
constexpr uint32_t I2C_HZ = 100000;
constexpr uint8_t I2C_ADDRESS = 0x50;
constexpr uint8_t DEVICE_LIMIT = 8;
constexpr uint16_t FIELD_OFF_MS = 5;
constexpr uint8_t DEFAULT_DRIVE = 7;
constexpr uint8_t HIGH_DRIVE_PRESET = 1;
// CN2 large PCB antenna with the series 1 nF capacitor, for Type B only.
constexpr uint8_t CN2_TYPE_B_DRIVE = HIGH_DRIVE_PRESET;
constexpr uint8_t CN2_TYPE_B_DAC = 144;
constexpr uint8_t CN2_TYPE_B_AM_CODE = 4; // 12% nominal ASK during write/read on ST25R3916B.
// The Mini AAT module has populated tuning capacitors. Retain the analog-table DAC values.
constexpr bool DISABLE_AAT = false;
constexpr bool AUTO_TUNE_ON_BOOT = true;
constexpr uint8_t AAT_SELF_TEST_MIN_CHANGE = 4; // Raw ADC counts across the test DAC points.
constexpr uint8_t AAT_SELF_TEST_WEAK_DRIVE = 10; // Recover measurement range when the normal probe clips.
constexpr uint16_t AAT_BOOT_LED_HOLD_MS = 750;
// Raw target values from ST's example algorithm; board-specific RF calibration
// may require different targets. These are not a compliance/read-range claim.
constexpr uint8_t AAT_PHASE_TARGET = 128;
constexpr uint8_t AAT_AMPLITUDE_TARGET = 196;
// Diagnostic warning margin, in ADC/DAC counts; not an RF pass/fail limit.
constexpr uint8_t AAT_EDGE_MARGIN_COUNTS = 4;
}
