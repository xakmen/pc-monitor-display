#pragma once

// Copy this file to wifi_config.h (ignored by git) and fill in your network.
#define WIFI_SSID "your-network"
#define WIFI_PASSWORD "your-password"

// Optional: alerts.in.ua API token and location UID (31 = Kyiv city, see devs.alerts.in.ua).
// Leave ALERTS_TOKEN undefined to build without air raid alerts.
#define ALERTS_TOKEN "your-token"
#define ALERTS_REGION_UID "31"
