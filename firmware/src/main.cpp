#include <Arduino.h>
#include <HTTPClient.h>
#include <TFT_eSPI.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WiFiUdp.h>
#include <time.h>

#include "fonts_limits.h"
#include "fonts_uk.h"
#include "wifi_config.h"

#ifndef WEATHER_LATITUDE
#define WEATHER_LATITUDE "50.45"
#define WEATHER_LONGITUDE "30.52"
#endif
#ifndef ALERTS_REGION_UID
#define ALERTS_REGION_UID "31"
#endif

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
// POSIX TZ string for Kyiv (EET/EEST with automatic daylight saving).
static const char *kTimezone = "EET-2EEST,M3.5.0/3,M10.5.0/4";
static const char *kDays[] = {"НД", "ПН", "ВТ", "СР", "ЧТ", "ПТ", "СБ"};
static const char *kMonths[] = {"СІЧ", "ЛЮТ", "БЕР", "КВІ", "ТРА", "ЧЕР", "ЛИП", "СЕР", "ВЕР", "ЖОВ", "ЛИС", "ГРУ"};

static const uint16_t kBg = TFT_BLACK;
static const uint16_t kTrack = 0x2945;
static const uint16_t kTick = 0x4A69;
static const uint16_t kGrey = 0x8C92;
static const uint16_t kCloud = 0xC638;
static const uint16_t kGreen = 0x3E8F;
static const uint16_t kOrange = 0xFD05;
static const uint16_t kRed = 0xF22E;
static const uint16_t kCyan = 0x3DFF;
static const uint16_t kYellow = 0xFE8E;
static const uint16_t kViolet = 0xB3FF;
static const uint16_t kClay = 0xDBAA;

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

static PcStats pc;
static Weather weather;
static ClockState clockState;
static Screen screen = kHome;
static bool booting = true;
static bool forceRedraw = true;
static bool homeDirty = false;
static uint32_t lastPcMs = 0;
static uint32_t messageUntilMs = 0;
static uint32_t weatherOkMs = 0;
static uint32_t weatherTryMs = 0;
static String line;
// Written by the alerts task on the other core, read by the main loop.
static volatile int8_t alertFetched = kAlertUnknown;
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
      tft.fillCircle(x + i * 9, y + 11 + (i == 0 ? 4 : 0), 2, TFT_WHITE);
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
  String url = String("https://api.open-meteo.com/v1/forecast?latitude=") + WEATHER_LATITUDE +
               "&longitude=" + WEATHER_LONGITUDE + "&current=temperature_2m,weather_code";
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

#ifdef ALERTS_TOKEN
// Runs on its own task so the TLS request never stalls the clock or the PC gauges.
static void alertTask(void *)
{
  uint32_t okMs = 0;
  for (;;)
  {
    if (WiFi.status() == WL_CONNECTED)
    {
      WiFiClientSecure client;
      client.setInsecure();
      HTTPClient http;
      http.setTimeout(6000);
      int status = -1;
      String body;
      if (http.begin(client, "https://api.alerts.in.ua/v2/iot/active_air_raid_alerts/" ALERTS_REGION_UID ".json"))
      {
        http.addHeader("Authorization", "Bearer " ALERTS_TOKEN);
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
    }
    if (okMs != 0 && since(okMs) > kAlertStaleMs)
    {
      alertFetched = kAlertUnknown;
      okMs = 0;
    }
    vTaskDelay(pdMS_TO_TICKS(kAlertIntervalMs));
  }
}
#endif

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
    drawNumber(clockState.valid ? clockState.timeText : String("--:--"), kC, 94, 6, TFT_WHITE, 170);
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
      tft.setTextColor(TFT_WHITE, kBg);
      tft.setTextPadding(0);
      tft.drawString(number, x + 56, 152, 4);
      tft.drawCircle(x + 56 + numberWidth + 5, 144, 3, TFT_WHITE);
      tft.drawCircle(x + 56 + numberWidth + 5, 144, 2, TFT_WHITE);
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
  tft.setTextColor(TFT_WHITE, kBg);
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
  drawLabel(value < 0 ? String("-") : String(value) + "%", x, 174, kFontValue, TFT_WHITE, ML_DATUM);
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
    drawLabel(number, x, 90, kFontBig, TFT_WHITE, ML_DATUM);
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

static void render()
{
  if (booting || messageUntilMs != 0)
    return;
  if (forceRedraw)
    tft.fillScreen(kBg);
  if (screen == kHome)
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
  drawText(alarm ? "ПОВІТРЯНА" : "ВІДБІЙ", kC, 138, kFontTitle, TFT_WHITE, 0);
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
  static bool wasPressed = false;
  static uint32_t changedMs = 0;
  bool pressed = digitalRead(kButtonPin) == LOW;
  digitalWrite(kLedPin, pressed ? HIGH : LOW);
  if (pressed == wasPressed || millis() - changedMs < 40)
    return;
  wasPressed = pressed;
  changedMs = millis();
  if (!pressed || messageUntilMs != 0)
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
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  WiFi.setSleep(false);
  configTzTime(kTimezone, "pool.ntp.org", "time.google.com");
#ifdef ALERTS_TOKEN
  xTaskCreatePinnedToCore(alertTask, "alerts", 12288, nullptr, 1, nullptr, 0);
#endif
}

void loop()
{
  pollButton();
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
  if (screen == kHome && homeDirty)
    render();
}