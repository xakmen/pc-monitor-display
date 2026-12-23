#include <Arduino.h>
#include <HTTPClient.h>
#include <TFT_eSPI.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WiFiUdp.h>
#include <time.h>

#include "fonts_uk.h"
#include "wifi_config.h"

#ifndef WEATHER_LATITUDE
#define WEATHER_LATITUDE "50.45"
#define WEATHER_LONGITUDE "30.52"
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

enum Screen : uint8_t
{
  kHome,
  kPc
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

struct PcStats
{
  int cpu = -1;
  String down, up;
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
static const uint8_t kHistorySize = 24;
static uint8_t cpuHistory[kHistorySize];
static uint8_t cpuHistoryCount = 0;
static bool historyDirty = false;

static bool pcConnected() { return lastPcMs != 0 && millis() - lastPcMs < kPcTimeoutMs; }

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
  uint32_t now = millis();
  bool due = weatherOkMs == 0 || now - weatherOkMs > kWeatherIntervalMs;
  if (!due || (weatherTryMs != 0 && now - weatherTryMs < kWeatherRetryMs))
    return;
  weatherTryMs = now | 1;
  if (fetchWeather())
  {
    weatherOkMs = millis() | 1;
    homeDirty = true;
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
    drawArcWrapped(119, 114, kC, 180, 180 + sec * 6, kYellow, false);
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
      drawText(weatherText(weather.code), kC, 186, kFontSmall, kGrey, 0);
    }
    homeDirty = false;
  }
}

static void drawSpeed(const String &text, int16_t y, uint16_t color, bool down)
{
  tft.fillRect(kC - 70, y - 10, 140, 20, kBg);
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

static void drawCpuHistory()
{
  static const int16_t kBarWidth = 4, kPitch = 5, kHeight = 24, kBase = 146;
  int16_t left = kC - kHistorySize * kPitch / 2;
  tft.fillRect(left, kBase - kHeight, kHistorySize * kPitch, kHeight + 1, kBg);
  for (uint8_t i = 0; i < kHistorySize; i++)
  {
    int16_t x = left + i * kPitch;
    int8_t sample = i - (kHistorySize - cpuHistoryCount);
    if (sample < 0)
    {
      tft.fillRect(x, kBase - 1, kBarWidth, 2, kTrack);
      continue;
    }
    int16_t h = max(2, cpuHistory[sample] * kHeight / 100);
    tft.fillRect(x, kBase + 1 - h, kBarWidth, h, loadColor(cpuHistory[sample]));
  }
}

static void drawPcScreen()
{
  static int shownCpu = -2;
  static String shownDown, shownUp;
  if (forceRedraw)
    drawNumber("CPU", kC, 40, 4, kGrey, 0);
  if (forceRedraw || pc.cpu != shownCpu)
  {
    drawGauge(119, 10, max(pc.cpu, 0), loadColor(pc.cpu));
    String number = pc.cpu < 0 ? String("--") : String(pc.cpu);
    tft.fillRect(kC - 90, 58, 180, 50, kBg);
    drawNumber(number, kC - 8, 82, 6, TFT_WHITE, 0);
    drawNumber("%", kC + tft.textWidth(number, 6) / 2 + 8, 92, 4, kGrey, 0);
    shownCpu = pc.cpu;
  }
  if (forceRedraw || historyDirty)
  {
    drawCpuHistory();
    historyDirty = false;
  }
  if (forceRedraw || pc.down != shownDown)
  {
    drawSpeed(pc.down, 166, kGreen, true);
    shownDown = pc.down;
  }
  if (forceRedraw || pc.up != shownUp)
  {
    drawSpeed(pc.up, 188, kCyan, false);
    shownUp = pc.up;
  }
}

static void render()
{
  if (booting || messageUntilMs != 0)
    return;
  if (forceRedraw)
    tft.fillScreen(kBg);
  if (screen == kHome)
    drawHomeScreen();
  else
    drawPcScreen();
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
      {
        pc.cpu = value.toInt();
        if (cpuHistoryCount == kHistorySize)
          memmove(cpuHistory, cpuHistory + 1, kHistorySize - 1);
        else
          cpuHistoryCount++;
        cpuHistory[cpuHistoryCount - 1] = constrain(pc.cpu, 0, 100);
        historyDirty = true;
      }
      else if (key == "down")
        pc.down = value;
      else if (key == "up")
        pc.up = value;
    }
    start = end + 1;
  }
  lastPcMs = millis() | 1;
  if (screen == kPc)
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
  else if (screen == kPc)
  {
    showScreen(kHome);
  }
  else if (pcConnected())
  {
    showScreen(kPc);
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
    showScreen(kHome);
  }
  if (messageUntilMs == 0 && screen == kPc && !pcConnected())
    showNoConnection();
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
    showScreen(kHome);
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
  if (screen == kHome && homeDirty)
    render();
}