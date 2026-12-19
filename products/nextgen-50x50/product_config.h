#pragma once

#define PRODUCT_ID "nextgen-50x50"
#define FIRMWARE_VERSION "nextgen-50x50-26.12.19-rc.1"
#define UI_VERSION "ui-nextgen-50x50-26.12.17-rc.1"
#define PRODUCT_VARIANT_NEXTGEN 1
#define DATA_PIN 4
// Keeps the LEDs plus the ESP32 within a 5 V / 3 A USB charger. See led_power.h.
#define LED_POWER_LIMIT_MA 2000
#define SUPPORT_OTA_V2 1
// Channel files of this product live in channels/gen2/. See channelFilePath().
#define OTA_CHANNEL_TRACK "gen2"
#define BLE_PROVISIONING_ENABLED 0
#define WIFI_MANAGER_ENABLED 1
#define LED_STATUS_EVENTS_ENABLED 0
