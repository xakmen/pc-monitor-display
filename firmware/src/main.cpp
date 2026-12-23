#include <Arduino.h>
#include <HTTPClient.h>
#include <NimBLEDevice.h>
#include <Preferences.h>
#include <TFT_eSPI.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WiFiUdp.h>
#include <mbedtls/sha256.h>
#include <time.h>

#include "fonts_limits.h"
#include "fonts_uk.h"

// wifi_config.h only provides factory defaults; settings saved from the app take precedence.
// Published builds (RELEASE_BUILD) leave it out, so the owner's password never ships in a binary.
#if __has_include("wifi_config.h") && !defined(RELEASE_BUILD)
#include "wifi_config.h"
#endif
#ifndef WIFI_SSID
#define WIFI_SSID ""
#define WIFI_PASSWORD ""
#endif
#ifndef ALERTS_TOKEN
#define ALERTS_TOKEN ""
#endif
#ifndef WEATHER_LATITUDE
#define WEATHER_LATITUDE "50.45"
#define WEATHER_LONGITUDE "30.52"
#endif
#ifndef ALERTS_REGION_UID
#define ALERTS_REGION_UID "31"
#endif

// Set from the VERSION file by tools/version.py.
#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "dev"
#endif
// Firmware updates are only accepted from this project's GitHub releases.
#define UPDATE_URL_PREFIX "https://github.com/xakmen/pc-monitor-display/releases/download/"

TFT_eSPI tft;
WiFiUDP udp;

static const uint8_t kButtonPin = 0;
static const uint8_t kLedPin = 2;
static const int16_t kC = 120;
static const uint16_t kGaugeStart = 45;
static const uint16_t kGaugeSweep = 270;
static const uint32_t kPcTimeoutMs = 5000;
static const uint32_t kBootTimeoutMs = 20000;
static const uint32_t kMessageMs = 1800;
static const uint32_t kAlertMessageMs = 10000;
// alerts.in.ua allows 8-10 requests a minute per IP; this is 3.
static const uint32_t kAlertIntervalMs = 20000;
static const uint32_t kAlertStaleMs = 3UL * 60UL * 1000UL;
static const uint32_t kWeatherIntervalMs = 15UL * 60UL * 1000UL;
static const uint32_t kWeatherRetryMs = 60UL * 1000UL;
static const uint16_t kUdpPort = 4210;
static const uint32_t kLongPressMs = 1500;
// Bluetooth setup closes by itself after this long without a phone connected.
static const uint32_t kConfigIdleMs = 5UL * 60UL * 1000UL;
// POSIX TZ string for Kyiv (EET/EEST with automatic daylight saving).
static const char *kDefaultTimezone = "EET-2EEST,M3.5.0/3,M10.5.0/4";
// Bluetooth setup service; the Android app (android/) uses the same UUIDs.
static const char *kBleService = "7d2e0001-4c1a-4f6b-9b6e-5a3c8f1d2b90";
static const char *kBleConfig = "7d2e0002-4c1a-4f6b-9b6e-5a3c8f1d2b90";
static const char *kBleCommand = "7d2e0003-4c1a-4f6b-9b6e-5a3c8f1d2b90";
static const char *kBleStatus = "7d2e0004-4c1a-4f6b-9b6e-5a3c8f1d2b90";
static const char *kBleScan = "7d2e0005-4c1a-4f6b-9b6e-5a3c8f1d2b90";
static const char *kDays[] = {"НД", "ПН", "ВТ", "СР", "ЧТ", "ПТ", "СБ"};
static const char *kMonths[] = {"СІЧ", "ЛЮТ", "БЕР", "КВІ", "ТРА", "ЧЕР", "ЛИП", "СЕР", "ВЕР", "ЖОВ", "ЛИС", "ГРУ"};

static const uint16_t kBg = TFT_BLACK;
// Drawing colours. The backlight is not wired to a GPIO, so brightness is done in software:
// setPalette() scales every colour, which is why these are variables and not constants.
static uint16_t kTrack, kTick, kGrey, kCloud, kGreen, kOrange, kRed, kCyan, kYellow, kViolet, kClay, kWhite;

struct PaletteEntry
{
  uint16_t *slot;
  uint16_t base;
};
static const PaletteEntry kPalette[] = {
    {&kTrack, 0x2945}, {&kTick, 0x4A69}, {&kGrey, 0x8C92}, {&kCloud, 0xC638}, {&kGreen, 0x3E8F}, {&kOrange, 0xFD05},
    {&kRed, 0xF22E}, {&kCyan, 0x3DFF}, {&kYellow, 0xFE8E}, {&kViolet, 0xB3FF}, {&kClay, 0xDBAA}, {&kWhite, 0xFFFF}};
static int shownBrightness = -1;

// Brightness in percent. Everything already on screen keeps its old colours until redrawn.
static void setPalette(int percent)
{
  percent = constrain(percent, 5, 100);
  for (const PaletteEntry &entry : kPalette)
  {
    uint16_t r = (entry.base >> 11) * percent / 100;
    uint16_t g = ((entry.base >> 5) & 0x3F) * percent / 100;
    uint16_t b = (entry.base & 0x1F) * percent / 100;
    *entry.slot = r << 11 | g << 5 | b;
  }
  shownBrightness = percent;
}

enum Screen : uint8_t
{
  kHome,
  kPc,
  kLimits
};
enum Icon : uint8_t
{
  kSun,
  kPartly,
  kCloudy,
  kFog,
  kRain,
  kSnow,
  kStorm
};
// Air raid status of the configured location, in rising order of severity.
enum Alert : int8_t
{
  kAlertUnknown = -1,
  kAlertNone,
  kAlertYellow,
  kAlertPartial,
  kAlertRed
};

struct PcStats
{
  int cpu = -1, ram = -1, gpu = -1, gpuTemp = -1;
  String down, up;
  // Claude plan limits: percent used and minutes until reset, -1 when unknown.
  int session = -1, sessionReset = -1, week = -1, weekReset = -1, model = -1, modelReset = -1;
};

struct Weather
{
  bool valid = false;
  int temp = 0;
  int code = 0;
};

struct ClockState
{
  bool valid = false;
  int sec = -1;
  String timeText, dateText;
};

// User settings, kept in NVS and edited over Bluetooth.
struct Settings
{
  String ssid, pass, alertsToken, alertsUid, lat, lon, tz;
  // Display: brightness in percent, an optional dimmer level between two times of day (minutes
  // since midnight), and how often the two PC screens swap by themselves (seconds, 0 = never).
  int brightness = 100, nightBrightness = 20, nightFrom = 23 * 60, nightTo = 7 * 60, rotate = 0;
  bool night = false;
};

static Settings cfg;
static bool pendingWifiChange = false;
// Secret shared with the phone app: handed over during Bluetooth setup, required by the HTTP API.
static String deviceKey;
static char deviceName[20];
static bool configMode = false;
// Guards the alert fields of cfg (read by the alerts task) and the strings handed over by the BLE task.
static SemaphoreHandle_t lock;
static PcStats pc;
static Weather weather;
static ClockState clockState;
static Screen screen = kHome;
static bool booting = true;
static bool forceRedraw = true;
static bool homeDirty = false;
static uint32_t lastPcMs = 0;
static uint32_t messageUntilMs = 0;
static uint32_t screenSinceMs = 0;
static uint32_t weatherOkMs = 0;
static uint32_t weatherTryMs = 0;
static String line;
// Written by the alerts task on the other core, read by the main loop.
static volatile int8_t alertFetched = kAlertUnknown;
// A firmware update needs the RAM of the alerts TLS session: it asks the task to pause and waits.
static volatile bool alertPaused = false, alertBusy = false;
static Alert alert = kAlertUnknown;

// Milliseconds since a timestamp taken as `millis() | 1` (0 means "never"). Such a timestamp can lie
// 1 ms in the future, where a plain unsigned subtraction wraps to ~49 days; treat that as zero.
static uint32_t since(uint32_t mark)
{
  int32_t elapsed = millis() - mark;
  return elapsed < 0 ? 0 : elapsed;
}

static bool pcConnected() { return lastPcMs != 0 && since(lastPcMs) < kPcTimeoutMs; }

static uint16_t loadColor(int pct)
{
  if (pct >= 85)
    return kRed;
  if (pct >= 60)
    return kOrange;
  return kGreen;
}

// Arc in TFT_eSPI angles (0 = 6 o'clock, clockwise); end may exceed 360 to wrap around.
static void drawArcWrapped(int16_t r, int16_t ir, int16_t cy, uint16_t start, uint16_t end, uint16_t color, bool roundEnds)
{
  if (end <= start)
    return;
  if (end <= 360)
  {
    tft.drawSmoothArc(kC, cy, r, ir, start, end, color, kBg, roundEnds);
    return;
  }
  if (start < 360)
    tft.drawSmoothArc(kC, cy, r, ir, start, 360, color, kBg, false);
  tft.drawSmoothArc(kC, cy, r, ir, start < 360 ? 0 : start - 360, end - 360, color, kBg, false);
}

static void drawGauge(int16_t r, int16_t width, int pct, uint16_t color)
{
  uint16_t end = kGaugeStart + kGaugeSweep;
  uint16_t split = kGaugeStart + (uint32_t)kGaugeSweep * constrain(pct, 0, 100) / 100;
  if (split < end)
    drawArcWrapped(r, r - width, kC, split, end, kTrack, true);
  if (split > kGaugeStart)
    drawArcWrapped(r, r - width, kC, kGaugeStart, split, color, true);
}

static void drawNumber(const String &text, int16_t x, int16_t y, uint8_t font, uint16_t color, int16_t padding)
{
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(color, kBg);
  tft.setTextPadding(padding);
  tft.drawString(text, x, y, font);
}

static void drawText(const String &text, int16_t x, int16_t y, const uint8_t *font, uint16_t color, int16_t padding)
{
  tft.loadFont(font);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(color, kBg);
  tft.setTextPadding(padding);
  tft.drawString(text, x, y);
  tft.unloadFont();
}

static void drawMonitorIcon(int16_t x, int16_t y, uint16_t color)
{
  tft.drawRoundRect(x - 20, y - 16, 40, 27, 4, color);
  tft.drawRoundRect(x - 19, y - 15, 38, 25, 3, color);
  tft.fillRect(x - 2, y + 11, 4, 5, color);
  tft.fillRoundRect(x - 10, y + 16, 20, 3, 1, color);
}

// ---------- weather ----------

static Icon weatherIcon(int code)
{
  if (code <= 1)
    return kSun;
  if (code == 2)
    return kPartly;
  if (code == 3)
    return kCloudy;
  if (code == 45 || code == 48)
    return kFog;
  if (code >= 95)
    return kStorm;
  if ((code >= 71 && code <= 77) || code == 85 || code == 86)
    return kSnow;
  return kRain;
}

static const char *weatherText(int code)
{
  if (code == 0)
    return "Ясно";
  if (code == 1)
    return "Переважно ясно";
  if (code == 2)
    return "Мінлива хмарність";
  if (code == 3)
    return "Хмарно";
  if (code == 45 || code == 48)
    return "Туман";
  if (code >= 51 && code <= 57)
    return "Мряка";
  if (code >= 61 && code <= 67)
    return "Дощ";
  if (code >= 71 && code <= 77)
    return "Сніг";
  if (code >= 80 && code <= 82)
    return "Злива";
  if (code == 85 || code == 86)
    return "Снігопад";
  if (code >= 95)
    return "Гроза";
  return "";
}

static void drawSunShape(int16_t x, int16_t y, int16_t r)
{
  tft.fillCircle(x, y, r, kYellow);
  for (uint8_t i = 0; i < 8; i++)
  {
    float a = i * PI / 4;
    int16_t x0 = x + lroundf(cosf(a) * (r + 3)), y0 = y + lroundf(sinf(a) * (r + 3));
    int16_t x1 = x + lroundf(cosf(a) * (r + 7)), y1 = y + lroundf(sinf(a) * (r + 7));
    tft.drawLine(x0, y0, x1, y1, kYellow);
    tft.drawLine(x0 + 1, y0, x1 + 1, y1, kYellow);
  }
}

static void drawCloudShape(int16_t x, int16_t y, uint16_t color)
{
  tft.fillCircle(x - 9, y + 1, 7, color);
  tft.fillCircle(x + 1, y - 5, 10, color);
  tft.fillCircle(x + 11, y + 2, 6, color);
  tft.fillRoundRect(x - 16, y + 1, 34, 8, 4, color);
}

static void drawWeatherIcon(Icon icon, int16_t x, int16_t y)
{
  tft.fillRect(x - 24, y - 22, 48, 44, kBg);
  switch (icon)
  {
  case kSun:
    drawSunShape(x, y, 9);
    break;
  case kPartly:
    drawSunShape(x - 7, y - 6, 7);
    drawCloudShape(x + 3, y + 4, kCloud);
    break;
  case kCloudy:
    drawCloudShape(x, y, kCloud);
    break;
  case kFog:
    for (int8_t i = -1; i <= 1; i++)
      tft.fillRoundRect(x - 16 + (i == 0 ? 4 : 0), y + i * 9 - 2, 28, 4, 2, kGrey);
    break;
  case kRain:
    drawCloudShape(x, y - 5, kCloud);
    for (int8_t i = -1; i <= 1; i++)
    {
      tft.drawLine(x + i * 9 + 2, y + 8, x + i * 9 - 2, y + 17, kCyan);
      tft.drawLine(x + i * 9 + 3, y + 8, x + i * 9 - 1, y + 17, kCyan);
    }
    break;
  case kSnow:
    drawCloudShape(x, y - 5, kCloud);
    for (int8_t i = -1; i <= 1; i++)
      tft.fillCircle(x + i * 9, y + 11 + (i == 0 ? 4 : 0), 2, kWhite);
    break;
  case kStorm:
    drawCloudShape(x, y - 5, kGrey);
    tft.fillTriangle(x + 3, y + 5, x - 5, y + 14, x + 1, y + 14, kYellow);
    tft.fillTriangle(x - 1, y + 12, x + 5, y + 12, x - 3, y + 21, kYellow);
    break;
  }
}

static bool jsonNumber(const String &body, int from, const char *key, float &out)
{
  String needle = String("\"") + key + "\":";
  int at = body.indexOf(needle, from);
  if (at < 0)
    return false;
  int start = at + needle.length();
  out = body.substring(start, start + 12).toFloat();
  return true;
}

static bool fetchWeather()
{
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(6000);
  String url = String("https://api.open-meteo.com/v1/forecast?latitude=") + cfg.lat +
               "&longitude=" + cfg.lon + "&current=temperature_2m,weather_code";
  if (!http.begin(client, url))
    return false;
  int status = http.GET();
  String body = status == 200 ? http.getString() : String();
  http.end();
  int current = body.indexOf("\"current\":");
  float temp, code;
  if (current < 0 || !jsonNumber(body, current, "temperature_2m", temp) || !jsonNumber(body, current, "weather_code", code))
  {
    Serial.printf("Weather request failed, HTTP %d\n", status);
    return false;
  }
  weather.valid = true;
  weather.temp = lroundf(temp);
  weather.code = lroundf(code);
  return true;
}

static void pollWeather()
{
  if (WiFi.status() != WL_CONNECTED)
    return;
  bool due = weatherOkMs == 0 || since(weatherOkMs) > kWeatherIntervalMs;
  if (!due || (weatherTryMs != 0 && since(weatherTryMs) < kWeatherRetryMs))
    return;
  weatherTryMs = millis() | 1;
  if (fetchWeather())
  {
    weatherOkMs = millis() | 1;
    homeDirty = true;
  }
}

// ---------- air raid alerts ----------

static uint16_t alertColor()
{
  return alert == kAlertRed ? kRed : alert > kAlertNone ? kOrange : kYellow;
}

static const char *alertText()
{
  switch (alert)
  {
  case kAlertRed:
    return "ТРИВОГА";
  case kAlertPartial:
    return "ЧАСТКОВА ТРИВОГА";
  case kAlertYellow:
    return "ЗАГРОЗА";
  default:
    return nullptr;
  }
}

// Runs on its own task so the TLS request never stalls the clock or the PC gauges.
// Without a token it idles and the status stays unknown.
static void alertTask(void *)
{
  uint32_t okMs = 0;
  for (;;)
  {
    char token[100], uid[8];
    xSemaphoreTake(lock, portMAX_DELAY);
    strlcpy(token, cfg.alertsToken.c_str(), sizeof(token));
    strlcpy(uid, cfg.alertsUid.c_str(), sizeof(uid));
    xSemaphoreGive(lock);
    if (alertPaused)
    {
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }
    if (!token[0])
    {
      alertFetched = kAlertUnknown;
      okMs = 0;
    }
    else if (WiFi.status() == WL_CONNECTED)
    {
      alertBusy = true;
      WiFiClientSecure client;
      client.setInsecure();
      HTTPClient http;
      http.setTimeout(6000);
      int status = -1;
      String body;
      if (http.begin(client, String("https://api.alerts.in.ua/v2/iot/active_air_raid_alerts/") + uid + ".json"))
      {
        http.addHeader("Authorization", String("Bearer ") + token);
        status = http.GET();
        if (status == 200)
          body = http.getString();
        http.end();
      }
      body.trim();
      // The response is a one-letter JSON string such as "R".
      int8_t parsed = kAlertUnknown;
      if (body.length() == 3 && body[0] == '"')
      {
        switch (body[1])
        {
        case 'N':
          parsed = kAlertNone;
          break;
        case 'Y':
          parsed = kAlertYellow;
          break;
        case 'P':
          parsed = kAlertPartial;
          break;
        case 'R':
        case 'A':
          parsed = kAlertRed;
          break;
        }
      }
      if (parsed != kAlertUnknown)
      {
        alertFetched = parsed;
        okMs = millis() | 1;
      }
      else
      {
        Serial.printf("Alerts request failed, HTTP %d\n", status);
      }
      alertBusy = false;
    }
    if (okMs != 0 && since(okMs) > kAlertStaleMs)
    {
      alertFetched = kAlertUnknown;
      okMs = 0;
    }
    vTaskDelay(pdMS_TO_TICKS(kAlertIntervalMs));
  }
}

// ---------- screens ----------

static void drawHomeScreen()
{
  static int shownSec = -1;
  static String shownTime, shownDate;
  int sec = constrain(clockState.sec, 0, 59);
  if (forceRedraw || sec < shownSec)
    drawArcWrapped(119, 114, kC, 0, 360, kTrack, false);
  if (forceRedraw)
  {
    for (uint8_t i = 0; i < 12; i++)
    {
      float a = i * PI / 6;
      int16_t inner = (i % 3 == 0) ? 102 : 106;
      tft.drawLine(kC + lroundf(sinf(a) * inner), kC - lroundf(cosf(a) * inner), kC + lroundf(sinf(a) * 110), kC - lroundf(cosf(a) * 110), kTick);
    }
    tft.fillRoundRect(kC - 28, 122, 56, 2, 1, kTick);
  }
  if (clockState.valid && sec > 0 && (forceRedraw || sec != shownSec))
    drawArcWrapped(119, 114, kC, 180, 180 + sec * 6, alertColor(), false);
  shownSec = sec;
  if (forceRedraw || clockState.dateText != shownDate)
  {
    drawText(clockState.dateText, kC, 52, kFontSmall, kGrey, 130);
    shownDate = clockState.dateText;
  }
  if (forceRedraw || clockState.timeText != shownTime)
  {
    drawNumber(clockState.valid ? clockState.timeText : String("--:--"), kC, 94, 6, kWhite, 170);
    shownTime = clockState.timeText;
  }
  if (forceRedraw || homeDirty)
  {
    tft.fillRect(kC - 80, 128, 160, 72, kBg);
    if (weather.valid)
    {
      String number = String(weather.temp);
      int16_t numberWidth = tft.textWidth(number, 4);
      int16_t total = 48 + 8 + numberWidth + 10;
      int16_t x = kC - total / 2;
      drawWeatherIcon(weatherIcon(weather.code), x + 24, 150);
      tft.setTextDatum(ML_DATUM);
      tft.setTextColor(kWhite, kBg);
      tft.setTextPadding(0);
      tft.drawString(number, x + 56, 152, 4);
      tft.drawCircle(x + 56 + numberWidth + 5, 144, 3, kWhite);
      tft.drawCircle(x + 56 + numberWidth + 5, 144, 2, kWhite);
    }
    // An active alert takes the place of the weather description.
    if (alertText())
      drawText(alertText(), kC, 186, kFontSmall, alertColor(), 0);
    else if (weather.valid)
      drawText(weatherText(weather.code), kC, 186, kFontSmall, kGrey, 0);
    homeDirty = false;
  }
}

static void drawSpeed(const String &text, int16_t y, uint16_t color, bool down)
{
  // Narrow enough to stay clear of the gauge ring ends on both sides.
  tft.fillRect(kC - 56, y - 10, 112, 20, kBg);
  tft.loadFont(kFontSmall);
  int16_t width = tft.textWidth(text) + 16;
  int16_t x = kC - width / 2;
  if (down)
    tft.fillTriangle(x, y - 4, x + 10, y - 4, x + 5, y + 5, color);
  else
    tft.fillTriangle(x, y + 4, x + 10, y + 4, x + 5, y - 5, color);
  tft.setTextDatum(ML_DATUM);
  tft.setTextColor(color, kBg);
  tft.setTextPadding(0);
  tft.drawString(text, x + 16, y);
  tft.unloadFont();
}

// 14 px row icons, centred on (x, y).
static void drawCpuIcon(int16_t x, int16_t y, uint16_t color)
{
  tft.drawRect(x - 5, y - 5, 10, 10, color);
  tft.fillRect(x - 2, y - 2, 4, 4, color);
  for (int8_t i = -3; i <= 3; i += 3)
  {
    tft.drawFastVLine(x + i, y - 7, 2, color);
    tft.drawFastVLine(x + i, y + 5, 2, color);
    tft.drawFastHLine(x - 7, y + i, 2, color);
    tft.drawFastHLine(x + 5, y + i, 2, color);
  }
}

static void drawGpuIcon(int16_t x, int16_t y, uint16_t color)
{
  tft.drawRect(x - 6, y - 5, 13, 9, color);
  tft.drawFastVLine(x - 7, y - 6, 12, color);
  tft.drawCircle(x - 2, y - 1, 2, color);
  tft.drawCircle(x + 3, y - 1, 2, color);
  tft.fillRect(x - 4, y + 4, 6, 2, color);
}

static void drawRamIcon(int16_t x, int16_t y, uint16_t color)
{
  tft.drawRect(x - 7, y - 4, 14, 7, color);
  for (int8_t i = -5; i <= 3; i += 4)
    tft.fillRect(x + i, y - 2, 2, 3, color);
  for (int8_t i = -6; i <= 6; i += 2)
    tft.drawFastVLine(x + i, y + 3, 2, color);
}

// One ring plus an "icon LABEL  42 %" row; rings run outside-in in the same order as the rows
// top-down. Each stat has its own colour, shared by ring and icon, and turns red under heavy load.
static void drawStat(void (*icon)(int16_t, int16_t, uint16_t), const char *label, int value, uint16_t base, int16_t radius, int16_t y)
{
  uint16_t color = value >= 85 ? kRed : base;
  drawGauge(radius, 8, max(value, 0), color);
  tft.fillRect(kC - 64, y - 14, 126, 28, kBg);
  icon(kC - 55, y + 1, color);
  tft.setTextPadding(0);
  tft.setTextDatum(ML_DATUM);
  tft.setTextColor(kGrey, kBg);
  tft.drawString(label, kC - 43, y + 2, 2);
  tft.setTextDatum(MR_DATUM);
  tft.drawString("%", kC + 60, y + 2, 2);
  tft.setTextColor(kWhite, kBg);
  tft.drawString(value < 0 ? String("--") : String(value), kC + 44, y, 4);
}

static void drawGpuTemp()
{
  static const int16_t kY = 160;
  tft.fillRect(kC - 50, kY - 9, 100, 18, kBg);
  if (pc.gpuTemp < 0)
    return;
  uint16_t color = pc.gpuTemp >= 80 ? kRed : pc.gpuTemp >= 70 ? kOrange : kGrey;
  String text = String("GPU ") + pc.gpuTemp;
  int16_t width = tft.textWidth(text, 2);
  int16_t x = kC - (width + 7 + tft.textWidth("C", 2)) / 2;
  tft.setTextPadding(0);
  tft.setTextDatum(ML_DATUM);
  tft.setTextColor(color, kBg);
  tft.drawString(text, x, kY, 2);
  tft.drawCircle(x + width + 3, kY - 5, 2, color);
  tft.drawString("C", x + width + 7, kY, 2);
}

static void drawPcScreen()
{
  static int shownCpu = -2, shownGpu = -2, shownRam = -2, shownTemp = -2;
  static String shownDown, shownUp;
  if (forceRedraw)
  {
    // Small monitor mark at the top tells this screen apart from the limits one.
    tft.drawRoundRect(kC - 9, 41, 18, 12, 2, kGrey);
    tft.fillRect(kC - 1, 53, 2, 3, kGrey);
    tft.drawFastHLine(kC - 5, 56, 10, kGrey);
  }
  if (forceRedraw || pc.cpu != shownCpu)
  {
    drawStat(drawCpuIcon, "CPU", pc.cpu, kCyan, 119, 74);
    shownCpu = pc.cpu;
  }
  if (forceRedraw || pc.gpu != shownGpu)
  {
    drawStat(drawGpuIcon, "GPU", pc.gpu, kGreen, 108, 104);
    shownGpu = pc.gpu;
  }
  if (forceRedraw || pc.ram != shownRam)
  {
    drawStat(drawRamIcon, "RAM", pc.ram, kViolet, 97, 134);
    shownRam = pc.ram;
  }
  if (forceRedraw || pc.gpuTemp != shownTemp)
  {
    drawGpuTemp();
    shownTemp = pc.gpuTemp;
  }
  if (forceRedraw || pc.down != shownDown)
  {
    drawSpeed(pc.down, 194, kGreen, true);
    shownDown = pc.down;
  }
  if (forceRedraw || pc.up != shownUp)
  {
    drawSpeed(pc.up, 214, kCyan, false);
    shownUp = pc.up;
  }
}

static String resetText(int minutes)
{
  if (minutes < 60)
    return String(minutes) + "хв";
  if (minutes < 1440)
    return String(minutes / 60) + "г " + minutes % 60 + "хв";
  return String(minutes / 1440) + "д " + minutes % 1440 / 60 + "г";
}

// Claude-style spark: twelve uneven rays.
static void drawSpark(int16_t x, int16_t y)
{
  static const float kRays[] = {9, 6.5, 8.5, 6, 9, 7, 8.5, 6, 9, 6.5, 8, 7};
  for (uint8_t i = 0; i < 12; i++)
  {
    float a = (i * 30 + 8) * DEG_TO_RAD;
    tft.drawWideLine(x + sinf(a) * 2.2f, y - cosf(a) * 2.2f, x + sinf(a) * kRays[i], y - cosf(a) * kRays[i], 2.4f, kClay, kBg);
  }
}

static void drawLabel(const String &text, int16_t x, int16_t y, const uint8_t *font, uint16_t color, uint8_t datum = MC_DATUM)
{
  tft.loadFont(font);
  tft.setTextDatum(datum);
  tft.setTextColor(color, kBg);
  tft.setTextPadding(0);
  tft.drawString(text, x, y);
  tft.unloadFont();
}

// A secondary limit: name, percent and a short bar, in a 46 px column starting at x.
static void drawLimitColumn(int16_t x, const char *label, int value)
{
  static const int16_t kWidth = 46, kHeight = 5;
  tft.fillRect(x - 2, 147, kWidth + 6, 46, kBg);
  drawLabel(label, x, 156, kFontLabel, kGrey, ML_DATUM);
  drawLabel(value < 0 ? String("-") : String(value) + "%", x, 174, kFontValue, kWhite, ML_DATUM);
  tft.fillRoundRect(x, 186, kWidth, kHeight, 2, kTrack);
  int16_t width = kWidth * constrain(value, 0, 100) / 100;
  if (width >= kHeight)
    tft.fillRoundRect(x, 186, width, kHeight, 2, loadColor(value));
}

static void drawResetLine(const char *label, int minutes, int16_t y, int16_t halfWidth)
{
  tft.fillRect(kC - halfWidth, y - 9, halfWidth * 2, 18, kBg);
  if (minutes >= 0)
    drawLabel(String(label) + resetText(minutes), kC, y, kFontLabel, kGrey);
}

// Claude plan limits. The weekly Fable limit is the main one: the ring and the big number.
// The 5-hour session and the weekly all-models limit sit below as a pair of small bars.
static void drawLimitsScreen()
{
  static PcStats shown;
  if (forceRedraw)
  {
    drawSpark(kC - 24, 46);
    drawLabel("Fable", kC - 10, 47, kFontLabel, kCloud, ML_DATUM);
  }
  if (forceRedraw || pc.model != shown.model)
  {
    drawGauge(119, 11, max(pc.model, 0), loadColor(pc.model));
    tft.fillRect(kC - 80, 62, 160, 54, kBg);
    String number = pc.model < 0 ? String("-") : String(pc.model);
    tft.loadFont(kFontBig);
    int16_t numberWidth = tft.textWidth(number);
    tft.unloadFont();
    // Number and its smaller percent sign are centred together.
    int16_t x = kC - (numberWidth + 4 + 16) / 2;
    drawLabel(number, x, 90, kFontBig, kWhite, ML_DATUM);
    drawLabel("%", x + numberWidth + 4, 100, kFontValue, kGrey, ML_DATUM);
  }
  if (forceRedraw || pc.modelReset != shown.modelReset)
    drawResetLine("тиждень · ще ", pc.modelReset, 128, 86);
  if (forceRedraw || pc.session != shown.session)
    drawLimitColumn(kC - 54, "Сесія", pc.session);
  if (forceRedraw || pc.week != shown.week)
    drawLimitColumn(kC + 8, "Тиждень", pc.week);
  if (forceRedraw || pc.sessionReset != shown.sessionReset)
    drawResetLine("сесія · ", pc.sessionReset, 214, 60);
  shown = pc;
}

static void drawConfigScreen();

static void render()
{
  if (booting || messageUntilMs != 0)
    return;
  if (forceRedraw)
    tft.fillScreen(kBg);
  // Bluetooth setup covers whatever screen is current until it is closed.
  if (configMode)
    drawConfigScreen();
  else if (screen == kHome)
    drawHomeScreen();
  else if (screen == kPc)
    drawPcScreen();
  else
    drawLimitsScreen();
  forceRedraw = false;
}

static void showScreen(Screen next)
{
  screen = next;
  screenSinceMs = millis() | 1;
  forceRedraw = true;
  render();
}

static void showNoConnection()
{
  tft.fillScreen(kBg);
  drawMonitorIcon(kC, 78, kGrey);
  for (int8_t d = -1; d <= 1; d++)
  {
    tft.drawLine(kC - 7 + d, 67, kC + 7 + d, 79, kRed);
    tft.drawLine(kC + 7 + d, 67, kC - 7 + d, 79, kRed);
  }
  drawText("НЕМАЄ З'ЄДНАННЯ", kC, 128, kFontSmall, kOrange, 0);
  drawText("з комп'ютером", kC, 150, kFontSmall, kGrey, 0);
  messageUntilMs = (millis() + kMessageMs) | 1;
  screen = kHome;
}

// Full-screen notice for the start of a red alert and for the all-clear, shown over any screen.
static void showAlertMessage(bool alarm)
{
  uint16_t color = alarm ? kRed : kGreen;
  tft.fillScreen(kBg);
  drawArcWrapped(119, 110, kC, 0, 360, color, false);
  if (alarm)
  {
    tft.fillTriangle(kC, 42, kC - 38, 106, kC + 38, 106, color);
    tft.fillRoundRect(kC - 3, 64, 6, 22, 3, kBg);
    tft.fillCircle(kC, 95, 4, kBg);
  }
  else
  {
    for (int8_t d = -3; d <= 3; d++)
    {
      tft.drawLine(kC - 26, 76 + d, kC - 8, 94 + d, color);
      tft.drawLine(kC - 8, 94 + d, kC + 26, 60 + d, color);
    }
  }
  drawText(alarm ? "ПОВІТРЯНА" : "ВІДБІЙ", kC, 138, kFontTitle, kWhite, 0);
  drawText(alarm ? "ТРИВОГА" : "ТРИВОГИ", kC, 166, kFontTitle, color, 0);
  messageUntilMs = (millis() + kAlertMessageMs) | 1;
}

static void pollAlerts()
{
  Alert next = (Alert)alertFetched;
  if (next == alert)
    return;
  Alert previous = alert;
  alert = next;
  Serial.printf("Alert status %d -> %d\n", previous, next);
  if (next == kAlertRed)
    showAlertMessage(true);
  else if (next == kAlertNone && previous > kAlertNone)
    showAlertMessage(false);
  else if (messageUntilMs == 0 && screen == kHome)
    showScreen(kHome);
}

// ---------- settings ----------

// Preferences logs an error for every missing key, so look before reading.
static String storedString(Preferences &prefs, const char *key, const char *fallback)
{
  return prefs.isKey(key) ? prefs.getString(key, fallback) : String(fallback);
}

static void saveSettings();

static void loadSettings()
{
  Preferences prefs;
  prefs.begin("cfg", false);
  cfg.ssid = storedString(prefs, "ssid", WIFI_SSID);
  cfg.pass = storedString(prefs, "pass", WIFI_PASSWORD);
  cfg.alertsToken = storedString(prefs, "atok", ALERTS_TOKEN);
  cfg.alertsUid = storedString(prefs, "auid", ALERTS_REGION_UID);
  cfg.lat = storedString(prefs, "lat", WEATHER_LATITUDE);
  cfg.lon = storedString(prefs, "lon", WEATHER_LONGITUDE);
  cfg.tz = storedString(prefs, "tz", kDefaultTimezone);
  if (prefs.isKey("bri"))
  {
    cfg.brightness = prefs.getInt("bri", cfg.brightness);
    cfg.night = prefs.getBool("night", cfg.night);
    cfg.nightFrom = prefs.getInt("nfrom", cfg.nightFrom);
    cfg.nightTo = prefs.getInt("nto", cfg.nightTo);
    cfg.nightBrightness = prefs.getInt("nbri", cfg.nightBrightness);
    cfg.rotate = prefs.getInt("rot", cfg.rotate);
  }
  // First run of a build that carries wifi_config.h: copy its values into NVS, so that a later
  // firmware built without that file (every published release) still finds the network.
  bool firstRun = !prefs.isKey("ssid") && cfg.ssid.length();
  // The key is made once and then never changes, so a phone that has it keeps working.
  deviceKey = storedString(prefs, "key", "");
  if (deviceKey.length() != 32)
  {
    deviceKey = "";
    for (int i = 0; i < 4; i++)
    {
      char part[9];
      snprintf(part, sizeof(part), "%08x", (unsigned)esp_random());
      deviceKey += part;
    }
    prefs.putString("key", deviceKey);
  }
  prefs.end();
  if (firstRun)
  {
    saveSettings();
    Serial.println("Default settings stored in NVS");
  }
  else
  {
    Serial.println(cfg.ssid.length() ? "Settings loaded from NVS" : "No network configured");
  }
}

static void saveSettings()
{
  Preferences prefs;
  prefs.begin("cfg", false);
  prefs.putString("ssid", cfg.ssid);
  prefs.putString("pass", cfg.pass);
  prefs.putString("atok", cfg.alertsToken);
  prefs.putString("auid", cfg.alertsUid);
  prefs.putString("lat", cfg.lat);
  prefs.putString("lon", cfg.lon);
  prefs.putString("tz", cfg.tz);
  prefs.putInt("bri", cfg.brightness);
  prefs.putBool("night", cfg.night);
  prefs.putInt("nfrom", cfg.nightFrom);
  prefs.putInt("nto", cfg.nightTo);
  prefs.putInt("nbri", cfg.nightBrightness);
  prefs.putInt("rot", cfg.rotate);
  prefs.end();
}

// Values end up in URLs and HTTP headers, so each is limited to the characters it needs.
static bool madeOf(const String &value, size_t maxLength, bool (*allowed)(char))
{
  if (!value.length() || value.length() > maxLength)
    return false;
  for (size_t i = 0; i < value.length(); i++)
    if (!allowed(value[i]))
      return false;
  return true;
}

static bool isDigitChar(char c) { return c >= '0' && c <= '9'; }
static bool isCoordinateChar(char c) { return isDigitChar(c) || c == '.' || c == '-'; }
static bool isTokenChar(char c) { return isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.'; }
static bool isPrintableChar(char c) { return c > ' ' && c < 127; }

static bool numberIn(const String &value, int low, int high, int &out)
{
  if (!madeOf(value, 5, isDigitChar))
    return false;
  int number = value.toInt();
  if (number < low || number > high)
    return false;
  out = number;
  return true;
}

// Applies "key=value" lines written by the phone, one setting per line. Keys that are absent keep
// their value; an invalid value is ignored. Takes effect at once, without a restart.
static void applyConfig(const String &text)
{
  Settings next = cfg;
  int start = 0;
  while (start < (int)text.length())
  {
    int end = text.indexOf('\n', start);
    if (end < 0)
      end = text.length();
    int eq = text.indexOf('=', start);
    if (eq > start && eq < end)
    {
      String key = text.substring(start, eq);
      String value = text.substring(eq + 1, end);
      if (key == "ssid" && value.length() <= 32)
        next.ssid = value;
      else if (key == "pass" && value.length() <= 63)
        next.pass = value;
      else if (key == "atok" && (!value.length() || madeOf(value, 96, isTokenChar)))
        next.alertsToken = value;
      else if (key == "auid" && madeOf(value, 4, isDigitChar))
        next.alertsUid = value;
      else if (key == "lat" && madeOf(value, 10, isCoordinateChar))
        next.lat = value;
      else if (key == "lon" && madeOf(value, 10, isCoordinateChar))
        next.lon = value;
      else if (key == "tz" && madeOf(value, 48, isPrintableChar))
        next.tz = value;
      else if (key == "bri")
        numberIn(value, 5, 100, next.brightness);
      else if (key == "nbri")
        numberIn(value, 5, 100, next.nightBrightness);
      else if (key == "nfrom")
        numberIn(value, 0, 1439, next.nightFrom);
      else if (key == "nto")
        numberIn(value, 0, 1439, next.nightTo);
      else if (key == "rot")
        numberIn(value, 0, 600, next.rotate);
      else if (key == "night" && (value == "0" || value == "1"))
        next.night = value == "1";
    }
    start = end + 1;
  }
  bool wifiChanged = next.ssid != cfg.ssid || next.pass != cfg.pass;
  bool weatherChanged = next.lat != cfg.lat || next.lon != cfg.lon;
  bool alertsChanged = next.alertsToken != cfg.alertsToken || next.alertsUid != cfg.alertsUid;
  bool tzChanged = next.tz != cfg.tz;
  xSemaphoreTake(lock, portMAX_DELAY);
  cfg = next;
  xSemaphoreGive(lock);
  saveSettings();
  Serial.printf("Settings saved (wifi %d, weather %d, alerts %d, tz %d)\n", wifiChanged, weatherChanged, alertsChanged, tzChanged);
  // Done by pollPending(): over Wi-Fi the phone must first get its reply through the old network.
  if (wifiChanged)
    pendingWifiChange = true;
  if (weatherChanged)
  {
    weather.valid = false;
    weatherOkMs = 0;
    weatherTryMs = 0;
    homeDirty = true;
  }
  if (alertsChanged)
    alertFetched = kAlertUnknown;
  if (tzChanged)
  {
    setenv("TZ", cfg.tz.c_str(), 1);
    tzset();
    clockState.sec = -1;
  }
}

// ---------- phone protocol ----------
//
// The phone app talks to the device in "key=value" lines, over one of two transports:
//
// * Wi-Fi, the normal one: a small HTTP server on port 80. Every request must carry the device key
//   in an X-Key header. GET /status, GET and POST /config, POST /command, GET /scan.
// * Bluetooth, only for setup: opened with a long press of the button (or by itself when no
//   network is saved), because that is the only way in before the device is on Wi-Fi - and where
//   the phone learns the key. Bluetooth and Wi-Fi share the radio, which then has to duty-cycle and
//   makes the backlight flicker, so Bluetooth is shut down again as soon as setup is over. One GATT
//   service with config (read, write), command (write), status (read, notify: the notification is
//   only a nudge to read the full value) and scan (read).
//
// config:  settings; reads never return the password or the token, only *_set flags.
// command: "screen=N", "bri=N" (try a brightness without saving), "scan", "reboot", "exit" (leave
//          Bluetooth setup), "update=<sha256>,<url>" (see runUpdate).
// status:  live state. scan: Wi-Fi networks found by the last "scan": ssid \t rssi \t secured.

static NimBLECharacteristic *bleConfig = nullptr;
static NimBLECharacteristic *bleStatus = nullptr;
static NimBLECharacteristic *bleScan = nullptr;
static volatile bool bleConnected = false;
// Written by the NimBLE task under `lock`, consumed by pollBle() on the main loop.
static std::string blePendingConfig, blePendingCommand;
static uint32_t configIdleMark = 0;
static bool wifiScanning = false;
static uint8_t scanSeq = 0;
static String scanResult;
// Work a command asks for that has to wait until its reply has gone out.
static bool pendingReboot = false;
static String pendingUpdateSha, pendingUpdateUrl;

class BleServerEvents : public NimBLEServerCallbacks
{
  void onConnect(NimBLEServer *) override { bleConnected = true; }
  void onDisconnect(NimBLEServer *) override { bleConnected = false; }
};

class BleWriteEvents : public NimBLECharacteristicCallbacks
{
public:
  explicit BleWriteEvents(std::string &target) : target(target) {}

private:
  void onWrite(NimBLECharacteristic *characteristic) override
  {
    std::string value = characteristic->getValue();
    xSemaphoreTake(lock, portMAX_DELAY);
    target += value + "\n";
    xSemaphoreGive(lock);
  }
  std::string &target;
};

static BleServerEvents bleServerEvents;
static BleWriteEvents bleConfigEvents(blePendingConfig);
static BleWriteEvents bleCommandEvents(blePendingCommand);

static void setBleValue(NimBLECharacteristic *characteristic, const String &text)
{
  characteristic->setValue((const uint8_t *)text.c_str(), text.length());
}

// `withKey` is for Bluetooth setup only: that is where a phone first gets the key.
static String configText(bool withKey)
{
  String text = "ssid=" + cfg.ssid;
  text += String("\npass_set=") + (cfg.pass.length() ? "1" : "0");
  text += String("\natok_set=") + (cfg.alertsToken.length() ? "1" : "0");
  text += "\nauid=" + cfg.alertsUid;
  text += "\nlat=" + cfg.lat;
  text += "\nlon=" + cfg.lon;
  text += "\ntz=" + cfg.tz;
  text += "\nbri=" + String(cfg.brightness);
  text += String("\nnight=") + (cfg.night ? "1" : "0");
  text += "\nnfrom=" + String(cfg.nightFrom);
  text += "\nnto=" + String(cfg.nightTo);
  text += "\nnbri=" + String(cfg.nightBrightness);
  text += "\nrot=" + String(cfg.rotate);
  if (withKey)
    text += "\nkey=" + deviceKey;
  return text;
}

static String statusText()
{
  bool wifi = WiFi.status() == WL_CONNECTED;
  String text = "fw=" FIRMWARE_VERSION;
  text += String("\nname=") + deviceName;
  text += String("\nwifi=") + (wifi ? "1" : "0");
  if (wifi)
  {
    text += "\nip=" + WiFi.localIP().toString();
    text += "\nrssi=" + String(WiFi.RSSI());
  }
  text += String("\ntime=") + (clockState.valid ? "1" : "0");
  text += String("\nweather=") + (weather.valid ? "1" : "0");
  if (weather.valid)
    text += "\ntemp=" + String(weather.temp);
  // -2: alerts are off (no token), -1: no answer yet, 0..3: see enum Alert.
  text += "\nalert=" + String(cfg.alertsToken.length() ? (int)alert : -2);
  text += String("\npc=") + (pcConnected() ? "1" : "0");
  // 0 clock, 1 telemetry, 2 limits (enum Screen), and the brightness actually on screen.
  text += "\nscreen=" + String((int)screen);
  text += "\nbri=" + String(shownBrightness);
  text += "\nheap=" + String(ESP.getMinFreeHeap());
  text += String("\nscanning=") + (wifiScanning ? "1" : "0");
  text += "\nscan=" + String(scanSeq);
  return text;
}

static void startWifiScan()
{
  if (wifiScanning)
    return;
  // A station that keeps retrying a wrong network makes every scan fail; pause it for the scan.
  if (WiFi.status() != WL_CONNECTED)
    WiFi.disconnect();
  WiFi.scanNetworks(true);
  wifiScanning = true;
}

static void pollWifiScan()
{
  if (!wifiScanning)
    return;
  int count = WiFi.scanComplete();
  if (count == WIFI_SCAN_RUNNING)
    return;
  // Strongest first (the scan is sorted by signal); the value has to fit a 512-byte attribute.
  String text;
  for (int i = 0; i < count; i++)
  {
    String ssid = WiFi.SSID(i);
    if (!ssid.length() || (String("\n") + text).indexOf(String("\n") + ssid + "\t") >= 0)
      continue;
    String row = ssid + "\t" + WiFi.RSSI(i) + "\t" + (WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "0" : "1") + "\n";
    if (text.length() + row.length() > 500)
      break;
    text += row;
  }
  WiFi.scanDelete();
  wifiScanning = false;
  scanSeq++;
  scanResult = text;
  if (bleScan)
    setBleValue(bleScan, text);
  if (WiFi.status() != WL_CONNECTED && cfg.ssid.length())
    WiFi.begin(cfg.ssid.c_str(), cfg.pass.c_str());
}

static void drawBluetoothIcon(int16_t y, uint16_t color)
{
  tft.drawWideLine(kC, y - 15, kC, y + 15, 2.5f, color, kBg);
  tft.drawWideLine(kC, y - 15, kC + 9, y - 7, 2.5f, color, kBg);
  tft.drawWideLine(kC + 9, y - 7, kC - 9, y + 7, 2.5f, color, kBg);
  tft.drawWideLine(kC, y + 15, kC + 9, y + 7, 2.5f, color, kBg);
  tft.drawWideLine(kC + 9, y + 7, kC - 9, y - 7, 2.5f, color, kBg);
}

static void drawConfigScreen()
{
  static int shownPhone = -1, shownWifi = -1;
  int phone = bleConnected ? 1 : 0;
  int wifi = WiFi.status() == WL_CONNECTED ? 1 : 0;
  if (forceRedraw)
  {
    drawArcWrapped(119, 116, kC, 0, 360, kCyan, false);
    drawBluetoothIcon(62, kCyan);
    drawText("НАЛАШТУВАННЯ", kC, 104, kFontTitle, kWhite, 0);
    drawText(deviceName, kC, 130, kFontSmall, kCyan, 0);
    drawText("Кнопка - вихід", kC, 204, kFontSmall, kTick, 0);
  }
  if (forceRedraw || phone != shownPhone)
  {
    tft.fillRect(kC - 95, 146, 190, 20, kBg);
    drawText(phone ? "Телефон підключено" : "Очікую телефон", kC, 156, kFontSmall, phone ? kGreen : kGrey, 0);
    shownPhone = phone;
  }
  if (forceRedraw || wifi != shownWifi)
  {
    tft.fillRect(kC - 90, 168, 180, 20, kBg);
    drawText(wifi ? "Wi-Fi підключено" : "Немає Wi-Fi", kC, 178, kFontSmall, wifi ? kGreen : kOrange, 0);
    shownWifi = wifi;
  }
}

// ---------- firmware update ----------

static void drawUpdateProgress(int percent)
{
  static int shown = -1;
  if (percent == shown)
    return;
  shown = percent;
  drawGauge(119, 9, percent, kCyan);
  drawNumber(String(percent) + "%", kC, 132, 4, kWhite, 90);
}

static void failUpdate(const char *reason)
{
  Serial.printf("Update failed: %s\n", reason);
  Update.abort();
  tft.fillScreen(kBg);
  drawText("ОНОВЛЕННЯ", kC, 100, kFontTitle, kWhite, 0);
  drawText("не вдалося", kC, 130, kFontSmall, kOrange, 0);
  drawText(reason, kC, 152, kFontSmall, kGrey, 0);
  delay(4000);
  ESP.restart();
}

// Downloads a firmware image over Wi-Fi into the spare OTA slot and restarts into it. The phone
// supplies the image's SHA-256, which it got from GitHub over a verified TLS connection; our own
// TLS does not check certificates, so the hash is what makes the image trustworthy. Never returns:
// both success and failure end in a restart.
static void runUpdate(const String &sha, const String &url)
{
  Serial.printf("Updating from %s\n", url.c_str());
  alertPaused = true;
  for (int i = 0; i < 100 && alertBusy; i++)
    delay(100);
  if (configMode)
    NimBLEDevice::deinit(true);
  tft.fillScreen(kBg);
  drawText("ОНОВЛЕННЯ", kC, 96, kFontTitle, kWhite, 0);
  drawText("не вимикайте пристрій", kC, 170, kFontSmall, kGrey, 0);
  drawUpdateProgress(0);
  if (WiFi.status() != WL_CONNECTED)
    failUpdate("немає Wi-Fi");

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(15000);
  if (!http.begin(client, url))
    failUpdate("помилка адреси");
  int status = http.GET();
  int total = http.getSize();
  if (status != 200 || total <= 0)
  {
    Serial.printf("HTTP %d, size %d\n", status, total);
    failUpdate("файл недоступний");
  }
  if (!Update.begin(total))
    failUpdate("замало місця");

  static uint8_t buffer[2048];
  mbedtls_sha256_context hash;
  mbedtls_sha256_init(&hash);
  mbedtls_sha256_starts_ret(&hash, 0);
  WiFiClient *stream = http.getStreamPtr();
  int done = 0;
  uint32_t lastDataMs = millis();
  while (done < total)
  {
    size_t available = stream->available();
    if (!available)
    {
      if (!http.connected() || millis() - lastDataMs > 15000)
        failUpdate("зв'язок перервано");
      delay(2);
      continue;
    }
    int length = stream->readBytes(buffer, min(available, sizeof(buffer)));
    if (length <= 0)
      continue;
    if (Update.write(buffer, length) != (size_t)length)
      failUpdate("помилка запису");
    mbedtls_sha256_update_ret(&hash, buffer, length);
    done += length;
    lastDataMs = millis();
    drawUpdateProgress((int64_t)done * 100 / total);
  }
  http.end();

  uint8_t digest[32];
  mbedtls_sha256_finish_ret(&hash, digest);
  mbedtls_sha256_free(&hash);
  char hex[65];
  for (int i = 0; i < 32; i++)
    snprintf(hex + i * 2, 3, "%02x", digest[i]);
  if (!sha.equalsIgnoreCase(hex))
    failUpdate("файл пошкоджено");
  if (!Update.end(true))
    failUpdate("образ не прийнято");
  Serial.println("Update written, restarting");
  drawText("готово", kC, 170, kFontSmall, kGreen, 200);
  delay(1500);
  ESP.restart();
}

static bool isHexChar(char c) { return isxdigit((unsigned char)c); }

static void stopConfigMode();

// "key=value" or a bare word. Anything slow or final is only noted here and done by pollPending(),
// after the reply to the phone has been sent.
static void runCommand(const String &text)
{
  int eq = text.indexOf('=');
  String name = eq < 0 ? text : text.substring(0, eq);
  int number = eq < 0 ? 0 : text.substring(eq + 1).toInt();
  if (name == "update")
  {
    // update=<sha256 hex>,<url>
    String sha = text.substring(eq + 1, eq + 65);
    String url = text.substring(eq + 66);
    if (text[eq + 65] == ',' && sha.length() == 64 && madeOf(sha, 64, isHexChar) && url.startsWith(UPDATE_URL_PREFIX) &&
        madeOf(url, 300, isPrintableChar))
    {
      pendingUpdateSha = sha;
      pendingUpdateUrl = url;
    }
    else
    {
      Serial.println("Update command rejected");
    }
  }
  else if (name == "scan")
  {
    startWifiScan();
  }
  else if (name == "reboot")
  {
    pendingReboot = true;
  }
  else if (name == "exit")
  {
    stopConfigMode();
  }
  else if (name == "bri")
  {
    // A preview while the slider moves: applied but not stored; a config write makes it permanent.
    cfg.brightness = constrain(number, 5, 100);
  }
  else if (name == "screen" && !booting && messageUntilMs == 0)
  {
    // The PC screens have nothing to show while the PC is away.
    if (number == kHome)
      showScreen(kHome);
    else if ((number == kPc || number == kLimits) && pcConnected())
      showScreen((Screen)number);
  }
}

static void runCommands(const String &lines)
{
  int start = 0;
  while (start < (int)lines.length())
  {
    int end = lines.indexOf('\n', start);
    if (end < 0)
      end = lines.length();
    String command = lines.substring(start, end);
    command.trim();
    if (command.length())
      runCommand(command);
    start = end + 1;
  }
}

static void pollPending()
{  if (pendingWifiChange)
  {
    pendingWifiChange = false;
    delay(200);
    WiFi.disconnect();
    if (cfg.ssid.length())
      WiFi.begin(cfg.ssid.c_str(), cfg.pass.c_str());
  }

  if (pendingReboot)
  {
    delay(300);
    ESP.restart();
  }
  if (pendingUpdateUrl.length())
  {
    delay(300);
    runUpdate(pendingUpdateSha, pendingUpdateUrl);
  }
}

// ---------- Bluetooth setup ----------

static void startConfigMode()
{
  if (configMode)
    return;
  // The radio is shared: the Wi-Fi driver aborts unless modem sleep is on while Bluetooth is.
  WiFi.setSleep(true);
  NimBLEDevice::init(deviceName);
  NimBLEDevice::setMTU(247);
  NimBLEServer *server = NimBLEDevice::createServer();
  server->setCallbacks(&bleServerEvents, false);
  NimBLEService *service = server->createService(kBleService);
  bleConfig = service->createCharacteristic(kBleConfig, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE);
  bleConfig->setCallbacks(&bleConfigEvents);
  service->createCharacteristic(kBleCommand, NIMBLE_PROPERTY::WRITE)->setCallbacks(&bleCommandEvents);
  bleStatus = service->createCharacteristic(kBleStatus, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  bleScan = service->createCharacteristic(kBleScan, NIMBLE_PROPERTY::READ);
  setBleValue(bleConfig, configText(true));
  setBleValue(bleStatus, statusText());
  service->start();
  NimBLEAdvertising *advertising = NimBLEDevice::getAdvertising();
  advertising->addServiceUUID(kBleService);
  advertising->setScanResponse(true);
  advertising->start();
  Serial.printf("Bluetooth setup started as %s\n", deviceName);
  configMode = true;
  configIdleMark = millis() | 1;
  messageUntilMs = 0;
  forceRedraw = true;
  render();
}

static void stopConfigMode()
{
  if (!configMode)
    return;
  NimBLEDevice::deinit(true);
  bleConfig = bleStatus = bleScan = nullptr;
  bleConnected = false;
  configMode = false;
  xSemaphoreTake(lock, portMAX_DELAY);
  blePendingConfig.clear();
  blePendingCommand.clear();
  xSemaphoreGive(lock);
  WiFi.setSleep(false);
  Serial.println("Bluetooth setup stopped");
  if (messageUntilMs == 0)
    showScreen(pcConnected() ? kPc : kHome);
}

static void pollBle()
{
  static uint32_t statusMs = 0;
  static String shownStatus;
  xSemaphoreTake(lock, portMAX_DELAY);
  std::string config, commands;
  config.swap(blePendingConfig);
  commands.swap(blePendingCommand);
  xSemaphoreGive(lock);
  if (!config.empty())
  {
    applyConfig(String(config.c_str()));
    // Also replaces the value the phone just wrote, so the password cannot be read back.
    setBleValue(bleConfig, configText(true));
  }
  if (!commands.empty())
    runCommands(String(commands.c_str()));
  if (!configMode)
    return;
  if (millis() - statusMs >= 1000 || !commands.empty())
  {
    statusMs = millis();
    String text = statusText();
    if (text != shownStatus)
    {
      setBleValue(bleStatus, text);
      if (bleConnected)
        bleStatus->notify();
      shownStatus = text;
    }
    if (messageUntilMs == 0)
      render();
  }
  if (bleConnected)
    configIdleMark = millis() | 1;
  else if (cfg.ssid.length() && since(configIdleMark) > kConfigIdleMs)
    stopConfigMode();
}

// ---------- Wi-Fi control ----------

static WebServer web(80);

static bool authorized()
{
  if (web.header("X-Key") == deviceKey)
    return true;
  web.send(403, "text/plain", "forbidden");
  return false;
}

static void sendText(const String &text) { web.send(200, "text/plain; charset=utf-8", text); }

static void startWeb()
{
  static const char *kHeaders[] = {"X-Key"};
  web.collectHeaders(kHeaders, 1);
  web.on("/status", HTTP_GET, []() {
    if (authorized())
      sendText(statusText());
  });
  web.on("/config", HTTP_GET, []() {
    if (authorized())
      sendText(configText(false));
  });
  web.on("/config", HTTP_POST, []() {
    if (!authorized())
      return;
    applyConfig(web.arg("plain"));
    sendText(configText(false));
  });
  web.on("/command", HTTP_POST, []() {
    if (!authorized())
      return;
    runCommands(web.arg("plain"));
    sendText(statusText());
  });
  web.on("/scan", HTTP_GET, []() {
    if (authorized())
      sendText(scanResult);
  });
  web.begin();
}

// ---------- display behaviour ----------

static int targetBrightness()
{
  struct tm t;
  time_t now = time(nullptr);
  localtime_r(&now, &t);
  if (cfg.night && t.tm_year >= 2024 - 1900 && cfg.nightFrom != cfg.nightTo)
  {
    int minute = t.tm_hour * 60 + t.tm_min;
    // The night usually spans midnight, e.g. 23:00 to 07:00.
    bool inside = cfg.nightFrom < cfg.nightTo ? (minute >= cfg.nightFrom && minute < cfg.nightTo)
                                              : (minute >= cfg.nightFrom || minute < cfg.nightTo);
    if (inside)
      return cfg.nightBrightness;
  }
  return cfg.brightness;
}

// Follows the brightness setting and the night schedule; a change repaints the whole screen.
static void pollBrightness()
{
  int target = constrain(targetBrightness(), 5, 100);
  if (target == shownBrightness)
    return;
  setPalette(target);
  if (!booting && messageUntilMs == 0)
  {
    forceRedraw = true;
    render();
  }
}

// With the PC online, optionally alternates between telemetry and limits.
static void pollRotate()
{
  if (cfg.rotate <= 0 || screen == kHome || messageUntilMs != 0 || !pcConnected())
    return;
  if (since(screenSinceMs) >= (uint32_t)cfg.rotate * 1000)
    showScreen(screen == kPc ? kLimits : kPc);
}

// ---------- inputs ----------

// Line format: key=value;key=value
static void handleLine(const String &text)
{
  int start = 0;
  while (start < (int)text.length())
  {
    int end = text.indexOf(';', start);
    if (end < 0)
      end = text.length();
    int eq = text.indexOf('=', start);
    if (eq > start && eq < end)
    {
      String key = text.substring(start, eq);
      String value = text.substring(eq + 1, end);
      if (key == "cpu")
        pc.cpu = value.toInt();
      else if (key == "ram")
        pc.ram = value.toInt();
      else if (key == "gpu")
        pc.gpu = value.toInt();
      else if (key == "gput")
        pc.gpuTemp = value.toInt();
      else if (key == "down")
        pc.down = value;
      else if (key == "up")
        pc.up = value;
      else if (key == "l5")
        pc.session = value.toInt();
      else if (key == "l5r")
        pc.sessionReset = value.toInt();
      else if (key == "lw")
        pc.week = value.toInt();
      else if (key == "lwr")
        pc.weekReset = value.toInt();
      else if (key == "lf")
        pc.model = value.toInt();
      else if (key == "lfr")
        pc.modelReset = value.toInt();
    }
    start = end + 1;
  }
  bool wasConnected = pcConnected();
  lastPcMs = millis() | 1;
  // The PC coming online switches to the PC screen by itself; the button still toggles it.
  if (!wasConnected && messageUntilMs == 0)
    showScreen(kPc);
  else if (screen != kHome)
    render();
}

static void pollSerial()
{
  while (Serial.available())
  {
    char c = Serial.read();
    if (c == '\n')
    {
      handleLine(line);
      line = "";
    }
    else if (c != '\r' && line.length() < 300)
    {
      line += c;
    }
  }
}

static void pollWifi()
{
  static bool listening = false;
  if (WiFi.status() != WL_CONNECTED)
  {
    listening = false;
    return;
  }
  if (!listening)
  {
    udp.begin(kUdpPort);
    listening = true;
    Serial.print("WiFi connected, IP ");
    Serial.println(WiFi.localIP());
  }
  int size = udp.parsePacket();
  if (size <= 0)
    return;
  char buffer[301];
  int length = udp.read(buffer, sizeof(buffer) - 1);
  if (length <= 0)
    return;
  buffer[length] = 0;
  String text(buffer);
  text.trim();
  // The phone app looking for the device after its address changed; not PC data.
  if (text == "pcmon?")
  {
    udp.beginPacket(udp.remoteIP(), udp.remotePort());
    udp.print(String("pcmon=") + deviceName);
    udp.endPacket();
    return;
  }
  handleLine(text);
}

static bool readClock(struct tm &t)
{
  time_t now = time(nullptr);
  localtime_r(&now, &t);
  return t.tm_year >= 2024 - 1900;
}

static void pollClock()
{
  struct tm t;
  if (!readClock(t) || t.tm_sec == clockState.sec)
    return;
  char buffer[32];
  snprintf(buffer, sizeof(buffer), "%02d:%02d", t.tm_hour, t.tm_min);
  clockState.timeText = buffer;
  snprintf(buffer, sizeof(buffer), "%s %d %s", kDays[t.tm_wday], t.tm_mday, kMonths[t.tm_mon]);
  clockState.dateText = buffer;
  clockState.sec = t.tm_sec;
  clockState.valid = true;
  if (screen == kHome)
    render();
}

static void pollButton()
{
  static bool wasPressed = false, longFired = false;
  static uint32_t changedMs = 0;
  bool pressed = digitalRead(kButtonPin) == LOW;
  digitalWrite(kLedPin, pressed ? HIGH : LOW);
  // Holding the button opens Bluetooth setup from any screen.
  if (pressed && wasPressed && !longFired && millis() - changedMs >= kLongPressMs)
  {
    longFired = true;
    booting = false;
    startConfigMode();
    return;
  }
  if (pressed == wasPressed || millis() - changedMs < 40)
    return;
  wasPressed = pressed;
  changedMs = millis();
  if (pressed)
  {
    longFired = false;
    return;
  }
  // A short press acts on release, so that it can be told apart from a long one.
  if (longFired)
    return;
  if (configMode)
  {
    stopConfigMode();
    return;
  }
  if (messageUntilMs != 0)
    return;
  if (booting)
  {
    booting = false;
    showScreen(kHome);
  }
  else if (pcConnected())
  {
    // With the PC online the button flips between its two screens: telemetry and Claude limits.
    showScreen(screen == kPc ? kLimits : kPc);
  }
  else
  {
    showNoConnection();
  }
}

static void pollMessage()
{
  if (messageUntilMs != 0 && (int32_t)(millis() - messageUntilMs) >= 0)
  {
    messageUntilMs = 0;
    showScreen(pcConnected() ? kPc : kHome);
  }
  // The PC going offline (powered down or unplugged) falls back to the clock.
  if (messageUntilMs == 0 && screen != kHome && !pcConnected())
  {
    pc = PcStats();
    showScreen(kHome);
  }
}

// Boot screen: spinner until the clock is synced and the first weather report is loaded.
static void pollBoot()
{
  static const int16_t kY = 100, kR = 46, kIr = 38, kStep = 12, kLength = 84;
  static uint32_t frameMs = 0;
  static int16_t head = -1;
  struct tm t;
  bool ready = readClock(t);
  if (ready && WiFi.status() == WL_CONNECTED && weatherTryMs == 0)
    pollWeather();
  if (ready || millis() > kBootTimeoutMs)
  {
    booting = false;
    // PC data already waiting: skip drawing the clock, the first line switches to the PC screen.
    // If it turns out to be noise, the next clock tick draws the home screen.
    if (Serial.available())
    {
      screen = kHome;
      forceRedraw = true;
    }
    else
    {
      showScreen(kHome);
    }
    return;
  }
  if (millis() - frameMs < 33)
    return;
  frameMs = millis();
  if (head < 0)
  {
    tft.fillScreen(kBg);
    drawArcWrapped(kR, kIr, kY, 0, 360, kTrack, false);
    drawMonitorIcon(kC, kY, kGrey);
    drawText("Завантаження", kC, 170, kFontSmall, kGrey, 0);
    head = kLength;
  }
  int16_t tail = (head - kLength + 360) % 360;
  drawArcWrapped(kR, kIr, kY, tail, tail + kStep, kTrack, false);
  drawArcWrapped(kR, kIr, kY, head, head + kStep, kCyan, false);
  head = (head + kStep) % 360;
}

void setup()
{
  Serial.begin(115200);
  pinMode(kButtonPin, INPUT_PULLUP);
  pinMode(kLedPin, OUTPUT);
  tft.init();
  tft.setRotation(0);
  tft.fillScreen(kBg);
  lock = xSemaphoreCreateMutex();
  loadSettings();
  setPalette(cfg.brightness);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  uint8_t mac[6];
  WiFi.macAddress(mac);
  snprintf(deviceName, sizeof(deviceName), "PC-Monitor-%02X%02X", mac[4], mac[5]);
  if (cfg.ssid.length())
    WiFi.begin(cfg.ssid.c_str(), cfg.pass.c_str());
  // Modem sleep makes the radio pulse the 3.3 V rail, which shows as backlight flicker.
  WiFi.setSleep(false);
  startWeb();
  configTzTime(cfg.tz.c_str(), "pool.ntp.org", "time.google.com");
  xTaskCreatePinnedToCore(alertTask, "alerts", 12288, nullptr, 1, nullptr, 0);
  // Nothing to connect to yet: go straight to Bluetooth setup.
  if (!cfg.ssid.length())
  {
    booting = false;
    startConfigMode();
  }
}

void loop()
{
  pollButton();
  if (configMode)
    pollBle();
  web.handleClient();
  pollWifiScan();
  pollPending();
  if (booting)
  {
    pollBoot();
    return;
  }
  pollSerial();
  pollWifi();
  pollMessage();
  pollClock();
  pollWeather();
  pollAlerts();
  pollBrightness();
  pollRotate();
  if (screen == kHome && homeDirty)
    render();
}