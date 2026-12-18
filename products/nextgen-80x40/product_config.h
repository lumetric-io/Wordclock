#pragma once

#define PRODUCT_ID "nextgen-80x40"
#define FIRMWARE_VERSION "nextgen-80x40-26.12.04-dev.1"
#define UI_VERSION "ui-nextgen-80x40-26.12.04-dev.1"
#define PRODUCT_VARIANT_NEXTGEN 1
#define DATA_PIN 4
// Keeps the LEDs plus the ESP32 within a 5 V / 3 A USB charger. See led_power.h.
// Not yet measured on an 80x40; the brownout guard lowers it when it is too high.
#define LED_POWER_LIMIT_MA 2000
#define SUPPORT_OTA_V2 1
#define BLE_PROVISIONING_ENABLED 0
#define WIFI_MANAGER_ENABLED 1
#define LED_STATUS_EVENTS_ENABLED 0
