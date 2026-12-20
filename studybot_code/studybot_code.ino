#include "Arduino_GFX_Library.h"
#include "StudyBotInput.h"
#include "StudyBotFace.h"
#include "StudyBotPower.h"
#include "StudyBotRecording.h"
#include "StudyBotTimerAssets.h"
#include "TouchDrvCST.hpp"
#include <ESP_I2S.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <SD.h>
#include <SPI.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Wire.h>
#include <cJSON.h>
#include <esp_system.h>
#include <vector>

#include "secrets.h"

#define LCD_SDIO0 4
#define LCD_SDIO1 5
#define LCD_SDIO2 6
#define LCD_SDIO3 7
#define LCD_SCLK 38
#define LCD_CS 12
#define LCD_RESET 39
#define LCD_WIDTH 466
#define LCD_HEIGHT 466

#define SCREEN_ROTATION 1

#define IIC_SDA 15
#define IIC_SCL 14
#define TP_INT 11
#define TP_RESET 40

#define I2S_MIC_BCLK 9
#define I2S_MIC_WS 45
#define I2S_MIC_DIN 10
#define I2S_MIC_MCLK 42
#define ES7210_I2C_ADDR 0x40

#define SPK_ENABLE_PIN 46

#define SD_MOSI 1
#define SD_SCK 2
#define SD_MISO 3
#define SD_CS 41

#define REC_BUTTON_PIN 0

const char *WIFI_SSID = SECRET_WIFI_SSID;
const char *WIFI_PASSWORD = SECRET_WIFI_PASSWORD;

#define EYE_RADIUS 78
#define EYE_OFFSET_X 100
#define EYE_CENTER_Y 225

#define BLINK_OPENNESS 8
#define IDLE_OPENNESS 60
#define SQUINT_OPENNESS 24
#define WIDE_OPENNESS 120

const uint16_t BG_COLOR = RGB565_BLACK;
uint16_t eyeColor = RGB565_WHITE;

const uint16_t SLEEPY_EYE_COLOR = RGB565(205, 205, 215);
const uint16_t ANGRY_EYE_FILL = RGB565(250, 195, 35);
const uint16_t ANGRY_EYE_BORDER = RGB565(195, 120, 15);
const uint16_t URGENT_EYE_COLOR = RGB565(70, 180, 255);

const unsigned long REACTION_DURATION_MS = 1600;

Arduino_DataBus *bus =
    new Arduino_ESP32QSPI(LCD_CS, LCD_SCLK, LCD_SDIO0, LCD_SDIO1, LCD_SDIO2, LCD_SDIO3);

Arduino_CO5300 *gfx = new Arduino_CO5300(bus, LCD_RESET, 0, LCD_WIDTH, LCD_HEIGHT, 6, 0, 0, 0);

Arduino_Canvas *canvas = new Arduino_Canvas(LCD_WIDTH, LCD_HEIGHT, gfx);
uint16_t *faceTransfer = nullptr;

TouchDrvCST92xx touch;
bool touchReady = false;

I2SClass micI2S;

SPIClass sdSPI(HSPI);

unsigned long nextBlinkAt = 0;
bool isReacting = false;
unsigned long reactionStartMs = 0;
bool isBlinking = false;
unsigned long blinkStartMs = 0, lastBlinkDrawMs = 0;
StudyBotInput::TouchTracker touchTracker;
StudyBotInput::DoubleTap faceDoubleTap, timerDoubleTap;

WebServer server(80);
unsigned long lastWifiCheckAt = 0;

// "sleepy" remains the wire value for 1-2 tasks; its face is now awake.
enum EyeMode { MODE_RELAXED, MODE_SLEEPY, MODE_ANGRY, MODE_URGENT };
EyeMode currentMode = MODE_RELAXED;

enum UiPage { UI_FACE, UI_APPS, UI_RECORD, UI_PLANNER, UI_DETAIL, UI_LOCAL_TIMER };
UiPage uiPage = UI_FACE;
struct PlannerItem {
  String subject, title, date, notes;
  bool exam;
};
std::vector<PlannerItem> plannerItems;
int plannerPage = 0, plannerDetailIndex = -1, detailPage = 0;
bool plannerEverLoaded = false, plannerOnline = false;
volatile int plannerHttpStatus = 0;
volatile unsigned long plannerLastOkMs = 0;
bool recordAppError = false;
bool timerIsLocal = false, timerPaused = false, timerMenuOpen = false;
enum class TimerCommand { None, Pause, Resume, Stop };
int localTimerMinutes = 25;
String timerSessionId;
void drawCurrentApp();
void drawLocalTimerSetup();
void handleAppTap(int16_t x, int16_t y);
void openApps();
void appBack();
void appUiTick();
bool queueCloudTimerCommand(TimerCommand action, const String &sessionId);
bool timerCommandPending();
void loadPlannerJson(const String &body, bool save);
bool timerActive = false;
unsigned long timerRemainingMs = 0;
long timerTotalSec = 0;

String timerLabel = "FOCUS";
unsigned long timerLastTickMs = 0;
int lastDrawnTimerSec = -1;
int lastDrawnTimerPhase = -1;
unsigned long lastTimerDrawMs = 0;

const uint16_t TIMER_ARC_COLOR = RGB565(245, 158, 35);
const uint16_t TIMER_TRACK_COLOR = RGB565(38, 36, 33);
const uint16_t TIMER_TEXT_COLOR = RGB565_WHITE;
const uint16_t TIMER_DIM_COLOR = RGB565(150, 145, 138);

void drawTimerScreen(float remainingF = -1.0f);
void refreshFace();
void scheduleNextBlink();
void drawControlCenter();
void timerText(const char *text, int centerX, int baseline, const TimerGlyph *glyphs,
               size_t count, uint16_t color, int maxWidth, bool centered);

bool applyEyeMode(const String &value);
void applyTimerState(unsigned long remainingMs, long total, const String &label, bool paused);
void appButton(int left, int top, int width, const char *label, uint16_t bg, uint16_t fg);
void applyTimerStop();

const char *modeName(EyeMode m) {
  switch (m) {
  case MODE_SLEEPY:
    return "sleepy";
  case MODE_ANGRY:
    return "angry";
  case MODE_URGENT:
    return "urgent";
  default:
    return "relaxed";
  }
}

const char *modeDisplayName(EyeMode mode) {
  switch (mode) {
  case MODE_SLEEPY:
    return "Awake";
  case MODE_ANGRY:
    return "Exhausted";
  case MODE_URGENT:
    return "Overwhelmed";
  default:
    return "Relaxed";
  }
}

unsigned long timerMillisecondsLeft(unsigned long now) {
  unsigned long elapsed = timerPaused ? 0 : now - timerLastTickMs;
  return elapsed >= timerRemainingMs ? 0 : timerRemainingMs - elapsed;
}

uint16_t colorForMode(EyeMode m) {
  switch (m) {
  case MODE_SLEEPY:
    return RGB565(248, 252, 248);
  case MODE_ANGRY:
    return RGB565(0, 220, 60);
  case MODE_URGENT:
    return RGB565(252, 120, 0);
  default:
    return RGB565(248, 252, 248);
  }
}

bool inControlCenter = false;
uint8_t brightnessLevel = 2;
uint8_t brightnessPercent = 100;
bool wifiEnabled = true;
bool brightnessDragging = false;
bool controlSyncPending = false, controlSyncFailed = false;
unsigned long controlSyncRequestedAt = 0;
StudyBotPower::State batteryState;
unsigned long lastBatteryReadMs = 0;
void drawBatteryStatus();
bool isSynced = false;
TaskHandle_t syncTaskHandle = nullptr;

const char *MDNS_HOSTNAME = "studybot";
const char *API_KEY = SECRET_API_KEY;
bool mdnsStarted = false;
unsigned long wifiReconnectCount = 0;

#define ES7210_RESET_REG00 0x00
#define ES7210_CLOCK_OFF_REG01 0x01
#define ES7210_MAINCLK_REG02 0x02
#define ES7210_LRCK_DIVH_REG04 0x04
#define ES7210_LRCK_DIVL_REG05 0x05
#define ES7210_POWER_DOWN_REG06 0x06
#define ES7210_OSR_REG07 0x07
#define ES7210_MODE_CONFIG_REG08 0x08
#define ES7210_TIME_CONTROL0_REG09 0x09
#define ES7210_TIME_CONTROL1_REG0A 0x0A
#define ES7210_SDP_INTERFACE1_REG11 0x11
#define ES7210_SDP_INTERFACE2_REG12 0x12
#define ES7210_ADC34_HPF2_REG20 0x20
#define ES7210_ADC34_HPF1_REG21 0x21
#define ES7210_ADC12_HPF1_REG22 0x22
#define ES7210_ADC12_HPF2_REG23 0x23
#define ES7210_ANALOG_REG40 0x40
#define ES7210_MIC12_BIAS_REG41 0x41
#define ES7210_MIC34_BIAS_REG42 0x42
#define ES7210_MIC1_GAIN_REG43 0x43
#define ES7210_MIC2_GAIN_REG44 0x44
#define ES7210_MIC1_POWER_REG47 0x47
#define ES7210_MIC2_POWER_REG48 0x48
#define ES7210_MIC3_POWER_REG49 0x49
#define ES7210_MIC4_POWER_REG4A 0x4A
#define ES7210_MIC12_POWER_REG4B 0x4B
#define ES7210_MIC34_POWER_REG4C 0x4C

bool es7210WriteReg(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(ES7210_I2C_ADDR);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

bool es7210ReadReg(uint8_t reg, uint8_t *val) {
  Wire.beginTransmission(ES7210_I2C_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0)
    return false;
  if (Wire.requestFrom((int)ES7210_I2C_ADDR, 1) != 1)
    return false;
  *val = Wire.read();
  return true;
}

bool es7210UpdateRegBits(uint8_t reg, uint8_t mask, uint8_t data) {
  uint8_t regv;
  if (!es7210ReadReg(reg, &regv))
    return false;
  regv = (regv & ~mask) | (mask & data);
  return es7210WriteReg(reg, regv);
}

bool es7210Init() {
  bool ok = true;
  ok &= es7210WriteReg(ES7210_RESET_REG00, 0xFF);
  ok &= es7210WriteReg(ES7210_RESET_REG00, 0x32);
  ok &= es7210WriteReg(ES7210_CLOCK_OFF_REG01, 0x3F);

  ok &= es7210WriteReg(ES7210_TIME_CONTROL0_REG09, 0x30);
  ok &= es7210WriteReg(ES7210_TIME_CONTROL1_REG0A, 0x30);

  ok &= es7210WriteReg(ES7210_ADC12_HPF2_REG23, 0x2A);
  ok &= es7210WriteReg(ES7210_ADC12_HPF1_REG22, 0x0A);
  ok &= es7210WriteReg(ES7210_ADC34_HPF2_REG20, 0x0A);
  ok &= es7210WriteReg(ES7210_ADC34_HPF1_REG21, 0x2A);

  ok &= es7210UpdateRegBits(ES7210_MODE_CONFIG_REG08, 0x01, 0x00);

  ok &= es7210WriteReg(ES7210_ANALOG_REG40, 0xC3);
  ok &= es7210WriteReg(ES7210_MIC12_BIAS_REG41, 0x70);
  ok &= es7210WriteReg(ES7210_MIC34_BIAS_REG42, 0x70);

  ok &= es7210WriteReg(ES7210_SDP_INTERFACE1_REG11, 0x60);
  ok &= es7210WriteReg(ES7210_SDP_INTERFACE2_REG12, 0x00);

  ok &= es7210WriteReg(ES7210_MAINCLK_REG02, 0xC1);
  ok &= es7210WriteReg(ES7210_OSR_REG07, 0x20);
  ok &= es7210WriteReg(ES7210_LRCK_DIVH_REG04, 0x01);
  ok &= es7210WriteReg(ES7210_LRCK_DIVL_REG05, 0x00);

  const uint8_t gainReg = 0x08;
  ok &= es7210UpdateRegBits(ES7210_CLOCK_OFF_REG01, 0x0B, 0x00);
  ok &= es7210WriteReg(ES7210_MIC12_POWER_REG4B, 0x00);
  ok &= es7210UpdateRegBits(ES7210_MIC1_GAIN_REG43, 0x10, 0x10);
  ok &= es7210UpdateRegBits(ES7210_MIC1_GAIN_REG43, 0x0F, gainReg);
  ok &= es7210UpdateRegBits(ES7210_MIC2_GAIN_REG44, 0x10, 0x10);
  ok &= es7210UpdateRegBits(ES7210_MIC2_GAIN_REG44, 0x0F, gainReg);

  ok &= es7210WriteReg(ES7210_MIC1_POWER_REG47, 0x08);
  ok &= es7210WriteReg(ES7210_MIC2_POWER_REG48, 0x08);
  ok &= es7210WriteReg(ES7210_MIC3_POWER_REG49, 0x08);
  ok &= es7210WriteReg(ES7210_MIC4_POWER_REG4A, 0x08);

  ok &= es7210WriteReg(ES7210_POWER_DOWN_REG06, 0x04);

  ok &= es7210WriteReg(ES7210_MIC12_POWER_REG4B, 0x0F);
  ok &= es7210WriteReg(ES7210_MIC34_POWER_REG4C, 0x0F);

  ok &= es7210WriteReg(ES7210_RESET_REG00, 0x71);
  ok &= es7210WriteReg(ES7210_RESET_REG00, 0x41);

  return ok;
}

const uint32_t REC_SAMPLE_RATE = 16000;
const uint16_t REC_BITS_PER_SAMPLE = 16;
const uint16_t REC_CHANNELS = 1;

Preferences prefs;

bool audioHardwareReady = false;
volatile bool isRecording = false;
File recordingFile;
String currentRecordingPath;
uint32_t recordingBytesWritten = 0;
unsigned long recordingStartMs = 0;
unsigned long lastRecordingCheckpointMs = 0;
const char *lastRecordingStopSource = "none";
using StudyBotRecording::patchWavHeaderSizes;

void writeWavHeaderPlaceholder(File &f) {

  uint8_t header[44] = {0};
  memcpy(header + 0, "RIFF", 4);
  memcpy(header + 8, "WAVE", 4);
  memcpy(header + 12, "fmt ", 4);
  uint32_t fmtChunkSize = 16;
  memcpy(header + 16, &fmtChunkSize, 4);
  uint16_t audioFormat = 1;
  memcpy(header + 20, &audioFormat, 2);
  memcpy(header + 22, &REC_CHANNELS, 2);
  memcpy(header + 24, &REC_SAMPLE_RATE, 4);
  uint32_t byteRate = REC_SAMPLE_RATE * REC_CHANNELS * (REC_BITS_PER_SAMPLE / 8);
  memcpy(header + 28, &byteRate, 4);
  uint16_t blockAlign = REC_CHANNELS * (REC_BITS_PER_SAMPLE / 8);
  memcpy(header + 32, &blockAlign, 2);
  memcpy(header + 34, &REC_BITS_PER_SAMPLE, 2);
  memcpy(header + 36, "data", 4);
  f.write(header, 44);
}

bool initAudioHardware() {
  bool codecOk = es7210Init();
  if (!codecOk) {
    Serial.println("ES7210 init failed -- check I2C wiring/address (expect 0x40).");
  }

  micI2S.setPins(I2S_MIC_BCLK, I2S_MIC_WS, -1, I2S_MIC_DIN, I2S_MIC_MCLK);
  bool i2sOk =
      micI2S.begin(I2S_MODE_STD, REC_SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
  if (!i2sOk) {
    Serial.println("I2S mic init failed.");
  }

  sdSPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);

  bool sdOk = SD.begin(SD_CS, sdSPI);

  if (!sdOk) {
    Serial.println("SD card init failed.");
    Serial.println("  - is a card actually inserted, and pushed all the way in?");
    Serial.println("  - cards over 32GB ship as exFAT, which this library cannot mount");
  } else {
    uint8_t type = SD.cardType();
    Serial.print("SD card ready -- type ");
    Serial.print(type == CARD_MMC    ? "MMC"
                 : type == CARD_SD   ? "SDSC"
                 : type == CARD_SDHC ? "SDHC"
                                     : "UNKNOWN");
    Serial.print(", ");
    Serial.print((uint32_t)(SD.cardSize() / (1024 * 1024)));
    Serial.print(" MB total, ");
    Serial.print((uint32_t)((SD.totalBytes() - SD.usedBytes()) / (1024 * 1024)));
    Serial.println(" MB free");
  }

  return codecOk && i2sOk && sdOk;
}

String nextRecordingFilename() {
  uint32_t idx = prefs.getULong("recIdx", 0);

  String path;

  do {
    idx++;
    char filename[32];
    snprintf(filename, sizeof(filename), "/lecture_%02lu.wav", (unsigned long)idx);
    path = filename;
  } while (SD.exists(path) || SD.exists("/sent" + path));

  prefs.putULong("recIdx", idx);
  return path;
}

void flushFrame() {
  if (isRecording && !inControlCenter &&
      (uiPage == UI_FACE || (uiPage == UI_LOCAL_TIMER && timerIsLocal && timerActive))) {
    canvas->fillCircle(233, 88, 10, RGB565(238, 74, 99));
  }
  drawBatteryStatus();
  canvas->flush();
}

bool startRecording() {
  if (isRecording)
    return true;
  if (!audioHardwareReady) {
    recordAppError = true;
    return false;
  }

  String path = nextRecordingFilename();
  recordingFile = SD.open(path, FILE_WRITE);
  if (!recordingFile) {
    recordAppError = true;
    SD.end();
    delay(50);
    if (SD.begin(SD_CS, sdSPI))
      recordingFile = SD.open(path, FILE_WRITE);
  }
  if (!recordingFile) {
    Serial.printf("Failed to create recording file: %s\n", path.c_str());
    return false;
  }

  writeWavHeaderPlaceholder(recordingFile);
  recordingFile.flush();
  currentRecordingPath = path;
  recordingBytesWritten = 0;
  recordingStartMs = millis();
  lastRecordingCheckpointMs = recordingStartMs;
  lastRecordingStopSource = "none";
  recordAppError = false;
  isBlinking = false;
  isRecording = true;
  refreshFace();
  Serial.printf("Recording started: %s\n", path.c_str());
  return true;
}

void stopRecording(const char *source) {
  if (!isRecording)
    return;
  patchWavHeaderSizes(recordingFile, recordingBytesWritten);
  recordingFile.close();
  isRecording = false;
  lastRecordingStopSource = source;
  recordAppError = false;
  Serial.print("Recording stopped: ");
  Serial.print(currentRecordingPath);
  Serial.print(" (");
  Serial.print(recordingBytesWritten);
  Serial.printf(" bytes; %s)\n", source);
  refreshFace();

}

void recordingTick() {
  if (!isRecording)
    return;

  static uint8_t buf[4096];
  size_t avail = micI2S.available();
  if (avail == 0)
    return;
  size_t toRead = avail < sizeof(buf) ? avail : sizeof(buf);
  size_t got = micI2S.readBytes((char *)buf, toRead);
  if (got > 0) {
    recordingBytesWritten += recordingFile.write(buf, got);
    unsigned long now = millis();
    if (now - lastRecordingCheckpointMs >= 2000) {
      patchWavHeaderSizes(recordingFile, recordingBytesWritten);
      recordingFile.flush();
      lastRecordingCheckpointMs = now;
    }
  }
}

bool recButtonLastState = HIGH;
bool recButtonRawState = HIGH;
unsigned long recButtonLastChangeMs = 0;
const unsigned long REC_BUTTON_DEBOUNCE_MS = 50;

void handleRecordButton() {
  bool state = digitalRead(REC_BUTTON_PIN);
  unsigned long now = millis();
  if (state != recButtonRawState) {
    recButtonRawState = state;
    recButtonLastChangeMs = now;
  }
  if (state != recButtonLastState && (now - recButtonLastChangeMs) >= REC_BUTTON_DEBOUNCE_MS) {
    recButtonLastState = state;
    if (state == LOW) {
      if (isRecording) {
        stopRecording("BOOT button");
      } else if (!startRecording()) {
        inControlCenter = false;
        isReacting = false;
        uiPage = UI_RECORD;
        drawCurrentApp();
      }
    }
  }
}

void addCorsHeaders() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
}

void handleOptions() {
  addCorsHeaders();
  server.send(204);
}

void handleNotFound() {
  String uri = server.uri();
  if (uri.startsWith("/files/")) {
    HTTPMethod method = server.method();
    if (method == HTTP_GET) {
      handleFileServe();
      return;
    }
    if (method == HTTP_DELETE) {
      handleFileDelete();
      return;
    }
    if (method == HTTP_OPTIONS) {
      handleOptions();
      return;
    }
  }
  addCorsHeaders();
  server.send(404, "application/json", "{\"error\":\"not found\"}");
}

String extractJsonStringValue(const String &body, const String &key) {
  String needle = "\"" + key + "\"";
  int keyIdx = body.indexOf(needle);
  if (keyIdx == -1)
    return "";
  int colonIdx = body.indexOf(':', keyIdx + needle.length());
  if (colonIdx == -1)
    return "";
  int q1 = body.indexOf('"', colonIdx + 1);
  if (q1 == -1)
    return "";
  int q2 = body.indexOf('"', q1 + 1);
  if (q2 == -1)
    return "";
  return body.substring(q1 + 1, q2);
}

bool checkApiKey() {
  String key;
  if (server.hasArg("key")) {
    key = server.arg("key");
  } else if (server.hasArg("plain")) {
    key = extractJsonStringValue(server.arg("plain"), "key");
  }
  return key.length() > 0 && key == API_KEY;
}

void handleRoot() {
  addCorsHeaders();
  String html =
      "<!doctype html><html><body style='font-family:sans-serif;max-width:420px;margin:40px auto'>"
      "<h2>StudyBot</h2>"
      "<p>Mode: <b>" +
      String(modeDisplayName(currentMode)) +
      "</b></p>"
      "<p><a href='/status'>Device status</a></p>"
      "<p><a href='/setup'>WiFi settings</a></p>"
      "</body></html>";
  server.send(200, "text/html", html);
}

void handleStatus() {
  addCorsHeaders();
  String json = "{";
  json += "\"mode\":\"" + String(modeName(currentMode)) + "\",";
  json += "\"ip\":\"" + WiFi.localIP().toString() + "\",";
  json += "\"hostname\":\"" + String(MDNS_HOSTNAME) + ".local\",";
  json += "\"uptime_ms\":" + String(millis()) + ",";
  json += "\"reset_reason\":" + String((int)esp_reset_reason()) + ",";
  json += "\"wifi_connected\":" + String(WiFi.status() == WL_CONNECTED ? "true" : "false") + ",";
  json += "\"wifi_rssi\":" + String(WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0) + ",";
  json += "\"wifi_reconnect_count\":" + String(wifiReconnectCount) + ",";
  json += "\"free_heap\":" + String(ESP.getFreeHeap()) + ",";
  json += "\"min_free_heap\":" + String(ESP.getMinFreeHeap()) + ",";
  json += "\"brightness_level\":" + String(brightnessLevel) + ",";
  json += "\"brightness_percent\":" + String(brightnessPercent) + ",";
  json += "\"wifi_enabled\":" + String(wifiEnabled ? "true" : "false") + ",";
  json += "\"battery_available\":" + String(batteryState.available ? "true" : "false") + ",";
  json += "\"battery_connected\":" + String(batteryState.connected ? "true" : "false") + ",";
  json += "\"battery_percent\":" + (batteryState.percent >= 0 ? String(batteryState.percent) : String("null")) + ",";
  json += "\"battery_charging\":" + String(batteryState.charging ? "true" : "false") + ",";
  json += "\"usb_power\":" + String(batteryState.usb ? "true" : "false") + ",";
  json += "\"synced\":" + String(isSynced ? "true" : "false") + ",";
  json += "\"planner_loaded\":" + String(plannerEverLoaded ? "true" : "false") + ",";
  json += "\"planner_items\":" + String(plannerItems.size()) + ",";
  json += "\"planner_http_status\":" + String(plannerHttpStatus) + ",";
  json += "\"in_control_center\":" + String(inControlCenter ? "true" : "false") + ",";
  json += "\"timer_active\":" + String(timerActive ? "true" : "false") + ",";
  json += "\"timer_local\":" + String(timerActive && timerIsLocal ? "true" : "false") + ",";
  json += "\"timer_paused\":" + String(timerActive && timerPaused ? "true" : "false") + ",";
  json += "\"timer_remaining\":" + String(timerActive ? (timerMillisecondsLeft(millis()) + 999) / 1000 : 0) + ",";
  json += "\"timer_total\":" + String(timerActive ? timerTotalSec : 0) + ",";
  json += "\"audio_hardware_ready\":" + String(audioHardwareReady ? "true" : "false") + ",";
  json += "\"recording\":" + String(isRecording ? "true" : "false") + ",";
  json += "\"recording_file\":\"" + (isRecording ? currentRecordingPath : String("")) + "\",";
  json += "\"last_recording_file\":\"" + currentRecordingPath + "\",";
  json += "\"recording_stop_source\":\"" + String(lastRecordingStopSource) + "\",";
  json += "\"recording_bytes\":" + String(recordingBytesWritten);
  json += "}";
  server.send(200, "application/json", json);
}

void handleMode() {
  addCorsHeaders();

  if (!checkApiKey()) {
    server.send(401, "application/json", "{\"error\":\"missing or invalid key\"}");
    return;
  }

  String value;
  if (server.hasArg("mode")) {
    value = server.arg("mode");
  } else if (server.hasArg("value")) {
    value = server.arg("value");
  } else if (server.hasArg("plain")) {

    value = extractJsonStringValue(server.arg("plain"), "mode");
  }

  if (value.length() == 0) {
    server.send(400, "application/json",
                "{\"error\":\"missing mode -- send ?mode=... or a JSON body like "
                "{\\\"mode\\\":\\\"urgent\\\"}\"}");
    return;
  }

  if (!applyEyeMode(value)) {
    server.send(400, "application/json",
                "{\"error\":\"unknown mode -- use relaxed|sleepy|angry|urgent\"}");
    return;
  }
  server.send(200, "application/json", "{\"mode\":\"" + String(modeName(currentMode)) + "\"}");
}

long extractJsonNumberValue(const String &body, const String &key, long fallback) {
  String needle = "\"" + key + "\"";
  int keyIdx = body.indexOf(needle);
  if (keyIdx == -1)
    return fallback;
  int colonIdx = body.indexOf(':', keyIdx + needle.length());
  if (colonIdx == -1)
    return fallback;

  int i = colonIdx + 1;
  while (i < (int)body.length() && (body[i] == ' ' || body[i] == '\t'))
    i++;
  int start = i;
  if (i < (int)body.length() && (body[i] == '-' || body[i] == '+'))
    i++;
  int digits = 0;
  while (i < (int)body.length() && isDigit(body[i])) {
    i++;
    digits++;
  }
  if (digits == 0)
    return fallback;
  return body.substring(start, i).toInt();
}

void handleTimer() {
  addCorsHeaders();
  if (!checkApiKey()) {
    server.send(401, "application/json", "{\"error\":\"missing or invalid key\"}");
    return;
  }

  long remaining = -1, total = -1;
  String label;

  if (server.hasArg("remaining"))
    remaining = server.arg("remaining").toInt();
  if (server.hasArg("total"))
    total = server.arg("total").toInt();
  if (server.hasArg("label"))
    label = server.arg("label");

  if (server.hasArg("plain")) {
    String body = server.arg("plain");
    if (remaining < 0)
      remaining = extractJsonNumberValue(body, "remaining", -1);
    if (total < 0)
      total = extractJsonNumberValue(body, "total", -1);
    if (label.length() == 0)
      label = extractJsonStringValue(body, "label");
  }

  if (remaining < 0) {
    server.send(400, "application/json", "{\"error\":\"missing 'remaining' (seconds left)\"}");
    return;
  }
  if (total <= 0)
    total = remaining > 0 ? remaining : 1;
  if (remaining > total)
    remaining = total;

  label.toUpperCase();
  if (label.length() == 0)
    label = "FOCUS";
  if (label.length() > 10)
    label = label.substring(0, 10);

  if (total > 180 * 60) {
    server.send(400, "application/json", "{\"error\":\"timer cannot exceed 180 minutes\"}");
    return;
  }
  timerIsLocal = false;
  timerSessionId = "";
  timerMenuOpen = false;
  timerDoubleTap.clear();
  applyTimerState(remaining * 1000UL, total, label, false);

  server.send(200, "application/json",
              "{\"timer\":true,\"remaining\":" + String(remaining) +
                  ",\"total\":" + String(timerTotalSec) + "}");
}

void handleTimerStop() {
  addCorsHeaders();
  if (!checkApiKey()) {
    server.send(401, "application/json", "{\"error\":\"missing or invalid key\"}");
    return;
  }
  applyTimerStop();
  server.send(200, "application/json",
              "{\"timer\":false,\"mode\":\"" + String(modeName(currentMode)) + "\"}");
}

void handleRecordStart() {
  addCorsHeaders();
  if (!checkApiKey()) {
    server.send(401, "application/json", "{\"error\":\"missing or invalid key\"}");
    return;
  }
  if (isRecording) {
    server.send(200, "application/json",
                "{\"recording\":true,\"file\":\"" + currentRecordingPath + "\"}");
    return;
  }
  bool ok = startRecording();
  if (ok) {
    server.send(200, "application/json",
                "{\"recording\":true,\"file\":\"" + currentRecordingPath + "\"}");
  } else {
    server.send(500, "application/json",
                "{\"error\":\"failed to start recording -- check the SD card\"}");
  }
}

void handleRecordStop() {
  addCorsHeaders();
  if (!checkApiKey()) {
    server.send(401, "application/json", "{\"error\":\"missing or invalid key\"}");
    return;
  }
  if (!isRecording) {
    server.send(400, "application/json", "{\"error\":\"not currently recording\"}");
    return;
  }
  String path = currentRecordingPath;
  uint32_t bytes = recordingBytesWritten;
  stopRecording("API command");
  server.send(200, "application/json",
              "{\"recording\":false,\"file\":\"" + path + "\",\"bytes\":" + String(bytes) + "}");
}

void handleRecordingNumberReset() {
  addCorsHeaders();
  if (!checkApiKey()) {
    server.send(401, "application/json", "{\"error\":\"missing or invalid key\"}");
    return;
  }
  if (isRecording) {
    server.send(409, "application/json", "{\"error\":\"stop recording before resetting the number\"}");
    return;
  }
  if (!audioHardwareReady) {
    server.send(503, "application/json", "{\"error\":\"microphone or SD card is not ready\"}");
    return;
  }
  if (SD.exists("/lecture_01.wav") || SD.exists("/sent/lecture_01.wav")) {
    server.send(409, "application/json", "{\"error\":\"lecture_01.wav already exists; recordings were preserved\"}");
    return;
  }
  prefs.putULong("recIdx", 0);
  Serial.println("Lecture numbering reset. Next recording: /lecture_01.wav");
  server.send(200, "application/json", "{\"next_recording\":\"lecture_01.wav\",\"recordings_preserved\":true}");
}

bool parseAndValidateFileName(const String &uri, String &outName) {
  String prefix = "/files/";
  if (!uri.startsWith(prefix))
    return false;
  String name = uri.substring(prefix.length());
  if (name.length() == 0)
    return false;
  if (name.indexOf('/') != -1 || name.indexOf("..") != -1)
    return false;
  if (!name.startsWith("lecture_") || !name.endsWith(".wav"))
    return false;
  outName = name;
  return true;
}

void handleFilesList() {
  addCorsHeaders();
  if (!checkApiKey()) {
    server.send(401, "application/json", "{\"error\":\"missing or invalid key\"}");
    return;
  }

  File root = SD.open("/");
  if (!root || !root.isDirectory()) {
    server.send(500, "application/json", "{\"error\":\"could not open SD card root\"}");
    return;
  }

  String json = "[";
  bool first = true;
  File entry = root.openNextFile();
  while (entry) {

    String name = String(entry.name());
    if (name.startsWith("/"))
      name = name.substring(1);
    if (!entry.isDirectory() && name.startsWith("lecture_") && name.endsWith(".wav")) {
      if (!first)
        json += ",";
      first = false;
      json += "{\"name\":\"" + name + "\",\"size\":" + String(entry.size()) + "}";
    }
    entry.close();
    entry = root.openNextFile();
  }
  root.close();
  json += "]";
  server.send(200, "application/json", json);
}

void handleFileServe() {
  addCorsHeaders();
  if (!checkApiKey()) {
    server.send(401, "application/json", "{\"error\":\"missing or invalid key\"}");
    return;
  }

  String name;
  if (!parseAndValidateFileName(server.uri(), name)) {
    server.send(400, "application/json", "{\"error\":\"invalid filename\"}");
    return;
  }

  String path = "/" + name;
  if (isRecording && currentRecordingPath == path) {
    server.send(409, "application/json",
                "{\"error\":\"file is still being recorded -- stop recording first\"}");
    return;
  }

  File f = SD.open(path, FILE_READ);
  if (!f)
    f = SD.open("/sent" + path, FILE_READ);
  if (!f) {
    server.send(404, "application/json", "{\"error\":\"file not found\"}");
    return;
  }
  server.streamFile(f, "audio/wav");
  f.close();
}

void handleFileDelete() {
  addCorsHeaders();
  if (!checkApiKey()) {
    server.send(401, "application/json", "{\"error\":\"missing or invalid key\"}");
    return;
  }

  String name;
  if (!parseAndValidateFileName(server.uri(), name)) {
    server.send(400, "application/json", "{\"error\":\"invalid filename\"}");
    return;
  }

  String path = "/" + name;
  if (isRecording && currentRecordingPath == path) {
    server.send(409, "application/json",
                "{\"error\":\"file is still being recorded -- stop recording first\"}");
    return;
  }
  if (!SD.exists(path)) {
    server.send(404, "application/json", "{\"error\":\"file not found\"}");
    return;
  }
  if (SD.remove(path)) {
    server.send(200, "application/json", "{\"deleted\":\"" + name + "\"}");
  } else {
    server.send(500, "application/json", "{\"error\":\"failed to delete file\"}");
  }
}

const char *SETUP_AP_SSID = "StudyBot-Setup";

const char *SETUP_AP_PASS = "studybot";

bool setupApActive = false;

String storedSsid() {
  String s = prefs.getString("wifi_ssid", "");
  return s.length() ? s : String(WIFI_SSID);
}

String storedPass() {

  if (prefs.getString("wifi_ssid", "").length()) {
    return prefs.getString("wifi_pass", "");
  }
  return String(WIFI_PASSWORD);
}

void saveWifiCredentials(const String &ssid, const String &pass) {
  prefs.putString("wifi_ssid", ssid);
  prefs.putString("wifi_pass", pass);
  Serial.printf("wifi: saved credentials for '%s'\n", ssid.c_str());
}

bool tryConnect(const String &ssid, const String &pass, unsigned long timeoutMs) {
  Serial.printf("Connecting to WiFi '%s'", ssid.c_str());
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), pass.c_str());

  unsigned long startAttempt = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - startAttempt < timeoutMs) {
    delay(300);
    Serial.print(".");
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("WiFi connected. IP address: ");
    Serial.println(WiFi.localIP());
    return true;
  }
  return false;
}

void startSetupPortal() {

  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(SETUP_AP_SSID, SETUP_AP_PASS);
  setupApActive = true;
  Serial.println("--------------------------------------------------");
  Serial.printf("WiFi setup mode. Join '%s' (password: %s)\n", SETUP_AP_SSID, SETUP_AP_PASS);
  Serial.print("Then open http://");
  Serial.println(WiFi.softAPIP());
  Serial.println("--------------------------------------------------");
}

void stopSetupPortal() {
  if (!setupApActive)
    return;
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  setupApActive = false;
  Serial.println("wifi: setup mode closed.");
}

void connectWiFi() {
  if (!tryConnect(storedSsid(), storedPass(), 15000)) {
    Serial.println("WiFi not connected -- eyes and recording still work.");
    startSetupPortal();
  }
}

void handleSetupPage() {
  addCorsHeaders();

  int n = WiFi.scanNetworks();

  String html = "<!doctype html><html><head><meta charset='utf-8'>"
                "<meta name='viewport' content='width=device-width,initial-scale=1'>"
                "<title>StudyBot WiFi</title><style>"
                "body{font-family:-apple-system,system-ui,sans-serif;max-width:400px;margin:32px "
                "auto;padding:0 18px;background:#17130f;color:#f2ece2}"
                "h2{margin:0 0 4px}p{color:#a49c8f;font-size:14px;margin:0 0 20px}"
                "select,input,button{width:100%;padding:11px;margin:6px 0 14px;border-radius:9px;"
                "border:1px solid "
                "#3a352d;background:#221d17;color:#f2ece2;font-size:15px;box-sizing:border-box}"
                "button{background:#f5a623;color:#17130f;font-weight:600;border:0}"
                "label{font-size:13px;font-weight:600}</style></head><body>"
                "<h2>StudyBot WiFi</h2><p>Pick a network for the robot to use.</p>"
                "<form method='POST' action='/setup'>"
                "<label>Network</label><select name='ssid' id='ssid'>";

  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i);
    if (s.length() == 0)
      continue;
    html += "<option value='" + s + "'>" + s + " (" + String(WiFi.RSSI(i)) + " dBm)</option>";
  }
  html += "</select>"
          "<label>Or type it</label>"
          "<input name='ssid_manual' placeholder='Hidden or missing network'>"
          "<label>Password</label>"
          "<input name='pass' type='password' placeholder='Network password'>"

          "<input type='hidden' name='key' value='" +
          String(API_KEY) +
          "'>"
          "<button type='submit'>Save and connect</button>"
          "</form>"
          "<p style='font-size:12.5px'>The robot will restart its WiFi and try to join. "
          "If it fails it comes back to this setup network.</p>"
          "</body></html>";

  server.send(200, "text/html", html);
}

void handleSetupSave() {
  addCorsHeaders();
  if (!checkApiKey()) {
    server.send(401, "application/json", "{\"error\":\"missing or invalid key\"}");
    return;
  }

  String ssid = server.hasArg("ssid_manual") && server.arg("ssid_manual").length()
                    ? server.arg("ssid_manual")
                    : server.arg("ssid");
  String pass = server.arg("pass");

  if (ssid.length() == 0) {
    server.send(400, "text/html", "<p>No network chosen. <a href='/setup'>Back</a></p>");
    return;
  }

  server.send(
      200, "text/html",
      "<!doctype html><html><body style='font-family:system-ui;background:#17130f;color:#f2ece2;"
      "max-width:400px;margin:40px auto;padding:0 18px'>"
      "<h2>Saved</h2><p>Trying to join <b>" +
          ssid +
          "</b>. "
          "Watch the robot's serial output, or just check whether the app can reach it again.</p>"
          "<p style='color:#a49c8f;font-size:13px'>If it can't join, the "
          "<b>StudyBot-Setup</b> network will reappear shortly.</p></body></html>");
  server.client().flush();
  delay(300);

  saveWifiCredentials(ssid, pass);

  stopSetupPortal();
  if (!tryConnect(ssid, pass, 15000)) {
    Serial.println("wifi: could not join that network -- reopening setup.");
    startSetupPortal();
  } else if (!mdnsStarted && MDNS.begin(MDNS_HOSTNAME)) {
    MDNS.addService("http", "tcp", 80);
    mdnsStarted = true;
  }
}

int16_t lerp(int16_t a, int16_t b, float t) {
  if (t < 0)
    t = 0;
  if (t > 1)
    t = 1;
  return a + (int16_t)((b - a) * t);
}

bool hitTest(int16_t x, int16_t y, int16_t x1, int16_t y1, int16_t x2, int16_t y2) {
  return x >= x1 && x <= x2 && y >= y1 && y <= y2;
}

void setBrightnessFromTouch(int16_t x) {
  uint8_t percent = 10 + (constrain((int)x, 107, 359) - 107) * 90 / 252;
  if (percent == brightnessPercent)
    return;
  brightnessPercent = percent;
  brightnessLevel = percent < 34 ? 0 : percent < 67 ? 1 : 2;
  gfx->setBrightness((brightnessPercent * 220 + 50) / 100);
  drawControlCenter();
}

void toggleWiFiButton() {
  wifiEnabled = !wifiEnabled;
  WiFi.setAutoReconnect(false);
  controlSyncPending = false;
  controlSyncFailed = false;
  if (!wifiEnabled) {
    if (mdnsStarted) {
      MDNS.end();
      mdnsStarted = false;
    }
    if (setupApActive) {
      WiFi.softAPdisconnect(true);
      setupApActive = false;
    }
    WiFi.disconnect(true, false);
    isSynced = false;
  } else {
    lastWifiCheckAt = millis();
    WiFi.mode(WIFI_STA);
    WiFi.begin(storedSsid().c_str(), storedPass().c_str());
  }
}

void controlArc(float cx, float cy, float radius, float start, float end, uint16_t color) {
  for (int i = 0; i < 32; i++) {
    float a = (start + (end - start) * i / 32) * DEG_TO_RAD;
    float b = (start + (end - start) * (i + 1) / 32) * DEG_TO_RAD;
    timerLine(cx + radius * cosf(a), cy + radius * sinf(a),
              cx + radius * cosf(b), cy + radius * sinf(b), 1.8f, color);
  }
}

void controlArrow(float cx, float cy, float radius, float angle, uint16_t color) {
  float a = angle * DEG_TO_RAD;
  float x = cx + radius * cosf(a), y = cy + radius * sinf(a);
  for (int side = -1; side <= 1; side += 2)
    timerLine(x, y, x + 8 * sinf(a) + side * 6 * cosf(a),
              y - 8 * cosf(a) + side * 6 * sinf(a), 1.8f, color);
}

void drawControlCenter() {
  bool connected = wifiEnabled && WiFi.status() == WL_CONNECTED;
  const char *wifiStatus = !wifiEnabled ? "WiFi disconnected" : connected ? "WiFi connected" : "WiFi connecting...";
  appHeader("Controls", wifiStatus);
  uint16_t wifiColor = wifiEnabled ? RGB565(96, 174, 255) : TIMER_DIM_COLOR;
  uint16_t syncColor = connected ? RGB565(103, 218, 155) : TIMER_DIM_COLOR;
  canvas->fillRoundRect(86, 142, 136, 136, 26, wifiEnabled ? RGB565(16, 31, 48) : RGB565(29, 29, 32));
  canvas->fillRoundRect(244, 142, 136, 136, 26, connected ? RGB565(17, 36, 27) : RGB565(29, 29, 32));
  timerCircle(154, 202, 3, wifiColor);
  controlArc(154, 202, 15, 220, 320, wifiColor);
  controlArc(154, 202, 27, 220, 320, wifiColor);
  controlArc(312, 192, 20, -45, 120, syncColor);
  controlArc(312, 192, 20, 135, 300, syncColor);
  controlArrow(312, 192, 20, 120, syncColor);
  controlArrow(312, 192, 20, 300, syncColor);
  timerText("WiFi", 154, 238, appBody, sizeof(appBody) / sizeof(TimerGlyph), RGB565_WHITE, 110, true);
  timerText("Sync", 312, 238, appBody, sizeof(appBody) / sizeof(TimerGlyph), RGB565_WHITE, 110, true);
  const char *wifiLabel = !wifiEnabled ? "Off" : connected ? "On" : "Connecting";
  const char *syncLabel = !connected ? "Offline" : controlSyncPending ? "Syncing..." : controlSyncFailed ? "Try again" : isSynced ? "Synced" : "Refresh";
  timerText(wifiLabel, 154, 262, timerLabels, sizeof(timerLabels) / sizeof(TimerGlyph), wifiColor, 112, true);
  timerText(syncLabel, 312, 262, timerLabels, sizeof(timerLabels) / sizeof(TimerGlyph), syncColor, 112, true);
  canvas->fillRoundRect(86, 303, 294, 94, 26, RGB565(29, 29, 32));
  timerText("Brightness", 107, 333, appBody, sizeof(appBody) / sizeof(TimerGlyph), RGB565_WHITE, 186, false);
  String percent = String(brightnessPercent) + "%";
  timerText(percent.c_str(), 337, 332, timerLabels, sizeof(timerLabels) / sizeof(TimerGlyph), TIMER_DIM_COLOR, 50, true);
  float thumbX = 107 + (brightnessPercent - 10) * 252 / 90.0f;
  timerLine(107, 365, 359, 365, 5, RGB565(60, 60, 64));
  timerLine(107, 365, thumbX, 365, 5, RGB565(230, 230, 235));
  timerCircle(thumbX, 365, 12, RGB565_WHITE);
  flushFrame();
}

void triggerSync() {
  if (!wifiEnabled || WiFi.status() != WL_CONNECTED) {
    drawControlCenter();
    return;
  }
  controlSyncRequestedAt = millis();
  controlSyncPending = true;
  controlSyncFailed = false;
  if (syncTaskHandle)
    xTaskNotifyGive(syncTaskHandle);
  drawControlCenter();
}

void closeControlCenter() {
  inControlCenter = false;
  brightnessDragging = false;
  drawCurrentApp();
  scheduleNextBlink();
}

void handleControlCenterTap(int16_t x, int16_t y) {
  if (hitTest(x, y, 60, 28, 118, 91))
    closeControlCenter();
  else if (hitTest(x, y, 86, 142, 222, 278)) {
    toggleWiFiButton();
    drawControlCenter();
  } else if (hitTest(x, y, 244, 142, 380, 278))
    triggerSync();
  else if (hitTest(x, y, 86, 345, 380, 390))
    setBrightnessFromTouch(x);
}

void toggleControlCenter() {
  faceDoubleTap.clear();
  isBlinking = false;
  if (inControlCenter) {
    closeControlCenter();
  } else {
    uiPage = UI_FACE;
    isReacting = false;
    inControlCenter = true;
    drawControlCenter();
  }
}

void facePixel(int x, int y, uint16_t color, uint8_t alpha) {
  if (!alpha || x < 0 || x >= LCD_WIDTH || y < 0 || y >= LCD_HEIGHT)
    return;
  uint16_t *frame = canvas->getFramebuffer();
  int index = timerFrameIndex(x, y);
  frame[index] = alpha == 255 ? color : timerBlend(color, frame[index], alpha);
}

void clearFaceFrame(StudyBotFace::Frame kind) {
  if (kind == StudyBotFace::Frame::Full || !faceTransfer) {
    canvas->fillScreen(BG_COLOR);
    return;
  }
  auto rect = StudyBotFace::logicalRect(kind);
  canvas->fillRect(rect.x, rect.y, rect.width, rect.height, BG_COLOR);
}

void showFaceFrame(StudyBotFace::Frame kind) {
  if (kind == StudyBotFace::Frame::Full || !faceTransfer) {
    flushFrame();
    return;
  }
  // Pack the canvas's rotated face region without redrawing the static screen.
  auto rect = StudyBotFace::frameRect(LCD_WIDTH, LCD_HEIGHT, SCREEN_ROTATION, kind);
  uint16_t *frame = canvas->getFramebuffer();
  for (int row = 0; row < rect.height; row++)
    memcpy(faceTransfer + row * rect.width,
           frame + (rect.y + row) * LCD_WIDTH + rect.x,
           rect.width * sizeof(uint16_t));
  gfx->draw16bitRGBBitmap(rect.x, rect.y, faceTransfer, rect.width, rect.height);
}

void drawSoftCapsule(float cx, float cy, float width, float height, uint16_t color) {
  float radius = min(width, height) * 0.5f;
  float straightX = width * 0.5f - radius, straightY = height * 0.5f - radius;
  for (int x = floorf(cx - width * 0.5f - 1); x <= ceilf(cx + width * 0.5f + 1); x++) {
    float dx = max(0.0f, fabsf(x + 0.5f - cx) - straightX);
    auto column = StudyBotFace::softColumn(cy, dx / radius, radius, radius, straightY);
    auto edgePixel = [&](int y) {
      float dy = max(0.0f, fabsf(y + 0.5f - cy) - straightY);
      facePixel(x, y, color, StudyBotFace::circleCoverage(dx * dx + dy * dy, radius));
    };
    for (int y = column.first; y < column.solidFirst && y <= column.last; y++)
      edgePixel(y);
    if (column.solidFirst <= column.solidLast)
      canvas->drawFastVLine(x, column.solidFirst, column.solidLast - column.solidFirst + 1, color);
    for (int y = column.solidLast + 1; y <= column.last; y++)
      edgePixel(y);
  }
}

void drawSoftHalfEllipse(float cx, float cy, float rx, float ry, uint16_t color) {
  float edgeRadius = min(rx, ry);
  int firstY = floorf(cy);
  for (int x = floorf(cx - rx - 1); x <= ceilf(cx + rx + 1); x++) {
    float dx = (x + 0.5f - cx) / rx;
    auto column = StudyBotFace::softColumn(cy, dx, ry, edgeRadius);
    column.first = max(firstY, column.first);
    column.solidFirst = max(firstY, column.solidFirst);
    auto edgePixel = [&](int y) {
      float dy = (y + 0.5f - cy) / ry;
      facePixel(x, y, color, StudyBotFace::circleCoverage((dx * dx + dy * dy) * edgeRadius * edgeRadius, edgeRadius));
    };
    for (int y = column.first; y < column.solidFirst && y <= column.last; y++)
      edgePixel(y);
    if (column.solidFirst <= column.solidLast)
      canvas->drawFastVLine(x, column.solidFirst, column.solidLast - column.solidFirst + 1, color);
    for (int y = max(column.first, column.solidLast + 1); y <= column.last; y++)
      edgePixel(y);
  }
}

void drawEye(int16_t cx, int16_t cy, float openness) {
  // Fill solid spans directly; calculate coverage only along the curved edges.
  for (int x = cx - EYE_RADIUS - 1; x <= cx + EYE_RADIUS + 1; x++) {
    float dx = x + 0.5f - cx;
    auto column = StudyBotFace::eyeColumn(dx, cy, EYE_RADIUS, openness);
    auto edgePixel = [&](int y) {
      float dy = y + 0.5f - cy, lidY = dy + openness;
      uint8_t outer = StudyBotFace::circleCoverage(dx * dx + dy * dy, EYE_RADIUS);
      if (!outer)
        return;
      uint8_t lid = StudyBotFace::circleCoverage(dx * dx + lidY * lidY, EYE_RADIUS);
      facePixel(x, y, eyeColor, ((uint16_t)outer * (255 - lid)) / 255);
    };
    for (int y = column.first; y < column.interiorFirst && y <= column.last; y++)
      edgePixel(y);
    if (column.solidFirst <= column.solidLast) {
      for (int y = column.visibleFirst; y < column.solidFirst; y++)
        edgePixel(y);
      canvas->drawFastVLine(x, column.solidFirst,
                            column.solidLast - column.solidFirst + 1, eyeColor);
      for (int y = column.solidLast + 1; y <= column.last; y++)
        edgePixel(y);
    } else {
      for (int y = column.visibleFirst; y <= column.last; y++)
        edgePixel(y);
    }
  }
}

void drawSparkle(int16_t x, int16_t y, int16_t size) {
  timerLine(x - size, y, x + size, y, 0.8f, eyeColor);
  timerLine(x, y - size, x, y + size, 0.8f, eyeColor);
}

void drawFace(float openness, bool sparkles, StudyBotFace::Frame kind = StudyBotFace::Frame::Full) {
  clearFaceFrame(kind);

  int16_t leftX = LCD_WIDTH / 2 - EYE_OFFSET_X;
  int16_t rightX = LCD_WIDTH / 2 + EYE_OFFSET_X;

  drawEye(leftX, EYE_CENTER_Y, openness);
  drawEye(rightX, EYE_CENTER_Y, openness);

  if (sparkles) {
    drawSparkle(leftX - EYE_RADIUS - 16, EYE_CENTER_Y - EYE_RADIUS - 4, 5);
    drawSparkle(rightX + EYE_RADIUS + 16, EYE_CENTER_Y - EYE_RADIUS - 4, 5);
    drawSparkle(LCD_WIDTH / 2, EYE_CENTER_Y - EYE_RADIUS - 30, 4);
  }

  showFaceFrame(kind);
}

void drawSleepyEye(int16_t cx, int16_t cy, float closure = 0) {
  drawSoftCapsule(cx, cy, EYE_RADIUS * 1.7f,
                  max(4.0f, 26.0f * (1.0f - 0.85f * closure)), SLEEPY_EYE_COLOR);
}

void drawAngryEye(int16_t cx, int16_t cy, float closure = 0) {
  float radius = EYE_RADIUS, height = radius * (1.0f - 0.85f * closure);
  drawSoftHalfEllipse(cx, cy, radius, height, ANGRY_EYE_BORDER);
  drawSoftHalfEllipse(cx, cy, radius - 5, max(2.0f, height - 5), ANGRY_EYE_FILL);
}

void drawUrgentEye(int16_t cx, int16_t cy, float widthFactor) {
  float height = 2 * EYE_RADIUS;
  drawSoftCapsule(cx, cy, max(6.0f, height * widthFactor), height, URGENT_EYE_COLOR);
}

void drawStyledFace(EyeMode m) {
  canvas->fillScreen(BG_COLOR);

  int16_t leftX = LCD_WIDTH / 2 - EYE_OFFSET_X;
  int16_t rightX = LCD_WIDTH / 2 + EYE_OFFSET_X;

  switch (m) {
  case MODE_RELAXED:
    drawSleepyEye(leftX, EYE_CENTER_Y);
    drawSleepyEye(rightX, EYE_CENTER_Y);
    break;
  case MODE_ANGRY:
    drawAngryEye(leftX, EYE_CENTER_Y);
    drawAngryEye(rightX, EYE_CENTER_Y);
    break;
  case MODE_URGENT:
    drawUrgentEye(leftX, EYE_CENTER_Y, 1.0f);
    drawUrgentEye(rightX, EYE_CENTER_Y, 1.0f);
    break;
  default:
    break;
  }

  flushFrame();
}

uint16_t timerBlend(uint16_t foreground, uint16_t background, uint8_t alpha) {
  uint16_t inverse = 255 - alpha;
  uint16_t r = (((foreground >> 11) * alpha + (background >> 11) * inverse) / 255);
  uint16_t g = ((((foreground >> 5) & 63) * alpha + ((background >> 5) & 63) * inverse) / 255);
  uint16_t b = (((foreground & 31) * alpha + (background & 31) * inverse) / 255);
  return (r << 11) | (g << 5) | b;
}
int timerFrameIndex(int x, int y) {
  return StudyBotFace::frameIndex(x, y, LCD_WIDTH, LCD_HEIGHT, SCREEN_ROTATION);
}
void timerCircle(float cx, float cy, float radius, uint16_t color) {
  uint16_t *frame = canvas->getFramebuffer();
  float inner = (radius - 0.5f) * (radius - 0.5f);
  float outer = (radius + 0.5f) * (radius + 0.5f);
  for (int y = max(0, (int)floorf(cy - radius - 1)); y <= min(465, (int)ceilf(cy + radius + 1)); y++) {
    for (int x = max(0, (int)floorf(cx - radius - 1)); x <= min(465, (int)ceilf(cx + radius + 1)); x++) {
      float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
      float distance = dx * dx + dy * dy;
      if (distance >= outer)
        continue;
      uint8_t alpha = distance <= inner ? 255 : (uint8_t)(255 * (radius + 0.5f - sqrtf(distance)));
      int index = timerFrameIndex(x, y);
      frame[index] = timerBlend(color, frame[index], alpha);
    }
  }
}
void timerLine(float x1, float y1, float x2, float y2, float radius, uint16_t color) {
  uint16_t *frame = canvas->getFramebuffer();
  float dx = x2 - x1, dy = y2 - y1, length = dx * dx + dy * dy;
  for (int y = max(0, (int)floorf(min(y1, y2) - radius - 1));
       y <= min(LCD_HEIGHT - 1, (int)ceilf(max(y1, y2) + radius + 1)); y++) {
    for (int x = max(0, (int)floorf(min(x1, x2) - radius - 1));
         x <= min(LCD_WIDTH - 1, (int)ceilf(max(x1, x2) + radius + 1)); x++) {
      float t = length > 0 ? constrain(((x + 0.5f - x1) * dx + (y + 0.5f - y1) * dy) / length, 0.0f, 1.0f) : 0;
      float px = x + 0.5f - x1 - t * dx, py = y + 0.5f - y1 - t * dy;
      float coverage = constrain(radius + 0.5f - sqrtf(px * px + py * py), 0.0f, 1.0f);
      if (coverage > 0) {
        int index = timerFrameIndex(x, y);
        frame[index] = timerBlend(color, frame[index], (uint8_t)(255 * coverage));
      }
    }
  }
}
const TimerGlyph *timerGlyph(char c, const TimerGlyph *glyphs, size_t count) {
  for (size_t i = 0; i < count; i++)
    if (glyphs[i].character == c)
      return &glyphs[i];
  return nullptr;
}
void timerText(const char *text, int centerX, int baseline, const TimerGlyph *glyphs,
               size_t count, uint16_t color, int maxWidth = 236, bool centered = true) {
  int width = 0;
  for (const char *p = text; *p; p++) {
    const TimerGlyph *glyph = timerGlyph(*p, glyphs, count);
    if (glyph)
      width += glyph->advance;
  }
  float scale = width > maxWidth ? (float)maxWidth / width : 1.0f;
  float cursor = centered ? centerX - width * scale / 2 : centerX;
  uint16_t *frame = canvas->getFramebuffer();
  for (const char *p = text; *p; p++) {
    const TimerGlyph *glyph = timerGlyph(*p, glyphs, count);
    if (!glyph)
      continue;
    int left = (int)(cursor + glyph->x * scale), top = baseline + (int)(glyph->y * scale);
    for (int y = 0; y < (int)(glyph->height * scale); y++) {
      for (int x = 0; x < (int)(glyph->width * scale); x++) {
        int px = left + x, py = top + y;
        if (px < 0 || px >= LCD_WIDTH || py < 0 || py >= LCD_HEIGHT)
          continue;
        int source = glyph->offset + (int)(y / scale) * glyph->width + (int)(x / scale);
        uint8_t alpha = pgm_read_byte(timerGlyphAlpha + source);
        if (alpha) {
          int index = timerFrameIndex(px, py);
          frame[index] = timerBlend(color, frame[index], alpha);
        }
      }
    }
    cursor += glyph->advance * scale;
  }
}
void drawBatteryStatus() {
  uint16_t color = batteryState.charging ? RGB565(103, 218, 155)
                   : batteryState.percent >= 0 && batteryState.percent <= 15
                       ? RGB565(238, 74, 99) : RGB565(155, 155, 163);
  canvas->fillRect(184, 20, 105, 19, BG_COLOR);
  canvas->fillRoundRect(194, 24, 28, 14, 3, color);
  canvas->fillRoundRect(196, 26, 24, 10, 1, BG_COLOR);
  canvas->fillRoundRect(222, 28, 3, 6, 1, color);
  if (batteryState.percent > 0) {
    int width = max(1, (20 * batteryState.percent + 50) / 100);
    canvas->fillRoundRect(198, 28, width, 6, 1, color);
  }
  if (batteryState.charging) {
    timerLine(212, 26, 207, 31, 0.8f, RGB565_WHITE);
    timerLine(207, 31, 213, 31, 0.8f, RGB565_WHITE);
    timerLine(213, 31, 208, 36, 0.8f, RGB565_WHITE);
  }
  String label = batteryState.percent >= 0 ? String(batteryState.percent) + "%"
                 : batteryState.available && !batteryState.connected && batteryState.usb
                     ? "USB" : "--%";
  timerText(label.c_str(), 234, 37, timerLabels, sizeof(timerLabels) / sizeof(TimerGlyph),
            color, 50, false);
}

void batteryTick(unsigned long now) {
  if (now - lastBatteryReadMs < 5000)
    return;
  lastBatteryReadMs = now;
  StudyBotPower::State updated = StudyBotPower::read(Wire);
  if (updated == batteryState)
    return;
  batteryState = updated;
  if (isReacting || isBlinking)
    return; // Refresh the static indicator when the animation finishes.
  if (inControlCenter)
    drawControlCenter();
  else if (uiPage == UI_FACE)
    refreshFace();
  else
    drawCurrentApp();
}

constexpr int TIMER_MENU_LEFT = 126, TIMER_MENU_RIGHT = 340;
constexpr int TIMER_PAUSE_TOP = 184, TIMER_OFF_TOP = 259, TIMER_BUTTON_HEIGHT = 60;

void drawTimerScreen(float remainingF) {
  canvas->fillScreen(BG_COLOR);
  float seconds = remainingF >= 0.0f ? remainingF : timerMillisecondsLeft(millis()) / 1000.0f;
  float fraction = timerTotalSec > 0 ? constrain(seconds / timerTotalSec, 0.0f, 1.0f) : 0;
  uint16_t phase = (uint16_t)(fraction * 65535);
  uint16_t *frame = canvas->getFramebuffer();
  for (const auto &pixel : timerRingPixels) {
    uint16_t color = fraction > 0 && pixel.phase <= phase ? TIMER_ARC_COLOR : TIMER_TRACK_COLOR;
    int index = timerFrameIndex(pixel.offset % LCD_WIDTH, pixel.offset / LCD_WIDTH);
    frame[index] = timerBlend(color, BG_COLOR, pixel.alpha);
  }
  if (fraction > 0 && fraction < 1) {
    float angle = -PI / 2 + 2 * PI * fraction;
    timerCircle(timerRingX, timerRingY - timerRingRadius, timerRingHalfWidth, TIMER_ARC_COLOR);
    timerCircle(timerRingX + timerRingRadius * cosf(angle),
                timerRingY + timerRingRadius * sinf(angle), timerRingHalfWidth, TIMER_ARC_COLOR);
  }

  long remaining = (long)ceilf(seconds);
  char clock[12];
  snprintf(clock, sizeof(clock), "%02ld:%02ld", remaining / 60, remaining % 60);
  if (timerMenuOpen) {
    canvas->fillRoundRect(110, 130, 246, 206, 27, RGB565(21, 20, 19));
    timerText(clock, 233, 166, appNames, sizeof(appNames) / sizeof(TimerGlyph), TIMER_TEXT_COLOR);
    appButton(TIMER_MENU_LEFT, TIMER_PAUSE_TOP, TIMER_MENU_RIGHT - TIMER_MENU_LEFT,
              timerPaused ? "Resume" : "Pause", RGB565(66, 47, 21), TIMER_ARC_COLOR);
    appButton(TIMER_MENU_LEFT, TIMER_OFF_TOP, TIMER_MENU_RIGHT - TIMER_MENU_LEFT,
              "Turn off", RGB565(55, 25, 31), RGB565(250, 111, 133));
  } else {
    char duration[16];
    snprintf(duration, sizeof(duration), "%ld MIN", timerTotalSec / 60);
    timerText(duration, 233, 172, focusLabels, sizeof(focusLabels) / sizeof(TimerGlyph), TIMER_DIM_COLOR);
    timerText(clock, 233, 260, focusDigits, sizeof(focusDigits) / sizeof(TimerGlyph), TIMER_TEXT_COLOR, 265);
    const char *label = timerCommandPending() ? "SYNCING" : timerPaused ? "PAUSED" : timerLabel.c_str();
    timerText(label, 233, 325, focusLabels, sizeof(focusLabels) / sizeof(TimerGlyph), TIMER_ARC_COLOR);
  }
  flushFrame();
  canvas->setTextSize(1);
}

void refreshFace() {
  if (inControlCenter) {
    drawControlCenter();
    return;
  }
  if (uiPage != UI_FACE) {
    drawCurrentApp();
    return;
  }
  if (timerActive) {
    drawTimerScreen();
    return;
  }
  if (currentMode == MODE_SLEEPY) {
    drawFace(IDLE_OPENNESS, false);
  } else {
    drawStyledFace(currentMode);
  }
}

void drawIdleAnimation(unsigned long elapsed) {
  if (elapsed >= StudyBotFace::BlinkDurationMs) {
    refreshFace();
    scheduleNextBlink();
    return;
  }
  float closure = StudyBotFace::blinkClosure(elapsed);
  if (currentMode == MODE_SLEEPY) {
    drawFace(IDLE_OPENNESS + (BLINK_OPENNESS - IDLE_OPENNESS) * closure, false, StudyBotFace::Frame::Blink);
    return;
  }
  clearFaceFrame(StudyBotFace::Frame::Blink);
  int16_t leftX = LCD_WIDTH / 2 - EYE_OFFSET_X, rightX = LCD_WIDTH / 2 + EYE_OFFSET_X;
  if (currentMode == MODE_URGENT) {
    drawUrgentEye(leftX, EYE_CENTER_Y, 1.0f - 0.7f * closure);
    drawUrgentEye(rightX, EYE_CENTER_Y, 1.0f - 0.7f * closure);
  } else if (currentMode == MODE_ANGRY) {
    drawAngryEye(leftX, EYE_CENTER_Y, closure);
    drawAngryEye(rightX, EYE_CENTER_Y, closure);
  } else {
    drawSleepyEye(leftX, EYE_CENTER_Y, closure);
    drawSleepyEye(rightX, EYE_CENTER_Y, closure);
  }
  showFaceFrame(StudyBotFace::Frame::Blink);
}

void scheduleNextBlink() {
  isBlinking = false;
  nextBlinkAt = millis() + random(2500, 6000);
}

extern const uint8_t rootca_crt_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t rootca_crt_bundle_end[] asm("_binary_x509_crt_bundle_end");

static inline bool syncUsesTls() { return strncmp(SECRET_SYNC_BASE_URL, "https://", 8) == 0; }

const unsigned long SYNC_HTTP_TIMEOUT_MS_LAN = 4000;
const unsigned long SYNC_HTTP_TIMEOUT_MS_TLS = 15000;
#define SYNC_HTTP_TIMEOUT_MS (syncUsesTls() ? SYNC_HTTP_TIMEOUT_MS_TLS : SYNC_HTTP_TIMEOUT_MS_LAN)

static void configureTlsClient(WiFiClientSecure &client) {
  client.setCACertBundle(rootca_crt_bundle_start,
                         (size_t)(rootca_crt_bundle_end - rootca_crt_bundle_start));

  client.setTimeout(SYNC_HTTP_TIMEOUT_MS / 1000);
}

const char *SYNC_BASE_URL = SECRET_SYNC_BASE_URL;

const char *DEVICE_SECRET = SECRET_DEVICE_SECRET;

const unsigned long SYNC_INTERVAL_MS = 5000;

const int SYNC_FULL_REFRESH_EVERY = 12;

struct SyncState {
  char mode[10];
  bool timerActive, timerPaused;
  unsigned long timerRemainingMs;
  long timerTotal;
  char timerLabel[12];
  char sessionId[65];
  long rev;
};

SyncState pendingSync;
volatile bool syncResultPending = false;
SemaphoreHandle_t syncMutex = nullptr;
volatile long lastAppliedRev = -1;
volatile bool syncEverSucceeded = false;
volatile unsigned long syncLastOkMs = 0;

bool applyEyeMode(const String &value) {
  EyeMode requested;
  if (value == "relaxed")
    requested = MODE_RELAXED;
  else if (value == "sleepy")
    requested = MODE_SLEEPY;
  else if (value == "angry")
    requested = MODE_ANGRY;
  else if (value == "urgent")
    requested = MODE_URGENT;
  else
    return false;

  bool changed = (requested != currentMode);
  currentMode = requested;
  eyeColor = colorForMode(currentMode);

  if (changed) {
    prefs.putUChar("mode", (uint8_t)currentMode);
  }

  if (changed && !inControlCenter && !isReacting && uiPage == UI_FACE) {
    scheduleNextBlink();
    refreshFace();
  }
  return true;
}

void applyTimerState(unsigned long remainingMs, long total, const String &label, bool paused) {
  timerActive = true;
  timerRemainingMs = remainingMs;
  timerTotalSec = total;
  timerLabel = label;
  timerPaused = paused;
  timerLastTickMs = millis();
  lastDrawnTimerSec = -1;
  lastDrawnTimerPhase = -1;
  isBlinking = false;
  isReacting = false;
  if (!inControlCenter && (uiPage == UI_FACE || (uiPage == UI_LOCAL_TIMER && timerIsLocal)))
    drawTimerScreen();
}

void applyTimerStop() {
  if (timerIsLocal)
    lastAppliedRev = -1;
  timerActive = false;
  timerIsLocal = false;
  timerPaused = false;
  timerMenuOpen = false;
  timerSessionId = "";
  timerDoubleTap.clear();
  lastDrawnTimerSec = -1;
  lastDrawnTimerPhase = -1;
  if (!inControlCenter) {
    refreshFace();
    scheduleNextBlink();
  }
}

struct PendingTimerCommand {
  TimerCommand action = TimerCommand::None;
  char session[65] = "";
  unsigned long sequence = 0;
};
PendingTimerCommand pendingTimerCommand;
String dismissedTimerSession;
String pendingPlannerJson;
bool plannerResultPending = false;
unsigned long lastPlannerFetchMs = 0;
String lastPlannerJson;

bool queueCloudTimerCommand(TimerCommand action, const String &sessionId) {
  if (!syncMutex || xSemaphoreTake(syncMutex, pdMS_TO_TICKS(100)) != pdTRUE)
    return false;
  pendingTimerCommand.action = action;
  pendingTimerCommand.sequence++;
  sessionId.toCharArray(pendingTimerCommand.session, sizeof(pendingTimerCommand.session));
  xSemaphoreGive(syncMutex);
  if (action == TimerCommand::Stop)
    dismissedTimerSession = sessionId;
  if (syncTaskHandle)
    xTaskNotifyGive(syncTaskHandle);
  return true;
}

bool timerCommandPending() {
  if (!syncMutex || xSemaphoreTake(syncMutex, 0) != pdTRUE)
    return false;
  bool pending = pendingTimerCommand.action != TimerCommand::None &&
                 timerSessionId == pendingTimerCommand.session;
  xSemaphoreGive(syncMutex);
  return pending;
}

String jsonField(cJSON *object, const char *key) {
  cJSON *value = cJSON_GetObjectItemCaseSensitive(object, key);
  return cJSON_IsString(value) && value->valuestring ? String(value->valuestring) : String("");
}
void loadPlannerJson(const String &body, bool save) {
  cJSON *root = cJSON_Parse(body.c_str());
  if (!root)
    return;
  cJSON *items = cJSON_GetObjectItemCaseSensitive(root, "items");
  if (!cJSON_IsArray(items)) {
    cJSON_Delete(root);
    return;
  }
  std::vector<PlannerItem> next;
  cJSON *item;
  cJSON_ArrayForEach(item, items) {
    PlannerItem entry;
    entry.subject = jsonField(item, "subject");
    entry.title = jsonField(item, "title");
    entry.date = jsonField(item, "date");
    if (!entry.date.length())
      entry.date = "No date";
    entry.notes = jsonField(item, "notes");
    entry.exam = jsonField(item, "kind") == "exam";
    next.push_back(entry);
  }
  cJSON_Delete(root);
  bool changed = body != lastPlannerJson;
  plannerItems.swap(next);
  plannerEverLoaded = true;
  lastPlannerJson = body;
  if (changed && save && !isRecording && body.length() < 12000)
    prefs.putString("planner", body);
  if (changed && (uiPage == UI_PLANNER || uiPage == UI_DETAIL))
    drawCurrentApp();
}
void deviceExtrasTick(bool forcePlannerRefresh) {

  static WiFiClientSecure client;
  static bool configured = false;
  if (!configured && syncUsesTls()) {
    configureTlsClient(client);
    configured = true;
  }
  PendingTimerCommand command;
  if (xSemaphoreTake(syncMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    command = pendingTimerCommand;
    xSemaphoreGive(syncMutex);
  }
  HTTPClient extra;
  extra.setTimeout(SYNC_HTTP_TIMEOUT_MS);
  extra.setConnectTimeout(SYNC_HTTP_TIMEOUT_MS);
  if (command.action != TimerCommand::None) {
    bool stopping = command.action == TimerCommand::Stop;
    String url = String(SYNC_BASE_URL) + (stopping ? "/api/device/timer/stop" : "/api/device/timer/pause");
    bool opened = syncUsesTls() ? extra.begin(client, url) : extra.begin(url);
    if (opened) {
      extra.addHeader("Authorization", String("Bearer ") + DEVICE_SECRET);
      extra.addHeader("Content-Type", "application/json");
      cJSON *payload = cJSON_CreateObject();
      cJSON_AddStringToObject(payload, "session_id", command.session);
      if (!stopping)
        cJSON_AddBoolToObject(payload, "paused", command.action == TimerCommand::Pause);
      char *json = cJSON_PrintUnformatted(payload);
      int code = json ? extra.POST(String(json)) : -1;
      cJSON_free(json);
      cJSON_Delete(payload);
      extra.end();

      if (code == 200 || code == 400 || code == 401 || code == 404) {
        if (xSemaphoreTake(syncMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
          if (pendingTimerCommand.sequence == command.sequence)
            pendingTimerCommand.action = TimerCommand::None;
          xSemaphoreGive(syncMutex);
        }
        if (code != 200)
          Serial.printf("timer command: HTTP %d\n", code);
      }
    }
  }
  if (!forcePlannerRefresh && lastPlannerFetchMs && millis() - lastPlannerFetchMs < 30000)
    return;
  lastPlannerFetchMs = millis();
  String url = String(SYNC_BASE_URL) + "/api/device/planner";
  bool opened = syncUsesTls() ? extra.begin(client, url) : extra.begin(url);
  if (!opened) {
    plannerHttpStatus = -1;
    return;
  }
  extra.addHeader("Authorization", String("Bearer ") + DEVICE_SECRET);
  int code = extra.GET();
  if (code != plannerHttpStatus && code != 200)
    Serial.printf("reminders: HTTP %d; website sync unavailable\n", code);
  plannerHttpStatus = code;
  if (code == 200) {
    String body = extra.getString();
    if (xSemaphoreTake(syncMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
      pendingPlannerJson = body;
      plannerResultPending = true;
      xSemaphoreGive(syncMutex);
    }
    plannerLastOkMs = millis();
  }
  extra.end();
}

bool extractJsonBoolValue(const String &body, const String &key, bool fallback) {
  String needle = "\"" + key + "\"";
  int keyIdx = body.indexOf(needle);
  if (keyIdx == -1)
    return fallback;
  int colonIdx = body.indexOf(':', keyIdx + needle.length());
  if (colonIdx == -1)
    return fallback;
  int i = colonIdx + 1;
  while (i < (int)body.length() && (body[i] == ' ' || body[i] == '\t'))
    i++;
  if (body.startsWith("true", i))
    return true;
  if (body.startsWith("false", i))
    return false;
  return fallback;
}

const char *SENT_DIR = "/sent";

const unsigned long UPLOAD_HTTP_TIMEOUT_MS = 300000;

const int MAX_SKIPPED = 8;
String skippedFiles[MAX_SKIPPED];
int skippedCount = 0;

bool isSkipped(const String &name) {
  for (int i = 0; i < skippedCount; i++) {
    if (skippedFiles[i] == name)
      return true;
  }
  return false;
}

bool skipFile(const String &name) {
  if (skippedCount >= MAX_SKIPPED)
    return false;
  skippedFiles[skippedCount++] = name;
  return true;
}

class RecordingAwareFile : public Stream {
public:
  explicit RecordingAwareFile(File &f)
      : _f(f), _aborted(false), _sent(0), _nextReportAt(2000000UL) {}

  bool aborted() const { return _aborted; }
  uint32_t sent() const { return _sent; }

  int available() override {
    if (isRecording) {
      _aborted = true;
      return 0;
    }
    return _f.available();
  }
  int read() override {
    if (isRecording) {
      _aborted = true;
      return -1;
    }
    int c = _f.read();
    if (c >= 0)
      _sent++;
    return c;
  }
  int peek() override {
    if (isRecording) {
      _aborted = true;
      return -1;
    }
    return _f.peek();
  }
  size_t readBytes(char *buffer, size_t length) override {
    if (isRecording) {
      _aborted = true;
      return 0;
    }
    int n = _f.read((uint8_t *)buffer, length);
    if (n > 0) {
      _sent += n;

      if (_sent >= _nextReportAt) {
        Serial.printf("  upload progress: %lu / %lu bytes (heap %u)\n", (unsigned long)_sent,
                      (unsigned long)_f.size(), (unsigned)ESP.getFreeHeap());
        _nextReportAt += 2000000UL;
      }
    }
    return n > 0 ? (size_t)n : 0;
  }

  size_t write(uint8_t) override { return 0; }
  void flush() override {}

private:
  File &_f;
  bool _aborted;
  uint32_t _sent;
  uint32_t _nextReportAt;
};

bool findNextPendingRecording(String &nameOut) {
  File root = SD.open("/");
  if (!root)
    return false;
  bool found = false;
  while (true) {
    File entry = root.openNextFile();
    if (!entry)
      break;
    if (!entry.isDirectory()) {
      String n = String(entry.name());
      if (n.startsWith("/"))
        n = n.substring(1);
      String lower = n;
      lower.toLowerCase();

      bool isTheLiveFile = isRecording && (currentRecordingPath == ("/" + n));
      if (StudyBotRecording::uploadCandidate(entry.size(), false, lower.endsWith(".wav"),
                                             isTheLiveFile, isSkipped(n))) {
        nameOut = n;
        found = true;
      }
    }
    entry.close();
    if (found)
      break;
  }
  root.close();
  return found;
}

bool uploadRecording(const String &name) {
  String path = "/" + name;
  File f = SD.open(path.c_str(), FILE_READ);
  if (!f) {
    Serial.printf("upload: could not open %s\n", path.c_str());
    return false;
  }
  size_t size = f.size();
  if (size <= 44) {
    f.close();
    Serial.printf("upload: %s is empty, skipping\n", name.c_str());
    return false;
  }

  Serial.printf("upload: sending %s (%u bytes, rssi %d)...\n", name.c_str(), (unsigned)size,
                (int)WiFi.RSSI());

  bool sleepWasOn = WiFi.getSleep();
  WiFi.setSleep(false);

  WiFiClientSecure secureClient;
  HTTPClient http;
  http.setTimeout(UPLOAD_HTTP_TIMEOUT_MS);
  http.setConnectTimeout(SYNC_HTTP_TIMEOUT_MS);
  String url = String(SYNC_BASE_URL) + "/api/device/upload";

  bool opened;
  if (syncUsesTls()) {
    configureTlsClient(secureClient);
    opened = http.begin(secureClient, url);
  } else {
    opened = http.begin(url);
  }
  if (!opened) {

    WiFi.setSleep(sleepWasOn);
    f.close();
    return false;
  }
  http.addHeader("Authorization", String("Bearer ") + DEVICE_SECRET);
  http.addHeader("X-Filename", name);
  http.addHeader("Content-Type", "audio/wav");

  unsigned long startedMs = millis();
  RecordingAwareFile guarded(f);
  int code = http.sendRequest("POST", (Stream *)&guarded, size);
  bool aborted = guarded.aborted();
  uint32_t sent = guarded.sent();
  unsigned long tookMs = millis() - startedMs;
  http.end();
  f.close();

  WiFi.setSleep(sleepWasOn);

  if (aborted) {
    Serial.printf("upload: %s abandoned -- recording started (will retry)\n", name.c_str());
    return false;
  }
  if (code != 200) {

    float pct = size ? (100.0f * sent / size) : 0.0f;
    Serial.printf("upload: %s failed, HTTP %d after %lu/%lu bytes (%.1f%%) in %lus, heap %u\n",
                  name.c_str(), code, (unsigned long)sent, (unsigned long)size, pct, tookMs / 1000,
                  (unsigned)ESP.getFreeHeap());
    return false;
  }

  Serial.printf("upload: %s sent %lu bytes in %lus (%.0f KB/s)\n", name.c_str(),
                (unsigned long)sent, tookMs / 1000,
                tookMs ? (sent / 1024.0f) / (tookMs / 1000.0f) : 0.0f);

  if (!SD.exists(SENT_DIR))
    SD.mkdir(SENT_DIR);
  String dest = String(SENT_DIR) + "/" + name;

  if (!SD.rename(path.c_str(), dest.c_str())) {

    Serial.printf("upload: %s uploaded but could not be moved to %s\n", name.c_str(), SENT_DIR);
    if (!skipFile(name)) {
      Serial.println("upload: skip list full -- pausing uploads this session");
    }
    return true;
  }

  Serial.printf("upload: %s done, moved to %s\n", name.c_str(), SENT_DIR);
  return true;
}

void uploadTick() {
  if (isRecording)
    return;
  if (WiFi.status() != WL_CONNECTED)
    return;

  String name;
  if (!findNextPendingRecording(name))
    return;

  uploadRecording(name);
}

void uploadTask(void *param) {
  for (;;) {
    uploadTick();
    vTaskDelay(pdMS_TO_TICKS(15000));
  }
}

void syncTask(void *param) {
  int pollCount = 0;
  bool manualRefresh = false;

  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {

      manualRefresh = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(SYNC_INTERVAL_MS)) > 0;
      continue;
    }

    deviceExtrasTick(manualRefresh);
    String url = String(SYNC_BASE_URL) + "/api/device/state";
    bool fullRefresh = manualRefresh || (pollCount % SYNC_FULL_REFRESH_EVERY == 0);
    manualRefresh = false;
    if (!fullRefresh && lastAppliedRev >= 0) {
      url += "?since=" + String(lastAppliedRev);
    }
    pollCount++;

    static WiFiClientSecure secureClient;
    static HTTPClient http;
    static bool tlsConfigured = false;

    http.setReuse(true);
    http.setTimeout(SYNC_HTTP_TIMEOUT_MS);
    http.setConnectTimeout(SYNC_HTTP_TIMEOUT_MS);

    bool opened;
    if (syncUsesTls()) {

      if (!tlsConfigured) {
        configureTlsClient(secureClient);
        tlsConfigured = true;
      }
      opened = http.begin(secureClient, url);
    } else {
      opened = http.begin(url);
    }
    if (!opened) {
      manualRefresh = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(SYNC_INTERVAL_MS)) > 0;
      continue;
    }
    http.addHeader("Authorization", String("Bearer ") + DEVICE_SECRET);

    int code = http.GET();

    if (code == 304) {

      syncEverSucceeded = true;
      syncLastOkMs = millis();
    } else if (code == 200) {
      String body = http.getString();

      String mode = extractJsonStringValue(body, "mode");
      const long REV_MISSING = -999999L;
      long parsedRev = extractJsonNumberValue(body, "rev", REV_MISSING);

      bool looksLikeOurs = parsedRev != REV_MISSING && (mode == "relaxed" || mode == "sleepy" ||
                                                        mode == "angry" || mode == "urgent");

      if (!looksLikeOurs) {
        Serial.println("sync: 200 but payload isn't device state -- ignoring "
                       "(captive portal or wrong URL?)");
      } else {
        SyncState s{};
        mode.toCharArray(s.mode, sizeof(s.mode));
        s.rev = parsedRev;
        String session = extractJsonStringValue(body, "session_id");
        session.toCharArray(s.sessionId, sizeof(s.sessionId));
        s.timerActive = extractJsonBoolValue(body, "active", false);
        s.timerPaused = extractJsonBoolValue(body, "paused", false);
        long legacyRemaining = extractJsonNumberValue(body, "remaining", 0);
        s.timerRemainingMs = max(0L, extractJsonNumberValue(body, "remaining_ms", legacyRemaining * 1000));
        s.timerTotal = extractJsonNumberValue(body, "total", 0);
        String lbl = extractJsonStringValue(body, "label");
        if (lbl.length() == 0)
          lbl = "FOCUS";
        lbl.toCharArray(s.timerLabel, sizeof(s.timerLabel));

        if (xSemaphoreTake(syncMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
          pendingSync = s;
          syncResultPending = true;
          xSemaphoreGive(syncMutex);
        }
        syncEverSucceeded = true;
        syncLastOkMs = millis();
      }
    } else {

      const char *why = "";
      switch (code) {
      case -1:
        why = " (connection failed -- server asleep, or TLS refused)";
        break;
      case -11:
        why = " (read timeout -- handshake or cold start took too long)";
        break;
      case -5:
        why = " (connection lost mid-request)";
        break;
      case 401:
        why = " (DEVICE_SECRET here does not match the server's)";
        break;
      case 502:
      case 503:
        why = " (backend waking up -- normal after idle)";
        break;
      }
      Serial.printf("sync: HTTP %d%s  [heap %u, rssi %d]\n", code, why, (unsigned)ESP.getFreeHeap(),
                    (int)WiFi.RSSI());
    }

    http.end();

    manualRefresh = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(SYNC_INTERVAL_MS)) > 0;
  }
}

void controlPanelTick() {
  static int lastWifiState = -1;
  int wifiState = !wifiEnabled ? 0 : WiFi.status() == WL_CONNECTED ? 2 : 1;
  bool changed = lastWifiState != wifiState;
  lastWifiState = wifiState;
  if (controlSyncPending) {
    if (isSynced && int32_t(syncLastOkMs - controlSyncRequestedAt) >= 0) {
      controlSyncPending = false;
      changed = true;
    } else if (millis() - controlSyncRequestedAt >= 15000) {
      controlSyncPending = false;
      controlSyncFailed = true;
      changed = true;
    }
  }
  if (changed && inControlCenter)
    drawControlCenter();
}

void syncApplyTick() {
  bool connected = WiFi.status() == WL_CONNECTED;
  bool deviceSynced = connected && syncEverSucceeded && millis() - syncLastOkMs < 20000;
  bool listOnline = connected && plannerHttpStatus == 200 && plannerLastOkMs &&
                    millis() - plannerLastOkMs < 75000;
  static int lastPlannerStatus = 0;
  if (plannerOnline != listOnline || lastPlannerStatus != plannerHttpStatus) {
    plannerOnline = listOnline;
    lastPlannerStatus = plannerHttpStatus;
    if (uiPage == UI_PLANNER && !inControlCenter)
      drawCurrentApp();
  }
  if (isSynced != deviceSynced) {
    isSynced = deviceSynced;
    if (inControlCenter)
      drawControlCenter();
  }
  String plannerBody;
  if (syncMutex && xSemaphoreTake(syncMutex, 0) == pdTRUE) {
    if (plannerResultPending) {
      plannerBody = pendingPlannerJson;
      plannerResultPending = false;
    }
    xSemaphoreGive(syncMutex);
  }
  if (plannerBody.length())
    loadPlannerJson(plannerBody, true);
  if (!syncResultPending)
    return;

  SyncState s;
  if (xSemaphoreTake(syncMutex, 0) != pdTRUE) {
    return;
  }
  s = pendingSync;
  syncResultPending = false;
  xSemaphoreGive(syncMutex);

  applyEyeMode(String(s.mode));

  if (!timerIsLocal && s.timerActive && String(s.sessionId) != dismissedTimerSession) {
    if (timerSessionId != s.sessionId || !timerActive) {
      timerMenuOpen = false;
      timerDoubleTap.clear();
    }
    timerSessionId = String(s.sessionId);
    applyTimerState(s.timerRemainingMs, s.timerTotal, String(s.timerLabel), s.timerPaused);
  } else if (timerActive && !timerIsLocal && !s.timerActive) {

    applyTimerStop();
  }

  lastAppliedRev = s.rev;
}

void startSyncTask() {
  syncMutex = xSemaphoreCreateMutex();
  xTaskCreatePinnedToCore(syncTask, "studybot_sync", 16384, nullptr, 1, &syncTaskHandle, 0);
  xTaskCreatePinnedToCore(uploadTask, "studybot_upload", 16384, nullptr, 1, nullptr, 0);
  Serial.println("Sync task started (core 0).");
}

String screenText(const String &value) {
  String out;
  for (unsigned int i = 0; i < value.length(); i++) {
    uint8_t c = value[i];
    if (c >= 32 && c < 127)
      out += (char)c;
    else if (c == '\n' || c == '\t')
      out += ' ';
    else if ((c & 0xC0) != 0x80)
      out += '?';
  }
  return out;
}
int uiTextWidth(const String &text, const TimerGlyph *glyphs, size_t count) {
  int width = 0;
  for (unsigned int i = 0; i < text.length(); i++) {
    const TimerGlyph *glyph = timerGlyph(text[i], glyphs, count);
    if (glyph)
      width += glyph->advance;
  }
  return width;
}
String uiTruncate(const String &value, const TimerGlyph *glyphs, size_t count, int width) {
  String text = screenText(value);
  if (uiTextWidth(text, glyphs, count) <= width)
    return text;
  while (text.length() && uiTextWidth(text + "...", glyphs, count) > width)
    text.remove(text.length() - 1);
  text.trim();
  return text + "...";
}
std::vector<String> uiWrap(const String &value, int width = 286) {
  std::vector<String> lines;
  String text = screenText(value);
  while (text.length()) {
    int cut = 0, lastSpace = -1, measured = 0;
    while (cut < (int)text.length()) {
      const TimerGlyph *glyph = timerGlyph(text[cut], appBody, sizeof(appBody) / sizeof(TimerGlyph));
      int advance = glyph ? glyph->advance : 0;
      if (cut && measured + advance > width)
        break;
      measured += advance;
      if (text[cut] == ' ')
        lastSpace = cut;
      cut++;
    }
    if (cut < (int)text.length() && lastSpace > 0)
      cut = lastSpace;
    String part = text.substring(0, cut);
    part.trim();
    lines.push_back(part);
    text = text.substring(cut);
    text.trim();
  }
  return lines;
}
String uiDate(const String &date) {
  const char *months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  int month = date.substring(5, 7).toInt();
  if (date.length() == 10 && date[4] == '-' && date[7] == '-' && month >= 1 && month <= 12)
    return String(date.substring(8, 10).toInt()) + " " + months[month - 1] + " " + date.substring(0, 4);
  return date.length() ? screenText(date) : "No date";
}
void appHeader(const char *title, const char *subtitle) {
  canvas->fillScreen(BG_COLOR);
  timerLine(113, 59, 101, 70, 1.4f, TIMER_DIM_COLOR);
  timerLine(101, 70, 113, 81, 1.4f, TIMER_DIM_COLOR);
  timerText(title, 233, 79, appHeading, sizeof(appHeading) / sizeof(TimerGlyph), RGB565_WHITE, 250);
  timerText(subtitle, 233, 110, timerLabels, sizeof(timerLabels) / sizeof(TimerGlyph), TIMER_DIM_COLOR, 268);
}
void uiPill(int x, int y, int w, int h, uint16_t color) {
  canvas->fillRect(x + h / 2, y, w - h, h, color);
  timerCircle(x + h / 2, y + h / 2, h / 2, color);
  timerCircle(x + w - h / 2, y + h / 2, h / 2, color);
}
void appButton(int x, int y, int w, const char *label, uint16_t color, uint16_t textColor) {
  uiPill(x, y, w, 60, color);
  timerText(label, x + w / 2, y + 38, appBody, sizeof(appBody) / sizeof(TimerGlyph), textColor, w - 24);
}
void appPager(int page, int pages) {
  if (pages <= 1)
    return;
  timerCircle(133, 405, 24, RGB565(29, 29, 32));
  timerCircle(333, 405, 24, RGB565(29, 29, 32));
  uint16_t left = page > 0 ? RGB565_WHITE : RGB565(82, 82, 87);
  uint16_t right = page < pages - 1 ? RGB565_WHITE : RGB565(82, 82, 87);
  timerLine(136, 397, 128, 405, 1.4f, left);
  timerLine(128, 405, 136, 413, 1.4f, left);
  timerLine(330, 397, 338, 405, 1.4f, right);
  timerLine(338, 405, 330, 413, 1.4f, right);
  String label = String(page + 1) + " / " + String(pages);
  timerText(label.c_str(), 233, 412, timerLabels, sizeof(timerLabels) / sizeof(TimerGlyph), TIMER_DIM_COLOR);
}
void finishAppFrame() {
  flushFrame();
  canvas->setTextSize(1);
}
void drawAppsScreen() {
  canvas->fillScreen(BG_COLOR);
  timerLine(113, 59, 101, 70, 1.4f, TIMER_DIM_COLOR);
  timerLine(101, 70, 113, 81, 1.4f, TIMER_DIM_COLOR);
  timerText("Apps", 233, 79, appHeading, sizeof(appHeading) / sizeof(TimerGlyph), RGB565_WHITE);
  const char *names[] = {"Record class", "Reminders", "Offline timer"};
  const char *hints[] = {"Record your lesson", "Tasks and exams", "Focus anywhere"};
  uint16_t colors[] = {RGB565(238, 74, 99), RGB565(72, 173, 229), RGB565(246, 159, 37)};
  uint16_t backgrounds[] = {RGB565(44, 19, 25), RGB565(16, 34, 44), RGB565(42, 31, 15)};
  for (int i = 0; i < 3; i++) {
    int y = 154 + i * 96;
    timerCircle(88, y, 27, backgrounds[i]);
    if (i == 0) {
      timerLine(88, y - 11, 88, y + 1, 4, colors[i]);
      timerLine(77, y - 3, 77, y + 4, 1.2f, colors[i]);
      timerLine(77, y + 4, 83, y + 10, 1.2f, colors[i]);
      timerLine(83, y + 10, 93, y + 10, 1.2f, colors[i]);
      timerLine(93, y + 10, 99, y + 4, 1.2f, colors[i]);
      timerLine(99, y + 4, 99, y - 3, 1.2f, colors[i]);
      timerLine(88, y + 10, 88, y + 16, 1.2f, colors[i]);
      timerLine(82, y + 16, 94, y + 16, 1.2f, colors[i]);
    } else if (i == 1) {
      timerLine(77, y - 14, 99, y - 14, 1.2f, colors[i]);
      timerLine(99, y - 14, 99, y + 14, 1.2f, colors[i]);
      timerLine(99, y + 14, 77, y + 14, 1.2f, colors[i]);
      timerLine(77, y + 14, 77, y - 14, 1.2f, colors[i]);
      for (int k = 0; k < 3; k++)
        timerLine(82, y - 7 + k * 7, 94, y - 7 + k * 7, 1, colors[i]);
    } else {
      timerCircle(88, y, 16, colors[i]);
      timerCircle(88, y, 14, backgrounds[i]);
      timerLine(88, y, 88, y - 9, 1.2f, colors[i]);
      timerLine(88, y, 95, y + 4, 1.2f, colors[i]);
    }
    timerText(names[i], 137, y - 2, appNames, sizeof(appNames) / sizeof(TimerGlyph), RGB565_WHITE, 245, false);
    timerText(hints[i], 137, y + 25, timerLabels, sizeof(timerLabels) / sizeof(TimerGlyph), TIMER_DIM_COLOR, 245, false);
    if (i < 2)
      timerLine(137, y + 46, 382, y + 46, 0.5f, RGB565(30, 30, 32));
  }
  finishAppFrame();
}
void drawRecordApp() {
  appHeader("Record class", "BOOT shortcut");
  long seconds = isRecording ? (millis() - recordingStartMs) / 1000 : 0;
  char clock[16];
  snprintf(clock, sizeof(clock), "%02ld:%02ld", seconds / 60, seconds % 60);
  timerText(clock, 233, 245, timerDigits, sizeof(timerDigits) / sizeof(TimerGlyph), RGB565_WHITE, 250);
  if (isRecording) {
    timerCircle(179, 276, 5, RGB565(238, 74, 99));
    timerText("Recording", 245, 282, timerLabels, sizeof(timerLabels) / sizeof(TimerGlyph), TIMER_DIM_COLOR);
  } else
    timerText("Ready to record", 233, 282, timerLabels, sizeof(timerLabels) / sizeof(TimerGlyph), TIMER_DIM_COLOR);
  appButton(123, 326, 220, isRecording ? "Stop recording" : "Record", RGB565(54, 21, 29), RGB565(250, 111, 133));
  if (recordAppError)
    timerText("Check mic / SD card", 233, 426, timerLabels, sizeof(timerLabels) / sizeof(TimerGlyph), RGB565(250, 111, 133));
  finishAppFrame();
}
void drawLocalTimerSetup() {
  appHeader("Offline timer", "Works offline");
  char clock[12];
  snprintf(clock, sizeof(clock), "%02d:00", localTimerMinutes);
  timerText(clock, 233, 220, timerDigits, sizeof(timerDigits) / sizeof(TimerGlyph), RGB565_WHITE);
  timerCircle(143, 280, 28, RGB565(29, 29, 32));
  timerCircle(323, 280, 28, RGB565(29, 29, 32));
  timerLine(135, 280, 151, 280, 1.4f, RGB565_WHITE);
  timerLine(315, 280, 331, 280, 1.4f, RGB565_WHITE);
  timerLine(323, 272, 323, 288, 1.4f, RGB565_WHITE);
  timerText("minutes", 233, 286, timerLabels, sizeof(timerLabels) / sizeof(TimerGlyph), TIMER_DIM_COLOR);
  bool webRunning = timerActive && !timerIsLocal;
  appButton(131, 335, 204, webRunning ? "Web running" : "Start", RGB565(44, 32, 15), webRunning ? TIMER_DIM_COLOR : TIMER_ARC_COLOR);
  timerText(webRunning ? "Stop website timer first" : "1 to 180 minutes", 233, 426,
            timerLabels, sizeof(timerLabels) / sizeof(TimerGlyph), TIMER_DIM_COLOR, 250);
  finishAppFrame();
}
void drawPlannerApp() {
  appHeader("Reminders", plannerEverLoaded ? (plannerOnline ? "Tasks and exams" : "Saved offline") : "Syncing");
  int pages = max(1, (int)(plannerItems.size() + 2) / 3);
  plannerPage = constrain(plannerPage, 0, pages - 1);
  if (plannerItems.empty()) {
    const char *message = "Syncing reminders...";
    if (plannerEverLoaded)
      message = "All caught up";
    else if (WiFi.status() != WL_CONNECTED)
      message = "Connect WiFi to sync";
    else if (plannerHttpStatus == 401 || plannerHttpStatus == 404)
      message = "Update website to sync";
    else if (plannerHttpStatus < 0 || plannerHttpStatus >= 400)
      message = "Website sync unavailable";
    timerText(message, 233, 245, appBody, sizeof(appBody) / sizeof(TimerGlyph), RGB565_WHITE, 286);
  }
  for (int row = 0; row < 3; row++) {
    int index = plannerPage * 3 + row;
    if (index >= (int)plannerItems.size())
      break;
    const PlannerItem &item = plannerItems[index];
    int baseline = 142 + row * 80;
    uint16_t color = item.exam ? TIMER_ARC_COLOR : RGB565(72, 173, 229);
    String subject = uiTruncate((item.exam ? String("Exam: ") : String("")) + item.subject,
                                appBody, sizeof(appBody) / sizeof(TimerGlyph), 156);
    timerText(subject.c_str(), 86, baseline, appBody, sizeof(appBody) / sizeof(TimerGlyph), color, 156, false);
    String date = uiDate(item.date);
    timerText(date.c_str(), 330, baseline, timerLabels, sizeof(timerLabels) / sizeof(TimerGlyph), TIMER_DIM_COLOR, 106);
    auto lines = uiWrap(item.title);
    if (lines.size() > 2)
      lines[1] = uiTruncate(lines[1] + "...", appBody, sizeof(appBody) / sizeof(TimerGlyph), 286);
    for (size_t i = 0; i < min((size_t)2, lines.size()); i++)
      timerText(lines[i].c_str(), 86, baseline + 25 + i * 25, appBody, sizeof(appBody) / sizeof(TimerGlyph), RGB565_WHITE, 286, false);
    timerLine(86, baseline + 63, 380, baseline + 63, 0.5f, RGB565(30, 30, 32));
  }
  appPager(plannerPage, pages);
  finishAppFrame();
}
std::vector<String> detailLines;
void drawPlannerDetail() {
  if (plannerDetailIndex < 0 || plannerDetailIndex >= (int)plannerItems.size()) {
    uiPage = UI_PLANNER;
    drawPlannerApp();
    return;
  }
  const PlannerItem &item = plannerItems[plannerDetailIndex];
  String date = uiDate(item.date);
  appHeader(item.exam ? "Exam" : "Reminder", date.c_str());
  String subject = uiTruncate(item.subject, appNames, sizeof(appNames) / sizeof(TimerGlyph), 286);
  timerText(subject.c_str(), 86, 151, appNames, sizeof(appNames) / sizeof(TimerGlyph),
            item.exam ? TIMER_ARC_COLOR : RGB565(72, 173, 229), 286, false);
  detailLines = uiWrap(item.title);
  auto notes = uiWrap(item.notes);
  if (!notes.empty()) {
    detailLines.push_back("");
    detailLines.insert(detailLines.end(), notes.begin(), notes.end());
  }
  int pages = max(1, (int)(detailLines.size() + 6) / 7);
  detailPage = constrain(detailPage, 0, pages - 1);
  for (int row = 0; row < 7; row++) {
    int index = detailPage * 7 + row;
    if (index >= (int)detailLines.size())
      break;
    timerText(detailLines[index].c_str(), 86, 187 + row * 28, appBody, sizeof(appBody) / sizeof(TimerGlyph), RGB565_WHITE, 286, false);
  }
  appPager(detailPage, pages);
  finishAppFrame();
}
void drawCurrentApp() {
  switch (uiPage) {
  case UI_APPS:
    drawAppsScreen();
    break;
  case UI_RECORD:
    drawRecordApp();
    break;
  case UI_PLANNER:
    drawPlannerApp();
    break;
  case UI_DETAIL:
    drawPlannerDetail();
    break;
  case UI_LOCAL_TIMER:
    if (timerActive && timerIsLocal)
      drawTimerScreen();
    else
      drawLocalTimerSetup();
    break;
  default:
    refreshFace();
    break;
  }
}
void openApps() {
  inControlCenter = false;
  isReacting = false;
  faceDoubleTap.clear();
  isBlinking = false;
  uiPage = UI_APPS;
  drawAppsScreen();
}
void appBack() {
  if (uiPage == UI_DETAIL)
    uiPage = UI_PLANNER;
  else if (uiPage == UI_APPS)
    uiPage = UI_FACE;
  else
    uiPage = UI_APPS;
  isReacting = false;
  drawCurrentApp();
}
void handleTimerTap(int16_t x, int16_t y) {
  if (!timerMenuOpen) {
    if (timerDoubleTap.tap(x, y, millis())) {
      timerMenuOpen = true;
      drawTimerScreen();
    }
    return;
  }
  timerMenuOpen = false;
  if (hitTest(x, y, TIMER_MENU_LEFT, TIMER_OFF_TOP, TIMER_MENU_RIGHT, TIMER_OFF_TOP + TIMER_BUTTON_HEIGHT)) {
    if (timerSessionId.isEmpty() || queueCloudTimerCommand(TimerCommand::Stop, timerSessionId)) {
      applyTimerStop();
      return;
    }
  } else if (hitTest(x, y, TIMER_MENU_LEFT, TIMER_PAUSE_TOP, TIMER_MENU_RIGHT, TIMER_PAUSE_TOP + TIMER_BUTTON_HEIGHT)) {
    if (timerSessionId.isEmpty()) {
      unsigned long now = millis();
      timerRemainingMs = timerMillisecondsLeft(now);
      timerLastTickMs = now;
      timerPaused = !timerPaused;
    } else if (!timerCommandPending()) {
      queueCloudTimerCommand(timerPaused ? TimerCommand::Resume : TimerCommand::Pause, timerSessionId);
    }
  }
  drawTimerScreen();
}

void handleAppTap(int16_t x, int16_t y) {
  if ((uiPage == UI_FACE || (uiPage == UI_LOCAL_TIMER && timerIsLocal)) && timerActive) {
    handleTimerTap(x, y);
    return;
  }
  if (uiPage != UI_FACE && hitTest(x, y, 60, 28, 118, 91)) {
    appBack();
    return;
  }
  if (uiPage == UI_APPS) {
    if (y >= 110 && y <= 198)
      uiPage = UI_RECORD;
    else if (y >= 206 && y <= 294)
      uiPage = UI_PLANNER;
    else if (y >= 302 && y <= 390)
      uiPage = UI_LOCAL_TIMER;
    drawCurrentApp();
  } else if (uiPage == UI_RECORD && hitTest(x, y, 123, 326, 343, 386)) {
    if (isRecording) {
      stopRecording("Record app");
      recordAppError = false;
    } else {
      recordAppError = !audioHardwareReady || !startRecording();
    }
    drawRecordApp();
  } else if (uiPage == UI_LOCAL_TIMER) {
    int dy = y - 280;
    if ((x - 143) * (x - 143) + dy * dy <= 32 * 32) {
      localTimerMinutes = max(1, localTimerMinutes - 1);
      drawLocalTimerSetup();
    } else if ((x - 323) * (x - 323) + dy * dy <= 32 * 32) {
      localTimerMinutes = min(180, localTimerMinutes + 1);
      drawLocalTimerSetup();
    } else if (hitTest(x, y, 131, 335, 335, 395) && !timerActive) {
      timerIsLocal = true;
      applyTimerState(localTimerMinutes * 60000UL, localTimerMinutes * 60, "FOCUS", false);
    }
  } else if (uiPage == UI_PLANNER) {
    if (y >= 381 && y <= 429) {
      if (x < 190)
        plannerPage = max(0, plannerPage - 1);
      if (x > 276)
        plannerPage = min(max(0, (int)(plannerItems.size() - 1) / 3), plannerPage + 1);
      drawPlannerApp();
    } else if (y >= 121 && y < 361) {
      int index = plannerPage * 3 + (y - 121) / 80;
      if (index < (int)plannerItems.size()) {
        plannerDetailIndex = index;
        detailPage = 0;
        uiPage = UI_DETAIL;
        drawPlannerDetail();
      }
    }
  } else if (uiPage == UI_DETAIL && y >= 381 && y <= 429) {
    if (x < 190)
      detailPage = max(0, detailPage - 1);
    if (x > 276)
      detailPage++;
    drawPlannerDetail();
  }
}
void appUiTick() {
  static unsigned long lastRecordDraw = 0;
  static bool lastRecording = false;
  if (!inControlCenter && uiPage == UI_RECORD &&
      (lastRecording != isRecording || millis() - lastRecordDraw >= 1000)) {
    lastRecordDraw = millis();
    lastRecording = isRecording;
    drawRecordApp();
  }
}

void setup() {
  pinMode(SPK_ENABLE_PIN, OUTPUT);
  digitalWrite(SPK_ENABLE_PIN, LOW);
  Serial.begin(115200);
  delay(200);
  Serial.printf("Reset reason: %d\n", (int)esp_reset_reason());

  prefs.begin("studybot", false);
  loadPlannerJson(prefs.getString("planner", ""), false);
  uint8_t savedMode = prefs.getUChar("mode", (uint8_t)MODE_RELAXED);
  if (savedMode <= (uint8_t)MODE_URGENT) {
    currentMode = (EyeMode)savedMode;
  }
  Serial.printf("Restored eye mode: %s\n", modeName(currentMode));

  Wire.begin(IIC_SDA, IIC_SCL);
  batteryState = StudyBotPower::read(Wire);
  lastBatteryReadMs = millis();

  pinMode(TP_RESET, OUTPUT);
  digitalWrite(TP_RESET, LOW);
  delay(30);
  digitalWrite(TP_RESET, HIGH);
  delay(50);

  touch.setPins(TP_RESET, TP_INT);
  touchReady = touch.begin(Wire, 0x5A, IIC_SDA, IIC_SCL);
  if (touchReady) {
    touch.setMaxCoordinates(LCD_WIDTH - 1, LCD_HEIGHT - 1);
    touch.setMirrorXY(true, true);
    Serial.print("Touch controller found: ");
    Serial.println(touch.getModelName());
  } else {
    Serial.println(
        "Touch controller not found -- eyes will still blink, but won't react to touch.");
  }

  pinMode(REC_BUTTON_PIN, INPUT_PULLUP);
  audioHardwareReady = initAudioHardware();
  if (!audioHardwareReady) {
    Serial.println(
        "Audio hardware not fully ready -- eyes will still work, but recording may not.");
  }

  if (!canvas->begin()) {
    Serial.println(
        "Display init failed. Check Tools > PSRAM is set to 'OPI PSRAM', and check wiring.");
    while (1)
      delay(1000);
  }
  canvas->setRotation(SCREEN_ROTATION);
  faceTransfer = (uint16_t *)ps_malloc(StudyBotFace::Width * StudyBotFace::Height * sizeof(uint16_t));
  gfx->setBrightness((brightnessPercent * 220 + 50) / 100);

  randomSeed(esp_random());

  refreshFace();
  scheduleNextBlink();

  connectWiFi();
  if (WiFi.status() == WL_CONNECTED) {
    if (MDNS.begin(MDNS_HOSTNAME)) {
      MDNS.addService("http", "tcp", 80);
      mdnsStarted = true;
      Serial.print("mDNS ready -- try http://");
      Serial.print(MDNS_HOSTNAME);
      Serial.println(".local/");
    } else {
      Serial.println("mDNS setup failed (non-fatal -- the IP address still works).");
    }
  }

  server.on("/", HTTP_GET, handleRoot);
  server.on("/", HTTP_OPTIONS, handleOptions);
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/status", HTTP_OPTIONS, handleOptions);
  server.on("/mode", HTTP_GET, handleMode);
  server.on("/mode", HTTP_POST, handleMode);
  server.on("/mode", HTTP_OPTIONS, handleOptions);
  server.on("/timer", HTTP_POST, handleTimer);
  server.on("/timer", HTTP_GET, handleTimer);
  server.on("/timer", HTTP_OPTIONS, handleOptions);
  server.on("/timer/stop", HTTP_POST, handleTimerStop);
  server.on("/timer/stop", HTTP_OPTIONS, handleOptions);
  server.on("/record/start", HTTP_POST, handleRecordStart);
  server.on("/record/start", HTTP_OPTIONS, handleOptions);
  server.on("/record/stop", HTTP_POST, handleRecordStop);
  server.on("/record/stop", HTTP_OPTIONS, handleOptions);
  server.on("/record/reset-numbering", HTTP_POST, handleRecordingNumberReset);
  server.on("/record/reset-numbering", HTTP_OPTIONS, handleOptions);
  server.on("/files", HTTP_GET, handleFilesList);
  server.on("/files", HTTP_OPTIONS, handleOptions);

  server.on("/setup", HTTP_GET, handleSetupPage);
  server.on("/setup", HTTP_POST, handleSetupSave);
  server.on("/setup", HTTP_OPTIONS, handleOptions);
  server.onNotFound(handleNotFound);
  server.begin();
  Serial.println("HTTP server ready (serves once WiFi is connected).");

  startSyncTask();
}

void handleTouchInput(unsigned long now) {
  bool present = false;
  int16_t x = 0, y = 0;
  if (touchReady) {
    const auto &points = touch.getTouchPoints();
    if (points.getPointCount() > 0) {
      const auto &point = points.getPoint(0);
      StudyBotInput::toScreen(point.x, point.y, SCREEN_ROTATION, x, y);
      present = true;
    }
  }
  bool wasTouchActive = touchTracker.active();
  StudyBotInput::Event event = touchTracker.sample(present, x, y, now);
  if (present && !wasTouchActive && inControlCenter && hitTest(x, y, 86, 345, 380, 390))
    brightnessDragging = true;
  if (brightnessDragging) {
    if (present)
      setBrightnessFromTouch(x);
    if (!touchTracker.active())
      brightnessDragging = false;
    faceDoubleTap.clear();
    return;
  }
  if (touchTracker.active() && isBlinking) {
    isBlinking = false;
    refreshFace();
    scheduleNextBlink();
  }
  if (event.gesture == StudyBotInput::Gesture::None)
    return;
  if (event.gesture != StudyBotInput::Gesture::Tap) {
    faceDoubleTap.clear();
    timerDoubleTap.clear();
    if (timerMenuOpen) {
      timerMenuOpen = false;
      drawTimerScreen();
    }
    if (event.gesture == StudyBotInput::Gesture::Apps)
      openApps();
    else if (event.gesture == StudyBotInput::Gesture::Controls && !inControlCenter)
      toggleControlCenter();
    else if (event.gesture == StudyBotInput::Gesture::DismissControls && inControlCenter)
      closeControlCenter();
    return;
  }
  if (inControlCenter) {
    faceDoubleTap.clear();
    handleControlCenterTap(event.x, event.y);
  } else if (uiPage != UI_FACE || timerActive) {
    faceDoubleTap.clear();
    handleAppTap(event.x, event.y);
  } else if (faceDoubleTap.tap(event.x, event.y, now)) {
    isBlinking = false;
    isReacting = true;
    reactionStartMs = now;
  }
}

void loop() {
  handleRecordButton();
  recordingTick();

  syncApplyTick();
  controlPanelTick();

  if (WiFi.status() == WL_CONNECTED || setupApActive) {
    server.handleClient();
  }

  if (WiFi.status() == WL_CONNECTED) {
    if (setupApActive) {

      stopSetupPortal();
    }
    if (!mdnsStarted) {

      if (MDNS.begin(MDNS_HOSTNAME)) {
        MDNS.addService("http", "tcp", 80);
        mdnsStarted = true;
        Serial.println("mDNS ready (started late).");
      }
    }
  } else if (wifiEnabled && !setupApActive && millis() - lastWifiCheckAt > 10000) {

    lastWifiCheckAt = millis();
    wifiReconnectCount++;
    Serial.println("WiFi disconnected, retrying...");
    WiFi.reconnect();
  }

  unsigned long now = millis();
  handleTouchInput(now);

  now = millis();
  appUiTick();
  batteryTick(now);

  if (timerActive) {
    unsigned long remainingMs = timerMillisecondsLeft(now);
    if (!remainingMs) {
      applyTimerStop();
      return;
    }

    float remainingF = remainingMs / 1000.0f;
    int seconds = (remainingMs + 999) / 1000;
    int timerPhase = (timerTotalSec > 0) ? (int)(65535.0f * remainingF / timerTotalSec) : 0;
    bool digitsChanged = seconds != lastDrawnTimerSec;
    bool arcMoved = timerPhase != lastDrawnTimerPhase;
    bool rateOk = now - lastTimerDrawMs >= 100;

    if (digitsChanged || (arcMoved && rateOk)) {
      lastDrawnTimerSec = seconds;
      lastDrawnTimerPhase = timerPhase;
      lastTimerDrawMs = now;
      if (!inControlCenter && (uiPage == UI_FACE || (uiPage == UI_LOCAL_TIMER && timerIsLocal)))
        drawTimerScreen(remainingF);
    }

    delay(20);
    return;
  }

  if (inControlCenter || uiPage != UI_FACE) {
    delay(20);
    return;
  }

  if (isReacting) {
    unsigned long elapsed = now - reactionStartMs;

    if (elapsed >= REACTION_DURATION_MS) {
      isReacting = false;
      refreshFace();
      scheduleNextBlink();
    } else if (now - lastBlinkDrawMs < StudyBotFace::FrameIntervalMs) {
      delay(2);
      return;
    } else if (elapsed < 180) {
      float t = StudyBotFace::ease(elapsed / 180.0f);
      drawFace(IDLE_OPENNESS + (WIDE_OPENNESS - IDLE_OPENNESS) * t, false, StudyBotFace::Frame::Reaction);
    } else if (elapsed < 1400) {
      float t = StudyBotFace::ease((elapsed - 180) / 200.0f);
      drawFace(WIDE_OPENNESS + (SQUINT_OPENNESS - WIDE_OPENNESS) * t, true, StudyBotFace::Frame::Reaction);
    } else {
      float t = StudyBotFace::ease((elapsed - 1400) / (float)(REACTION_DURATION_MS - 1400));
      drawFace(SQUINT_OPENNESS + (IDLE_OPENNESS - SQUINT_OPENNESS) * t, false, StudyBotFace::Frame::Reaction);
    }

    lastBlinkDrawMs = now;
    delay(2);
    return;
  }

  if (!isRecording && !touchTracker.active()) {
    if (!isBlinking && (int32_t)(now - nextBlinkAt) >= 0) {
      isBlinking = true;
      blinkStartMs = now;
      lastBlinkDrawMs = now - StudyBotFace::FrameIntervalMs;
    }
    if (isBlinking && now - lastBlinkDrawMs >= StudyBotFace::FrameIntervalMs) {
      lastBlinkDrawMs = now;
      drawIdleAnimation(now - blinkStartMs);
    }
  }

  delay(2);
}
