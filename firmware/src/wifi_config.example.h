#pragma once

// Optional factory defaults: copy this file to wifi_config.h (ignored by git) and fill it in.
// Everything here can also be set from the Android app over Bluetooth, and saved values win.
#define WIFI_SSID "your-network"
#define WIFI_PASSWORD "your-password"

// Optional: alerts.in.ua API token and location UID (31 = Kyiv city, see devs.alerts.in.ua).
// Leave ALERTS_TOKEN undefined to start with air raid alerts off.
#define ALERTS_TOKEN "your-token"
#define ALERTS_REGION_UID "31"
