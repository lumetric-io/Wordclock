#pragma once

// Include product config first so it can override defaults
#ifdef PRODUCT_CONFIG_HEADER
#include PRODUCT_CONFIG_HEADER
#elif defined(__has_include)
#if __has_include("product_config.h")
#include "product_config.h"
#endif
#endif

// Log buffer and default log level (can be overridden by product_config.h)
#ifndef DEFAULT_LOG_LEVEL
#define DEFAULT_LOG_LEVEL LOG_LEVEL_ERROR
#endif
#ifndef LOG_BUFFER_SIZE
#define LOG_BUFFER_SIZE 50  // Reduced from 150 to save flash space
#endif

// Default update channel (can be overridden by product_config.h)
#ifndef DEFAULT_UPDATE_CHANNEL
#define DEFAULT_UPDATE_CHANNEL "stable"
#endif

#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "26.2.2"
#endif
#ifndef UI_VERSION
#define UI_VERSION "26.2.2"
#endif
#ifndef PRODUCT_ID
#define PRODUCT_ID "wordclock-legacy"
#endif

#ifndef SUPPORT_OTA_V2
#define SUPPORT_OTA_V2 0
#endif

#ifndef OTA_ENABLED
#define OTA_ENABLED 1
#endif

// Where updates come from. Fixed here and not in secrets.h: together with the
// keys in ota_pubkeys.h and the roots in ota_roots.h this is what decides which
// firmware a clock will accept, so it belongs in the reviewed source. The old
// OTA_BASE_URL (http, ota2) is no longer read by the nextgen update path.
#ifndef OTA_SIGNED_BASE_URL
#define OTA_SIGNED_BASE_URL "https://ota.chronolett.com"
#endif

#ifndef OTA2_NO_CACHE_HEADERS
#define OTA2_NO_CACHE_HEADERS 1
#endif

#ifndef BLE_PROVISIONING_ENABLED
#define BLE_PROVISIONING_ENABLED 0
#endif

#ifndef BLE_PROVISIONING_TIMEOUT_SEC
#define BLE_PROVISIONING_TIMEOUT_SEC 600
#endif

#ifndef BLE_PROVISIONING_DISABLE_TIMEOUT
#define BLE_PROVISIONING_DISABLE_TIMEOUT 0
#endif

#ifndef BLE_DEVICE_NAME_PREFIX
#define BLE_DEVICE_NAME_PREFIX PRODUCT_ID "-"
#endif

#ifndef BLE_PASSKEY_DISPLAY_ENABLED
#define BLE_PASSKEY_DISPLAY_ENABLED 0
#endif

#ifndef BLE_PASSKEY_ON_MS
#define BLE_PASSKEY_ON_MS 700
#endif

#ifndef BLE_PASSKEY_OFF_MS
#define BLE_PASSKEY_OFF_MS 300
#endif

#ifndef SUPPORT_MINUTE_LEDS
#define SUPPORT_MINUTE_LEDS 1
#endif

/** LEDs used for status events (MqttDisconnected, NtpFailed, etc.). When LED_STATUS_EVENT_USE_MINUTE_LEDS is 1, minute LEDs from the layout are used instead. */
#ifndef LED_STATUS_EVENT_LED_COUNT
#define LED_STATUS_EVENT_LED_COUNT 0
#endif

/** When 1, use the layout's minute LEDs (EXTRA_MINUTE_LEDS) for status events; wordclock-mini uses 0 and defines LED_STATUS_EVENT_LED_IDS instead. */
#ifndef LED_STATUS_EVENT_USE_MINUTE_LEDS
#define LED_STATUS_EVENT_USE_MINUTE_LEDS 1
#endif

#ifndef SETUP_BLINK_ENABLED
#define SETUP_BLINK_ENABLED 1
#endif

/** When 0, no LED status events run (MqttDisconnected, NtpFailed, FirmwareCheck, etc.); clock display is never replaced. */
#ifndef LED_STATUS_EVENTS_ENABLED
#define LED_STATUS_EVENTS_ENABLED 1
#endif

#ifndef WIFI_MANAGER_ENABLED
#define WIFI_MANAGER_ENABLED 1
#endif

// Manual firmware/filesystem upload over HTTP (/update.html, /uploadFirmware,
// /uploadFs). Stays in release builds, behind admin auth, so a binary can be
// put on a clock by hand when the automatic update is not an option (Ron's
// decision, 2026-12-04). Know what that means: an uploaded image carries no
// signature, so this route is a way around the signed-update check for whoever
// holds the admin password. -DUPDATE_UPLOAD_ENABLED=0 compiles it out.
#ifndef UPDATE_UPLOAD_ENABLED
#define UPDATE_UPLOAD_ENABLED 1
#endif

// ArduinoOTA (espota push on OTA_PORT). Off in every release build: its
// password is one value for the whole fleet. Build with
// -DNETWORK_OTA_ENABLED=1 on the bench. Unrelated to OTA_ENABLED, which is the
// clock pulling its own updates over HTTP.
#ifndef NETWORK_OTA_ENABLED
#define NETWORK_OTA_ENABLED 0
#endif

// How long after power-up /factoryreset works without admin credentials.
#ifndef FACTORY_RESET_OPEN_WINDOW_MS
#define FACTORY_RESET_OPEN_WINDOW_MS 600000UL
#endif

#ifndef DATA_PIN
#define DATA_PIN 4
#endif
#define DEFAULT_BRIGHTNESS 5

#define CLOCK_NAME "Wordclock"
#define AP_NAME "Wordclock_AP"
#define OTA_PORT 3232

// Time
#define TZ_INFO "CET-1CEST,M3.5.0/2,M10.5.0/3"
#define NTP_SERVER1 "pool.ntp.org"
#define NTP_SERVER2 "time.nist.gov"

// Logging

#define SERIAL_BAUDRATE 115200
#define WIFI_CONFIG_PORTAL_TIMEOUT 300 // seconds
#define WIFI_PORTAL_FALLBACK_MS (WIFI_CONFIG_PORTAL_TIMEOUT * 1000UL) // ms without WiFi before opening portal
#define WIFI_CONNECT_MAX_RETRIES 20
#define WIFI_CONNECT_RETRY_DELAY_MS 500
#define MDNS_HOSTNAME "wordclock"
#define MDNS_START_DELAY_MS 1000
// How long to wait before retrying a failed mDNS registration. Registration
// runs from the loop (runtime_services.cpp, and bootstrap_main.cpp for the
// factory firmware), so without a gap a failure would be retried — and
// logged — on every tick.
#define MDNS_RETRY_INTERVAL_MS 10000
#define TIME_SYNC_TIMEOUT_MS 15000

#define OTA_UPDATE_COMPLETE_DELAY_MS 1000
#define EEPROM_WRITE_DELAY_MS 500

#define DAILY_FIRMWARE_CHECK_HOUR 2
#define DAILY_FIRMWARE_CHECK_MINUTE 0
#define DAILY_FIRMWARE_CHECK_INTERVAL_SEC 3600

constexpr unsigned long SWEEP_STEP_MS = 20;
constexpr unsigned long WORD_SEQUENCE_STEP_MS = 1000;
constexpr unsigned long WORD_SEQUENCE_HOLD_MS = 1000;
