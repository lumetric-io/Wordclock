#pragma once

// Clear WiFi settings and restart the device
void resetWiFiSettings();

// Radio off while flash is written. Between the two calls the loop leaves Wi-Fi
// alone, otherwise it would reconnect right away.
void pauseWifiForUpdate();
void resumeWifiAfterUpdate();
