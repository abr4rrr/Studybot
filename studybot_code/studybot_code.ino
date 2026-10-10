#include "Arduino_GFX_Library.h"
#include "StudyBotInput.h"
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

#define I2S_SPK_DOUT 8
#define SPK_ENABLE_PIN 46
#define ES8311_I2C_ADDR 0x18

#define I2S_SPK_MCLK 16

#define SOUND_ENABLED 1

#define MOTIVATION_INTERVAL_SEC 600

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

const uint16_t BUBBLE_FILL_COLOR = RGB565(180, 220, 245);
const uint16_t BUBBLE_BORDER_COLOR = RGB565(90, 130, 160);
const uint16_t BUBBLE_HIGHLIGHT_COLOR = RGB565(230, 245, 252);

const unsigned long REACTION_DURATION_MS = 1600;

Arduino_DataBus *bus =
    new Arduino_ESP32QSPI(LCD_CS, LCD_SCLK, LCD_SDIO0, LCD_SDIO1, LCD_SDIO2, LCD_SDIO3);

Arduino_CO5300 *gfx = new Arduino_CO5300(bus, LCD_RESET, 0, LCD_WIDTH, LCD_HEIGHT, 6, 0, 0, 0);

Arduino_Canvas *canvas = new Arduino_Canvas(LCD_WIDTH, LCD_HEIGHT, gfx);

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
StudyBotInput::DoubleTap faceDoubleTap;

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
bool timerIsLocal = false, timerPaused = false;
int localTimerMinutes = 25;
String timerSessionId;
void drawCurrentApp();
void drawLocalTimerSetup();
void handleAppTap(int16_t x, int16_t y);
void openApps();
void appBack();
void appUiTick();
void queueCloudTimerStop(const String &sessionId);
void loadPlannerJson(const String &body, bool save);
bool timerActive = false;
long timerRemainingSec = 0;
long timerTotalSec = 0;

long lastMotivationMilestone = 0;

unsigned long nextSnoreMs = 0;
String timerLabel = "FOCUS";
unsigned long timerLastTickMs = 0;
int lastDrawnTimerSec = -1;
int lastDrawnArcDeg = -1;
unsigned long lastTimerDrawMs = 0;

const uint16_t TIMER_ARC_COLOR = RGB565(245, 158, 35);
const uint16_t TIMER_TRACK_COLOR = RGB565(38, 36, 33);
const uint16_t TIMER_TEXT_COLOR = RGB565_WHITE;
const uint16_t TIMER_DIM_COLOR = RGB565(150, 145, 138);

void drawTimerScreen(float remainingF = -1.0f);
void refreshFace();
void scheduleNextBlink();
void drawControlCenter(bool syncFlash);

bool applyEyeMode(const String &value);
void applyTimerState(long remaining, long total, const String &label);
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
const uint8_t BRIGHTNESS_LEVELS[3] = {60, 140, 220};
uint8_t soundLevel = 2;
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

#if SOUND_ENABLED
bool es8311Ready = false;

bool es8311WriteReg(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(ES8311_I2C_ADDR);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

bool es8311Init() {
  bool ok = true;
  ok &= es8311WriteReg(0x00, 0x1F);
  delay(20);
  ok &= es8311WriteReg(0x00, 0x00);
  delay(10);

  ok &= es8311WriteReg(0x01, 0x30);
  ok &= es8311WriteReg(0x02, 0x00);

  ok &= es8311WriteReg(0x03, 0x10);
  ok &= es8311WriteReg(0x04, 0x20);
  ok &= es8311WriteReg(0x05, 0x00);
  ok &= es8311WriteReg(0x06, 0x04);
  ok &= es8311WriteReg(0x07, 0x00);
  ok &= es8311WriteReg(0x08, 0xFF);

  ok &= es8311WriteReg(0x09, 0x0C);
  ok &= es8311WriteReg(0x0A, 0x0C);
  ok &= es8311WriteReg(0x0B, 0x00);
  ok &= es8311WriteReg(0x0C, 0x00);

  ok &= es8311WriteReg(0x10, 0x1F);
  ok &= es8311WriteReg(0x11, 0x7F);

  ok &= es8311WriteReg(0x0D, 0x01);
  ok &= es8311WriteReg(0x0E, 0x02);
  ok &= es8311WriteReg(0x12, 0x00);
  ok &= es8311WriteReg(0x13, 0x10);
  ok &= es8311WriteReg(0x14, 0x1A);
  ok &= es8311WriteReg(0x1C, 0x6A);

  ok &= es8311WriteReg(0x31, 0x00);

  ok &= es8311WriteReg(0x32, 0xBF);
  ok &= es8311WriteReg(0x37, 0x08);

  ok &= es8311WriteReg(0x44, 0x00);
  ok &= es8311WriteReg(0x45, 0x00);

  ok &= es8311WriteReg(0x00, 0x80);
  delay(10);
  return ok;
}

bool i2sInSpeakerMode = false;

bool i2sSetSpeakerMode() {
  if (i2sInSpeakerMode)
    return true;
  micI2S.end();
  micI2S.setPins(I2S_MIC_BCLK, I2S_MIC_WS, I2S_SPK_DOUT, -1, I2S_SPK_MCLK);
  bool ok =
      micI2S.begin(I2S_MODE_STD, REC_SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
  i2sInSpeakerMode = ok;
  if (!ok)
    Serial.println("I2S switch to speaker mode failed.");
  return ok;
}

bool i2sSetMicMode() {
  micI2S.end();
  micI2S.setPins(I2S_MIC_BCLK, I2S_MIC_WS, -1, I2S_MIC_DIN, I2S_MIC_MCLK);
  bool ok =
      micI2S.begin(I2S_MODE_STD, REC_SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
  i2sInSpeakerMode = false;
  if (!ok)
    Serial.println("I2S switch back to mic mode FAILED -- recording will not work until reboot.");
  return ok;
}

uint8_t soundLevelToDacVolume() {
  switch (soundLevel) {
  case 1:
    return 0x80;
  case 2:
    return 0xC8;
  default:
    return 0x00;
  }
}

void playTone(uint16_t freqHz, uint16_t durationMs, uint8_t volumeScale = 255) {
  if (!es8311Ready || soundLevel == 0)
    return;

  if (isRecording)
    return;

  if (!i2sSetSpeakerMode()) {
    i2sSetMicMode();
    return;
  }

  es8311WriteReg(0x00, 0x80);
  delay(5);

  es8311WriteReg(0x32, soundLevelToDacVolume());
  digitalWrite(SPK_ENABLE_PIN, HIGH);
  delay(2);

  const uint32_t totalSamples = (uint32_t)REC_SAMPLE_RATE * durationMs / 1000;
  const uint32_t rampSamples = REC_SAMPLE_RATE * 8 / 1000;
  static int16_t chunk[256];
  uint32_t written = 0;

  while (written < totalSamples) {
    uint32_t n = totalSamples - written;
    if (n > 256)
      n = 256;
    for (uint32_t i = 0; i < n; i++) {
      uint32_t s = written + i;
      float amplitude = 1.0f;
      if (s < rampSamples)
        amplitude = (float)s / rampSamples;
      else if (s > totalSamples - rampSamples)
        amplitude = (float)(totalSamples - s) / rampSamples;
      float sample = sinf(2.0f * PI * freqHz * (float)s / REC_SAMPLE_RATE);
      chunk[i] = (int16_t)(sample * amplitude * 9000.0f * (volumeScale / 255.0f));
    }
    size_t want = n * sizeof(int16_t);

    micI2S.write((uint8_t *)chunk, want);
    written += n;
  }

  delay(8);
  digitalWrite(SPK_ENABLE_PIN, LOW);

  i2sSetMicMode();
}

void playRecordStartSound() {
  playTone(880, 90);
  playTone(1320, 130);
}

void playRecordStopSound() {
  playTone(1320, 90);
  playTone(880, 130);
}

void playSnoreSound() {
  playTone(180, 420, 70);
  playTone(140, 260, 45);
}

void playMotivationSound() {
  playTone(660, 110);
  playTone(880, 110);
  playTone(1100, 180);
}
#else

void playTone(uint16_t freqHz, uint16_t durationMs, uint8_t volumeScale = 255) {}
void playRecordStartSound() {}
void playRecordStopSound() {}
void playSnoreSound() {}
void playMotivationSound() {}
#endif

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

#if SOUND_ENABLED

  pinMode(SPK_ENABLE_PIN, OUTPUT);
  digitalWrite(SPK_ENABLE_PIN, LOW);

  bool switched = i2sSetSpeakerMode();
  es8311Ready = switched && es8311Init();
  i2sSetMicMode();
  if (!es8311Ready) {

    Serial.println("ES8311 speaker codec init failed -- sounds disabled, recording unaffected.");
  } else {
    Serial.println("ES8311 speaker codec ready.");
  }
#endif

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
  canvas->flush();
}

bool startRecording() {
  if (isRecording)
    return true;
  if (!audioHardwareReady) {
    recordAppError = true;
    return false;
  }

  playRecordStartSound();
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

  playRecordStopSound();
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
      String(modeName(currentMode)) +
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
  json += "\"sound_level\":" + String(soundLevel) + ",";
  json += "\"synced\":" + String(isSynced ? "true" : "false") + ",";
  json += "\"planner_loaded\":" + String(plannerEverLoaded ? "true" : "false") + ",";
  json += "\"planner_items\":" + String(plannerItems.size()) + ",";
  json += "\"planner_http_status\":" + String(plannerHttpStatus) + ",";
  json += "\"in_control_center\":" + String(inControlCenter ? "true" : "false") + ",";
  json += "\"timer_active\":" + String(timerActive ? "true" : "false") + ",";
  json += "\"timer_local\":" + String(timerActive && timerIsLocal ? "true" : "false") + ",";
  json += "\"timer_paused\":" + String(timerActive && timerPaused ? "true" : "false") + ",";
  json += "\"timer_remaining\":" + String(timerActive ? timerRemainingSec : 0) + ",";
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

  applyTimerState(remaining, total, label);

  server.send(200, "application/json",
              "{\"timer\":true,\"remaining\":" + String(timerRemainingSec) +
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

#define PILL_Y1 75
#define PILL_Y2 391
#define PILL1_X1 75
#define PILL1_X2 169
#define PILL2_X1 183
#define PILL2_X2 277
#define ICON_X1 291
#define ICON_X2 391
#define ICON_TILE_RADIUS 22
#define ICON1_Y1 75
#define ICON1_Y2 167
#define ICON2_Y1 187
#define ICON2_Y2 279
#define ICON3_Y1 299
#define ICON3_Y2 391

bool hitTest(int16_t x, int16_t y, int16_t x1, int16_t y1, int16_t x2, int16_t y2) {
  return x >= x1 && x <= x2 && y >= y1 && y <= y2;
}

void cycleBrightness() {
  brightnessLevel = (brightnessLevel + 1) % 3;
  gfx->setBrightness(BRIGHTNESS_LEVELS[brightnessLevel]);
}

void cycleSound() { soundLevel = (soundLevel + 1) % 3; }

void toggleWiFiButton() {
  if (WiFi.status() == WL_CONNECTED) {
    WiFi.disconnect(true);
  } else {
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }
}

void fillArcBand(int16_t cx, int16_t cy, int16_t rOuter, int16_t rInner, float startDeg,
                 float endDeg, uint16_t color) {
  const int steps = 8;
  float startRad = startDeg * DEG_TO_RAD;
  float endRad = endDeg * DEG_TO_RAD;
  float stepRad = (endRad - startRad) / steps;
  for (int i = 0; i < steps; i++) {
    float a0 = startRad + stepRad * i;
    float a1 = startRad + stepRad * (i + 1);
    int16_t xo0 = cx + (int16_t)(rOuter * cos(a0)), yo0 = cy + (int16_t)(rOuter * sin(a0));
    int16_t xo1 = cx + (int16_t)(rOuter * cos(a1)), yo1 = cy + (int16_t)(rOuter * sin(a1));
    int16_t xi0 = cx + (int16_t)(rInner * cos(a0)), yi0 = cy + (int16_t)(rInner * sin(a0));
    int16_t xi1 = cx + (int16_t)(rInner * cos(a1)), yi1 = cy + (int16_t)(rInner * sin(a1));
    canvas->fillTriangle(xo0, yo0, xo1, yo1, xi0, yi0, color);
    canvas->fillTriangle(xo1, yo1, xi0, yi0, xi1, yi1, color);
  }
}

void drawArcArrowhead(int16_t cx, int16_t cy, int16_t r, float angleDeg, float sizePx,
                      uint16_t color) {
  float a = angleDeg * DEG_TO_RAD;
  float px = cx + r * cos(a), py = cy + r * sin(a);
  float tx = -sin(a), ty = cos(a);
  float nx = cos(a), ny = sin(a);
  int16_t tipX = (int16_t)(px + tx * sizePx), tipY = (int16_t)(py + ty * sizePx);
  int16_t b1x = (int16_t)(px + nx * sizePx * 0.65f), b1y = (int16_t)(py + ny * sizePx * 0.65f);
  int16_t b2x = (int16_t)(px - nx * sizePx * 0.65f), b2y = (int16_t)(py - ny * sizePx * 0.65f);
  canvas->fillTriangle(tipX, tipY, b1x, b1y, b2x, b2y, color);
}

void drawSunIcon(int16_t cx, int16_t cy, uint16_t color) {
  canvas->fillCircle(cx, cy, 11, color);
  for (int i = 0; i < 8; i++) {
    float angleDeg = i * 45.0f;
    float a = angleDeg * DEG_TO_RAD;
    float pa = a + PI / 2.0f;
    int16_t tipX = cx + (int16_t)(19 * cos(a)), tipY = cy + (int16_t)(19 * sin(a));
    int16_t baseX = cx + (int16_t)(13 * cos(a)), baseY = cy + (int16_t)(13 * sin(a));
    int16_t b1x = baseX + (int16_t)(1.4f * cos(pa)), b1y = baseY + (int16_t)(1.4f * sin(pa));
    int16_t b2x = baseX - (int16_t)(1.4f * cos(pa)), b2y = baseY - (int16_t)(1.4f * sin(pa));
    canvas->fillTriangle(tipX, tipY, b1x, b1y, b2x, b2y, color);
  }
}

void drawSpeakerIcon(int16_t cx, int16_t cy, uint8_t level, uint16_t color) {
  canvas->fillRect(cx - 16, cy - 6, 8, 12, color);
  canvas->fillTriangle(cx - 8, cy - 6, cx - 8, cy + 6, cx + 6, cy - 15, color);
  canvas->fillTriangle(cx - 8, cy + 6, cx + 6, cy - 15, cx + 6, cy + 15, color);
  if (level >= 1)
    fillArcBand(cx + 2, cy, 15, 12, -35, 35, color);
  if (level >= 2)
    fillArcBand(cx + 2, cy, 23, 20, -40, 40, color);
}

void drawWifiIcon(int16_t cx, int16_t cy, uint16_t color) {
  int16_t dotY = cy + 10;
  canvas->fillCircle(cx, dotY, 4, color);
  fillArcBand(cx, dotY, 15, 10, 180, 360, color);
  fillArcBand(cx, dotY, 25, 20, 180, 360, color);
}

void drawSyncIcon(int16_t cx, int16_t cy, uint16_t color) {
  const int16_t r = 20;
  const int16_t thickness = 5;
  fillArcBand(cx, cy, r, r - thickness, -55, 150, color);
  drawArcArrowhead(cx, cy, r - thickness / 2, 150, 8, color);
  fillArcBand(cx, cy, r, r - thickness, 125, 330, color);
  drawArcArrowhead(cx, cy, r - thickness / 2, 330, 8, color);
}

void drawCrossIcon(int16_t cx, int16_t cy, uint16_t color) {
  const int16_t armLen = 16;
  const int16_t halfThickness = 2;
  for (int16_t t = -halfThickness; t <= halfThickness; t++) {
    canvas->drawLine(cx - armLen + t, cy - armLen, cx + armLen + t, cy + armLen, color);
    canvas->drawLine(cx - armLen + t, cy + armLen, cx + armLen + t, cy - armLen, color);
  }
}

void drawLevelPill(int16_t x1, int16_t y1, int16_t x2, int16_t y2, float level,
                   void (*drawIcon)(int16_t, int16_t, uint16_t), uint16_t iconColor) {
  if (level < 0)
    level = 0;
  if (level > 1)
    level = 1;
  int16_t w = x2 - x1, h = y2 - y1;
  int16_t radius = w / 2;

  canvas->fillRoundRect(x1, y1, w, h, radius, RGB565(90, 115, 112));
  int16_t fillH = (int16_t)(h * level);
  if (fillH > 0) {
    canvas->fillRoundRect(x1, y2 - fillH, w, fillH, radius, RGB565(230, 245, 240));
  }
  drawIcon(x1 + w / 2, y2 - 42, iconColor);
}

void drawSpeakerIconWrap(int16_t cx, int16_t cy, uint16_t color) {
  drawSpeakerIcon(cx, cy, soundLevel, color);
}

void drawIconTile(int16_t x1, int16_t y1, int16_t x2, int16_t y2, uint16_t bgColor,
                  void (*drawIcon)(int16_t, int16_t, uint16_t), uint16_t iconColor) {
  canvas->fillRoundRect(x1, y1, x2 - x1, y2 - y1, ICON_TILE_RADIUS, bgColor);
  drawIcon((x1 + x2) / 2, (y1 + y2) / 2, iconColor);
}

void drawControlCenter(bool syncFlash) {
  canvas->fillScreen(BG_COLOR);

  float brightnessLevelFrac = (brightnessLevel + 1) / 3.0f;
  drawLevelPill(PILL1_X1, PILL_Y1, PILL1_X2, PILL_Y2, brightnessLevelFrac, drawSunIcon,
                RGB565(255, 200, 60));

  float soundLevelFrac = (soundLevel + 1) / 3.0f;
  drawLevelPill(PILL2_X1, PILL_Y1, PILL2_X2, PILL_Y2, soundLevelFrac, drawSpeakerIconWrap,
                RGB565(120, 200, 240));

  bool wifiOn = WiFi.status() == WL_CONNECTED;
  drawIconTile(ICON_X1, ICON1_Y1, ICON_X2, ICON1_Y2,
               wifiOn ? RGB565(70, 140, 230) : RGB565(110, 110, 110), drawWifiIcon, RGB565_WHITE);

  uint16_t syncBg = syncFlash  ? RGB565(245, 245, 245)
                    : isSynced ? RGB565(40, 200, 100)
                               : RGB565(225, 70, 70);
  drawIconTile(ICON_X1, ICON2_Y1, ICON_X2, ICON2_Y2, syncBg, drawSyncIcon, RGB565_WHITE);

  drawIconTile(ICON_X1, ICON3_Y1, ICON_X2, ICON3_Y2, RGB565(75, 78, 85), drawCrossIcon,
               RGB565_WHITE);

  flushFrame();
}

void triggerSync() {
  if (syncTaskHandle)
    xTaskNotifyGive(syncTaskHandle);
  drawControlCenter(true);
  delay(150);
  drawControlCenter(false);
}

void closeControlCenter() {
  inControlCenter = false;
  drawCurrentApp();
  scheduleNextBlink();
}

void handleControlCenterTap(int16_t x, int16_t y) {
  if (hitTest(x, y, PILL1_X1, PILL_Y1, PILL1_X2, PILL_Y2)) {
    cycleBrightness();
    drawControlCenter(false);
  } else if (hitTest(x, y, PILL2_X1, PILL_Y1, PILL2_X2, PILL_Y2)) {
    cycleSound();
    drawControlCenter(false);
  } else if (hitTest(x, y, ICON_X1, ICON1_Y1, ICON_X2, ICON1_Y2)) {
    toggleWiFiButton();
    drawControlCenter(false);
  } else if (hitTest(x, y, ICON_X1, ICON2_Y1, ICON_X2, ICON2_Y2)) {
    triggerSync();
  } else if (hitTest(x, y, ICON_X1, ICON3_Y1, ICON_X2, ICON3_Y2)) {
    closeControlCenter();
  } else {

    closeControlCenter();
  }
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
    drawControlCenter(false);
  }
}

void drawEye(int16_t cx, int16_t cy, int16_t openness) {
  canvas->fillCircle(cx, cy, EYE_RADIUS, eyeColor);
  canvas->fillCircle(cx, cy - openness, EYE_RADIUS, BG_COLOR);
}

void drawSparkle(int16_t x, int16_t y, int16_t size) {
  canvas->drawFastHLine(x - size, y, size * 2 + 1, eyeColor);
  canvas->drawFastVLine(x, y - size, size * 2 + 1, eyeColor);
}

void drawFace(int16_t openness, bool sparkles) {
  canvas->fillScreen(BG_COLOR);

  int16_t leftX = LCD_WIDTH / 2 - EYE_OFFSET_X;
  int16_t rightX = LCD_WIDTH / 2 + EYE_OFFSET_X;

  drawEye(leftX, EYE_CENTER_Y, openness);
  drawEye(rightX, EYE_CENTER_Y, openness);

  if (sparkles) {
    if (random(3) == 0)
      drawSparkle(leftX - EYE_RADIUS - 16, EYE_CENTER_Y - EYE_RADIUS - 4, 5);
    if (random(3) == 0)
      drawSparkle(rightX + EYE_RADIUS + 16, EYE_CENTER_Y - EYE_RADIUS - 4, 5);
    if (random(3) == 0)
      drawSparkle(LCD_WIDTH / 2, EYE_CENTER_Y - EYE_RADIUS - 30, 4);
  }

  flushFrame();
}

void drawSleepyEye(int16_t cx, int16_t cy, float scale, int16_t xOffset) {
  int16_t barW = (int16_t)(EYE_RADIUS * 1.7f * scale);
  int16_t barH = (int16_t)(26 * scale);
  if (barH < 2)
    barH = 2;
  int16_t drawCx = cx + xOffset;
  canvas->fillRoundRect(drawCx - barW / 2, cy - barH / 2, barW, barH, barH / 2, SLEEPY_EYE_COLOR);
}

void drawAngryEye(int16_t cx, int16_t cy, float scale, int16_t xOffset) {
  int16_t r = (int16_t)(EYE_RADIUS * scale);
  int16_t drawCx = cx + xOffset;
  canvas->fillCircle(drawCx, cy, r, ANGRY_EYE_BORDER);
  canvas->fillCircle(drawCx, cy, r - 5, ANGRY_EYE_FILL);
  canvas->fillRect(drawCx - r - 2, cy - r - 2, (r + 2) * 2, r + 2, BG_COLOR);
}

void drawUrgentEye(int16_t cx, int16_t cy, float scale, float widthFactor) {
  int16_t h = (int16_t)(2 * EYE_RADIUS * scale);
  int16_t w = (int16_t)(h * widthFactor);
  if (w < 6)
    w = 6;
  int16_t radius = min(w, h) / 2;
  canvas->fillRoundRect(cx - w / 2, cy - h / 2, w, h, radius, URGENT_EYE_COLOR);
}

void drawTeardrop(int16_t cx, int16_t cy, int16_t rr, uint16_t color) {
  if (rr < 2)
    return;
  canvas->fillCircle(cx, cy, rr, color);
  float baseAngle1 = 190.0f * DEG_TO_RAD;
  float baseAngle2 = 250.0f * DEG_TO_RAD;
  float tipAngle = 220.0f * DEG_TO_RAD;
  int16_t b1x = cx + (int16_t)(rr * cos(baseAngle1));
  int16_t b1y = cy + (int16_t)(rr * sin(baseAngle1));
  int16_t b2x = cx + (int16_t)(rr * cos(baseAngle2));
  int16_t b2y = cy + (int16_t)(rr * sin(baseAngle2));
  int16_t tipX = cx + (int16_t)(rr * 2.0f * cos(tipAngle));
  int16_t tipY = cy + (int16_t)(rr * 2.0f * sin(tipAngle));
  canvas->fillTriangle(b1x, b1y, b2x, b2y, tipX, tipY, color);
}

void drawSnoreBubble(int16_t cx, int16_t cy, float growT) {
  if (growT <= 0.03f)
    return;
  const float maxRadius = 26.0f;
  int16_t r = (int16_t)(maxRadius * growT);
  if (r < 2)
    return;

  drawTeardrop(cx, cy, r + 2, BUBBLE_BORDER_COLOR);
  drawTeardrop(cx, cy, r, BUBBLE_FILL_COLOR);

  if (r > 6) {
    canvas->fillCircle(cx + r / 3, cy - r / 4, max(2, r / 5), BUBBLE_HIGHLIGHT_COLOR);
  }
}

void drawStyledFace(EyeMode m, float scale) {
  canvas->fillScreen(BG_COLOR);

  int16_t leftX = LCD_WIDTH / 2 - EYE_OFFSET_X;
  int16_t rightX = LCD_WIDTH / 2 + EYE_OFFSET_X;

  switch (m) {
  case MODE_RELAXED:
    drawSleepyEye(leftX, EYE_CENTER_Y, scale, 0);
    drawSleepyEye(rightX, EYE_CENTER_Y, scale, 0);
    break;
  case MODE_ANGRY:
    drawAngryEye(leftX, EYE_CENTER_Y, scale, 0);
    drawAngryEye(rightX, EYE_CENTER_Y, scale, 0);
    break;
  case MODE_URGENT:
    drawUrgentEye(leftX, EYE_CENTER_Y, scale, 1.0f);
    drawUrgentEye(rightX, EYE_CENTER_Y, scale, 1.0f);
    break;
  default:
    break;
  }

  flushFrame();
}

void drawCenteredText(const char *text, int16_t cy, uint8_t size, uint16_t color) {
  int16_t w = (int16_t)(strlen(text) * 6 * size);
  canvas->setTextColor(color);
  canvas->setTextSize(size);
  canvas->setCursor(LCD_WIDTH / 2 - w / 2, cy);
  canvas->print(text);
}

uint16_t timerBlend(uint16_t foreground, uint16_t background, uint8_t alpha) {
  uint16_t inverse = 255 - alpha;
  uint16_t r = (((foreground >> 11) * alpha + (background >> 11) * inverse) / 255);
  uint16_t g = ((((foreground >> 5) & 63) * alpha + ((background >> 5) & 63) * inverse) / 255);
  uint16_t b = (((foreground & 31) * alpha + (background & 31) * inverse) / 255);
  return (r << 11) | (g << 5) | b;
}
int timerFrameIndex(int x, int y) {
  // Direct framebuffer drawing must keep the canvas's existing orientation.
  switch (SCREEN_ROTATION) {
  case 1:
    return x * LCD_HEIGHT + LCD_HEIGHT - 1 - y;
  case 2:
    return (LCD_HEIGHT - 1 - y) * LCD_WIDTH + LCD_WIDTH - 1 - x;
  case 3:
    return (LCD_WIDTH - 1 - x) * LCD_HEIGHT + y;
  default:
    return y * LCD_WIDTH + x;
  }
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
               size_t count, uint16_t color, int maxWidth = 268, bool centered = true) {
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
void drawTimerScreen(float remainingF) {
  canvas->fillScreen(BG_COLOR);
  long remaining = timerRemainingSec < 0 ? 0 : timerRemainingSec;
  float arcSeconds = (remainingF >= 0.0f) ? remainingF : (float)remaining;
  float fraction = timerTotalSec > 0 ? constrain(arcSeconds / timerTotalSec, 0.0f, 1.0f) : 0;
  uint16_t phase = (uint16_t)(fraction * 65535);
  uint16_t *frame = canvas->getFramebuffer();
  for (const auto &pixel : timerRingPixels) {
    uint16_t color = fraction > 0 && pixel.phase <= phase ? TIMER_ARC_COLOR : TIMER_TRACK_COLOR;
    int index = timerFrameIndex(pixel.offset % LCD_WIDTH, pixel.offset / LCD_WIDTH);
    frame[index] = timerBlend(color, BG_COLOR, pixel.alpha);
  }
  if (fraction > 0 && fraction < 1) {
    float angle = -PI / 2 + 2 * PI * fraction;
    timerCircle(233, 26, 3, TIMER_ARC_COLOR);
    timerCircle(233 + 148 * cosf(angle), 174 + 148 * sinf(angle), 3, TIMER_ARC_COLOR);
  }
  char clock[12];
  snprintf(clock, sizeof(clock), "%02ld:%02ld", remaining / 60, remaining % 60);
  timerText(clock, 233, 210, timerDigits, sizeof(timerDigits) / sizeof(TimerGlyph), TIMER_TEXT_COLOR);
  const char *label = timerPaused ? "PAUSED" : timerIsLocal ? "OFFLINE" : timerLabel.c_str();
  timerText(label, 233, 247, timerLabels, sizeof(timerLabels) / sizeof(TimerGlyph), TIMER_DIM_COLOR);
  timerCircle(133, 377, 44, RGB565(55, 55, 58));
  timerCircle(133, 377, 41, RGB565(40, 40, 42));
  timerCircle(333, 377, 44, RGB565(74, 51, 15));
  timerCircle(333, 377, 41, RGB565(38, 28, 12));
  timerText(timerIsLocal ? "Cancel" : "Stop", 133, 383, timerLabels,
            sizeof(timerLabels) / sizeof(TimerGlyph), TIMER_TEXT_COLOR);
  timerText(timerIsLocal ? (timerPaused ? "Resume" : "Pause") : "Reset", 333, 383,
            timerLabels, sizeof(timerLabels) / sizeof(TimerGlyph), TIMER_ARC_COLOR);
  flushFrame();
  canvas->setTextSize(1);
}

void refreshFace() {
  if (inControlCenter) {
    drawControlCenter(false);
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
    drawStyledFace(currentMode, 1.0f);
  }
}

void drawIdleAnimation(unsigned long elapsed) {
  unsigned long duration = currentMode == MODE_RELAXED ? 900 : 300;
  if (elapsed >= duration) {
    refreshFace();
    scheduleNextBlink();
    return;
  }
  float closure = elapsed < 100   ? elapsed / 100.0f
                  : elapsed < 150 ? 1.0f
                                  : 1.0f - (elapsed - 150) / 150.0f;
  if (currentMode == MODE_SLEEPY) {
    drawFace(lerp(IDLE_OPENNESS, BLINK_OPENNESS, closure), false);
    return;
  }
  int16_t leftX = LCD_WIDTH / 2 - EYE_OFFSET_X;
  int16_t rightX = LCD_WIDTH / 2 + EYE_OFFSET_X;
  const int16_t offsets[] = {10, -10, 6, -6, 0};
  canvas->fillScreen(BG_COLOR);
  if (currentMode == MODE_URGENT) {
    drawUrgentEye(leftX, EYE_CENTER_Y, 1.0f, 1.0f - 0.7f * closure);
    drawUrgentEye(rightX, EYE_CENTER_Y, 1.0f, 1.0f - 0.7f * closure);
  } else if (currentMode == MODE_ANGRY) {
    int16_t offset = offsets[elapsed / 60];
    drawAngryEye(leftX, EYE_CENTER_Y, 1.0f, offset);
    drawAngryEye(rightX, EYE_CENTER_Y, 1.0f, offset);
  } else {
    int16_t offset = elapsed >= 600 ? offsets[(elapsed - 600) / 60] : 0;
    drawSleepyEye(leftX, EYE_CENTER_Y, 1.0f, offset);
    drawSleepyEye(rightX, EYE_CENTER_Y, 1.0f, offset);
    if (elapsed < 520)
      drawSnoreBubble(LCD_WIDTH / 2 + 40, EYE_CENTER_Y + 90, min(1.0f, elapsed / 400.0f));
  }
  flushFrame();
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
  bool timerActive;
  long timerRemaining;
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

  if (!inControlCenter && !isReacting && uiPage == UI_FACE) {
    refreshFace();
  }
  return true;
}

void applyTimerState(long remaining, long total, const String &label) {

  if (!timerActive) {
    long alreadyElapsed = total - remaining;
    lastMotivationMilestone = alreadyElapsed > 0 ? alreadyElapsed / MOTIVATION_INTERVAL_SEC : 0;
  }

  timerActive = true;
  timerRemainingSec = remaining;
  timerTotalSec = total;
  timerLabel = label;
  timerLastTickMs = millis();
  lastDrawnTimerSec = -1;
  lastDrawnArcDeg = -1;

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
  lastDrawnTimerSec = -1;
  lastDrawnArcDeg = -1;
  if (!inControlCenter) {
    refreshFace();
    scheduleNextBlink();
  }
}

char pendingStopSession[65] = "";
String dismissedTimerSession;
String pendingPlannerJson;
bool plannerResultPending = false;
unsigned long lastPlannerFetchMs = 0;
String lastPlannerJson;
void queueCloudTimerStop(const String &sessionId) {
  dismissedTimerSession = sessionId;
  if (syncMutex && xSemaphoreTake(syncMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    sessionId.toCharArray(pendingStopSession, sizeof(pendingStopSession));
    xSemaphoreGive(syncMutex);
  }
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
void deviceExtrasTick() {

  static WiFiClientSecure client;
  static bool configured = false;
  if (!configured && syncUsesTls()) {
    configureTlsClient(client);
    configured = true;
  }
  char stopSession[65] = "";
  if (xSemaphoreTake(syncMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    strlcpy(stopSession, pendingStopSession, sizeof(stopSession));
    xSemaphoreGive(syncMutex);
  }
  HTTPClient extra;
  extra.setTimeout(SYNC_HTTP_TIMEOUT_MS);
  extra.setConnectTimeout(SYNC_HTTP_TIMEOUT_MS);
  if (stopSession[0]) {
    String url = String(SYNC_BASE_URL) + "/api/device/timer/stop";
    bool opened = syncUsesTls() ? extra.begin(client, url) : extra.begin(url);
    if (opened) {
      extra.addHeader("Authorization", String("Bearer ") + DEVICE_SECRET);
      extra.addHeader("Content-Type", "application/json");
      int code = extra.POST(String("{\"session_id\":\"") + stopSession + "\"}");
      if (code == 200 && xSemaphoreTake(syncMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (strcmp(pendingStopSession, stopSession) == 0)
          pendingStopSession[0] = '\0';
        xSemaphoreGive(syncMutex);
      }
      extra.end();
    }
  }
  if (lastPlannerFetchMs && millis() - lastPlannerFetchMs < 30000)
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

unsigned long uploadsCompleted = 0;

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
  uploadsCompleted++;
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

    deviceExtrasTick();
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
        s.timerRemaining = extractJsonNumberValue(body, "remaining", 0);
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
      drawControlCenter(false);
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
    timerSessionId = String(s.sessionId);
    timerPaused = false;
    applyTimerState(s.timerRemaining, s.timerTotal, String(s.timerLabel));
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
void appText(const String &value, int x, int y, int size, uint16_t color, int maxChars = 0) {
  String text = screenText(value);
  if (maxChars && text.length() > (unsigned)maxChars)
    text = text.substring(0, maxChars - 2) + "..";
  canvas->setTextWrap(false);
  canvas->setTextColor(color);
  canvas->setTextSize(size);
  canvas->setCursor(x, y);
  canvas->print(text);
}
void appHeader(const char *title, const char *subtitle) {
  canvas->fillScreen(BG_COLOR);
  canvas->drawLine(99, 65, 115, 50, RGB565_WHITE);
  canvas->drawLine(99, 65, 115, 80, RGB565_WHITE);
  drawCenteredText(title, 40, 3, RGB565_WHITE);
  drawCenteredText(subtitle, 82, 2, TIMER_DIM_COLOR);
}
void appButton(int x, int y, int w, const char *label, uint16_t color) {
  canvas->fillRoundRect(x, y, w, 48, 20, color);
  int len = strlen(label) * 12;
  appText(label, x + (w - len) / 2, y + 16, 2, RGB565_WHITE);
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
  appHeader("Record class", "BOOT is a shortcut");
  uint16_t red = RGB565(238, 74, 99);
  canvas->fillCircle(233, 166, 42, red);
  if (isRecording)
    canvas->fillRoundRect(217, 150, 32, 32, 4, RGB565_WHITE);
  else
    canvas->fillCircle(233, 166, 14, RGB565_WHITE);
  long seconds = isRecording ? (millis() - recordingStartMs) / 1000 : 0;
  char clock[16];
  snprintf(clock, sizeof(clock), "%02ld:%02ld", seconds / 60, seconds % 60);
  drawCenteredText(clock, 225, 5, RGB565_WHITE);
  drawCenteredText(isRecording ? "Recording to SD" : "Ready to record", 279, 2, TIMER_DIM_COLOR);
  appButton(119, 326, 228, isRecording ? "Stop recording" : "Record", red);
  drawCenteredText(recordAppError ? "Check mic / SD card" : "Tap to start or stop", 400, 2,
                   TIMER_DIM_COLOR);
  finishAppFrame();
}
void drawLocalTimerSetup() {
  appHeader("Offline timer", "No WiFi needed");
  char clock[12];
  snprintf(clock, sizeof(clock), "%02d:00", localTimerMinutes);
  drawCenteredText(clock, 161, 7, RGB565_WHITE);
  appButton(102, 247, 100, "-1", RGB565(51, 54, 63));
  appButton(264, 247, 100, "+1", RGB565(51, 54, 63));
  bool webRunning = timerActive && !timerIsLocal;
  appButton(131, 326, 204, webRunning ? "Web running" : "Start",
            webRunning ? RGB565(65, 67, 74) : RGB565(216, 133, 23));
  drawCenteredText(webRunning ? "Stop website timer first" : "1 to 180 minutes", 401, 2,
                   TIMER_DIM_COLOR);
  finishAppFrame();
}
void drawPlannerApp() {
  appHeader("Reminders", plannerEverLoaded
                             ? (plannerOnline ? "Assignments & exams" : "Saved list - offline")
                             : "Waiting for sync");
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
    drawCenteredText(message, 213, 2, RGB565_WHITE);
  }
  for (int row = 0; row < 3; row++) {
    int index = plannerPage * 3 + row;
    if (index >= (int)plannerItems.size())
      break;
    const PlannerItem &item = plannerItems[index];
    int y = 119 + row * 83;
    uint16_t color = item.exam ? RGB565(246, 159, 37) : RGB565(72, 173, 229);
    canvas->fillRoundRect(68, y, 330, 73, 15, RGB565(22, 24, 31));
    appText((item.exam ? "EXAM " : "DUE ") + item.date, 84, y + 8, 2, color, 24);
    appText(item.subject + ": " + item.title, 84, y + 36, 2, RGB565_WHITE, 24);
  }
  appButton(96, 381, 80, "<", RGB565(51, 54, 63));
  appButton(290, 381, 80, ">", RGB565(51, 54, 63));
  appText(String(plannerPage + 1) + "/" + String(pages), 209, 397, 2, RGB565_WHITE, 6);
  finishAppFrame();
}
std::vector<String> detailLines;
void wrapDetailText(const String &value) {
  String text = screenText(value);
  while (text.length()) {
    int cut = min(24, (int)text.length());
    if (cut < (int)text.length()) {
      int space = text.lastIndexOf(' ', cut);
      if (space > 8)
        cut = space;
    }
    detailLines.push_back(text.substring(0, cut));
    text = text.substring(cut);
    text.trim();
  }
}
void drawPlannerDetail() {
  if (plannerDetailIndex < 0 || plannerDetailIndex >= (int)plannerItems.size()) {
    uiPage = UI_PLANNER;
    drawPlannerApp();
    return;
  }
  const PlannerItem &item = plannerItems[plannerDetailIndex];
  appHeader(item.exam ? "Exam" : "Reminder", item.date.c_str());
  detailLines.clear();
  wrapDetailText(item.subject);
  wrapDetailText(item.title);
  wrapDetailText(item.notes);
  int pages = max(1, (int)(detailLines.size() + 6) / 7);
  detailPage = constrain(detailPage, 0, pages - 1);
  for (int row = 0; row < 7; row++) {
    int index = detailPage * 7 + row;
    if (index >= (int)detailLines.size())
      break;
    appText(detailLines[index], 88, 128 + row * 30, 2, RGB565_WHITE);
  }
  appButton(96, 381, 80, "<", RGB565(51, 54, 63));
  appButton(290, 381, 80, ">", RGB565(51, 54, 63));
  appText(String(detailPage + 1) + "/" + String(pages), 209, 397, 2, RGB565_WHITE);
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
void stopTimerFromTouch(bool reset) {
  bool wasLocal = timerIsLocal;
  if (!wasLocal && timerSessionId.length())
    queueCloudTimerStop(timerSessionId);
  applyTimerStop();
  if (wasLocal) {
    uiPage = UI_LOCAL_TIMER;
    drawLocalTimerSetup();
  } else {
    uiPage = UI_FACE;
    refreshFace();
  }
}
void handleAppTap(int16_t x, int16_t y) {
  if ((uiPage == UI_FACE || (uiPage == UI_LOCAL_TIMER && timerIsLocal)) && timerActive) {
    int dy = y - 377, leftDx = x - 133, rightDx = x - 333;
    if (leftDx * leftDx + dy * dy <= 48 * 48) {
      stopTimerFromTouch(false);
      return;
    }
    if (rightDx * rightDx + dy * dy <= 48 * 48) {
      if (timerIsLocal) {
        timerPaused = !timerPaused;
        timerLastTickMs = millis();
        drawTimerScreen();
      } else
        stopTimerFromTouch(true);
      return;
    }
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
  } else if (uiPage == UI_RECORD && hitTest(x, y, 119, 326, 347, 374)) {
    if (isRecording) {
      stopRecording("Record app");
      recordAppError = false;
    } else {
      recordAppError = !audioHardwareReady || !startRecording();
    }
    drawRecordApp();
  } else if (uiPage == UI_LOCAL_TIMER) {
    if (y >= 247 && y <= 295) {
      if (x >= 102 && x <= 202)
        localTimerMinutes = max(1, localTimerMinutes - 1);
      if (x >= 264 && x <= 364)
        localTimerMinutes = min(180, localTimerMinutes + 1);
      drawLocalTimerSetup();
    } else if (hitTest(x, y, 131, 326, 335, 374) && !timerActive) {
      timerIsLocal = true;
      timerPaused = false;
      applyTimerState(localTimerMinutes * 60, localTimerMinutes * 60, "OFFLINE");
    }
  } else if (uiPage == UI_PLANNER) {
    if (y >= 381 && y <= 429) {
      if (x < 190)
        plannerPage = max(0, plannerPage - 1);
      if (x > 276)
        plannerPage = min(max(0, (int)(plannerItems.size() - 1) / 3), plannerPage + 1);
      drawPlannerApp();
    } else if (y >= 119 && y < 368) {
      int index = plannerPage * 3 + (y - 119) / 83;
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

  playTone(1046, 120);

  if (!canvas->begin()) {
    Serial.println(
        "Display init failed. Check Tools > PSRAM is set to 'OPI PSRAM', and check wiring.");
    while (1)
      delay(1000);
  }
  canvas->setRotation(SCREEN_ROTATION);
  gfx->setBrightness(BRIGHTNESS_LEVELS[brightnessLevel]);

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

void snoreTick() {
  unsigned long now = millis();

  if (isRecording || timerActive || isReacting || inControlCenter || uiPage != UI_FACE ||
      touchTracker.active() || currentMode != MODE_RELAXED || soundLevel == 0) {
    nextSnoreMs = 0;
    return;
  }

  if (nextSnoreMs == 0) {
    nextSnoreMs = now + random(25000, 45000);
    return;
  }

  if (now >= nextSnoreMs) {
    playSnoreSound();
    nextSnoreMs = now + random(25000, 45000);
  }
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
  StudyBotInput::Event event = touchTracker.sample(present, x, y, now);
  if (touchTracker.active() && isBlinking) {
    isBlinking = false;
    refreshFace();
    scheduleNextBlink();
  }
  if (event.gesture == StudyBotInput::Gesture::None)
    return;
  if (event.gesture != StudyBotInput::Gesture::Tap) {
    faceDoubleTap.clear();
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
  snoreTick();

  syncApplyTick();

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
  } else if (!setupApActive && millis() - lastWifiCheckAt > 10000) {

    lastWifiCheckAt = millis();
    wifiReconnectCount++;
    Serial.println("WiFi disconnected, retrying...");
    WiFi.reconnect();
  }

  unsigned long now = millis();
  handleTouchInput(now);

  now = millis();
  appUiTick();

  if (timerActive) {
    unsigned long sinceTick = timerPaused ? 0 : now - timerLastTickMs;

    float remainingF = (float)timerRemainingSec - (sinceTick / 1000.0f);
    if (remainingF < 0.0f)
      remainingF = 0.0f;

    if (sinceTick >= 1000) {
      long wholeSeconds = sinceTick / 1000;
      timerRemainingSec -= wholeSeconds;
      timerLastTickMs += wholeSeconds * 1000UL;
      if (timerRemainingSec < 0)
        timerRemainingSec = 0;

      long elapsed = timerTotalSec - timerRemainingSec;
      long milestone = elapsed / MOTIVATION_INTERVAL_SEC;
      if (milestone > lastMotivationMilestone && timerRemainingSec > 60) {
        lastMotivationMilestone = milestone;
        playMotivationSound();
      }
    }

    int arcDeg = (timerTotalSec > 0) ? (int)(65535.0f * remainingF / timerTotalSec) : 0;
    bool digitsChanged = (timerRemainingSec != lastDrawnTimerSec);
    bool arcMoved = (arcDeg != lastDrawnArcDeg);
    bool rateOk = (now - lastTimerDrawMs >= 80);

    if (digitsChanged || (arcMoved && rateOk)) {
      lastDrawnTimerSec = timerRemainingSec;
      lastDrawnArcDeg = arcDeg;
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
    } else if (elapsed < 180) {
      float t = elapsed / 180.0f;
      drawFace(lerp(IDLE_OPENNESS, WIDE_OPENNESS, t), false);
    } else if (elapsed < 1400) {
      float t = (elapsed - 180) / 200.0f;
      drawFace(lerp(WIDE_OPENNESS, SQUINT_OPENNESS, t), true);
    } else {
      float t = (elapsed - 1400) / (float)(REACTION_DURATION_MS - 1400);
      drawFace(lerp(SQUINT_OPENNESS, IDLE_OPENNESS, t), false);
    }

    delay(25);
    return;
  }

  if (!isRecording && !touchTracker.active()) {
    if (!isBlinking && (int32_t)(now - nextBlinkAt) >= 0) {
      isBlinking = true;
      blinkStartMs = now;
      lastBlinkDrawMs = now - 30;
    }
    if (isBlinking && now - lastBlinkDrawMs >= 30) {
      lastBlinkDrawMs = now;
      drawIdleAnimation(now - blinkStartMs);
    }
  }

  delay(20);
}
