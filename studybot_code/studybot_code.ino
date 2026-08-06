/*
  ------------------------------------------------------------------
  Animated Robot Eyes — Waveshare ESP32-S3-Touch-AMOLED-1.75
  ------------------------------------------------------------------
  - Two white crescent "content" eyes on black, matching your
    reference image
  - Blinks automatically every few seconds, at random intervals
  - Touch the screen anywhere -> eyes widen in surprise, then squint
    into a happy/ticklish squeeze with a few sparkles, then ease
    back to normal

  BEFORE YOU UPLOAD — Arduino IDE settings (Tools menu):
    1. Board        : "ESP32S3 Dev Module"
    2. PSRAM         : "OPI PSRAM"   <-- REQUIRED, see note below
    3. Flash Size    : 16MB (or whatever your board actually has)
    4. USB CDC On Boot: Enabled (so Serial prints show up)

  LIBRARIES — copy these two folders into your Arduino/libraries
  folder (from inside the zip you sent me, under
  examples/Arduino-v3.3.5/libraries/):
    - GFX_Library_for_Arduino
    - SensorLib
  Use these exact bundled copies rather than versions from the
  Library Manager — they're the ones Waveshare tested against this
  panel and touch chip.

  WIFI — fill in WIFI_SSID / WIFI_PASSWORD below with your home
  network's credentials before uploading. Once connected, the board
  prints its IP address over Serial (115200 baud), and is also reachable
  at http://studybot.local/ via mDNS (handy since DHCP can hand out a
  different IP after a router reboot) -- see MDNS_HOSTNAME below to
  change the name.

  API KEY — /mode changes device state, so it requires the API_KEY
  defined below (send it as ?key=... or a "key" field in the JSON body).
  Change API_KEY to your own value before relying on this. Note this is
  plain-text HTTP, so it's a deterrent against other devices/apps on your
  WiFi, not real security -- and the built-in test page at "/" bakes the
  key into its page source so its buttons can call the API.

  HTTP ENDPOINTS (once connected) — CORS-enabled, so a web app running on
  another device/origin (laptop, phone) can call these directly:
    GET  /            live status page with test buttons for each mode
    GET  /status       JSON: mode, ip, hostname, uptime, wifi (connected/
                        rssi/reconnect count), free/min heap, brightness,
                        sound level, sync status -- no key required (read-only)
    GET  /mode?mode=relaxed|sleepy|angry|urgent&key=...   sets the eye mode
    POST /mode          same thing, body as either:
                          - form: mode=urgent&key=...
                          - JSON: {"mode":"urgent","key":"..."}
                        (the old ?value=... query param still works too,
                        for anything already using it)
    POST /record/start   starts a new recording (key required, same as /mode)
    POST /record/stop     stops it and finalizes the WAV header (key required)
    GET  /files?key=...           lists recorded lecture_*.wav files on the
                                   SD card with their sizes (key required --
                                   these are your actual lecture recordings)
    GET  /files/<name>?key=...    streams one WAV file back over HTTP, e.g.
                                   /files/lecture_1.wav -- this is what
                                   transcribe.py's fetch_from_device() calls
    DELETE /files/<name>?key=...  deletes a WAV after it's been synced, so
                                   the SD card doesn't fill up with lectures
                                   that are already transcribed

  AUDIO RECORDING (Phase 3) — press the onboard BOOT button to start/stop a
  recording, or trigger it remotely via /record/start and /record/stop.
  Recordings are written straight to the TF card as numbered WAV files
  (/lecture_1.wav, /lecture_2.wav, ...) at 16kHz/16-bit mono -- deliberately
  the same format Whisper wants as input later in Phase 3, so no conversion
  step is needed on the laptop side. A small red dot appears on screen while
  recording. Needs a FAT32-formatted TF card inserted before power-up.
  The mic hardware (ES7210 codec) is genuinely finicky silicon -- if
  recordings come out silent, garbled, or the serial log shows an ES7210
  or SD init failure, that's the first thing to debug together rather than
  a sign something else is broken.

  CONTROL CENTER — double-tap anywhere, or hold for 5s, to open it: two
  tall pill sliders (Brightness, Sound) on the left, three square icon
  tiles (WiFi, Sync, Close) stacked on the right. Once open, a single tap
  presses a button; tapping the gap between buttons (or double-tapping
  / holding 5s again, or tapping the Close tile) closes it.
  Brightness and Sound are fully functional 3-level sliders. WiFi toggles
  the radio. Sync is a placeholder for now (no backend to sync with yet)
  — it flips a synced/not-synced state (green/red) so the visual is wired
  up and ready to hook up to a real sync call later.

  WHY A FULL-CANVAS REDRAW:
  The CO5300 panel only accepts screen updates that start on an even
  pixel and are an even width/height — that's what the black-line
  glitches were. Everything here is drawn into an off-screen Canvas
  in PSRAM and flushed as one full 466x466 frame each time (0 and 466
  are both even), so that problem can't happen.
  ------------------------------------------------------------------
*/

#include "Arduino_GFX_Library.h"
#include "TouchDrvCSTXXX.hpp"
#include <Wire.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>  // built into the ESP32 core -- no extra library install needed
#include <ESP_I2S.h>  // mic input (Arduino-ESP32 core 3.x+)
#include <SPI.h>
#include <SD.h>
#include <HTTPClient.h>       // outbound polling of the backend (see SYNC section)
#include <WiFiClientSecure.h> // TLS, needed because Render serves HTTPS only
#include <Preferences.h>  // NVS -- survives reboot AND reflash, unlike RAM

// Private / per-setup values: WiFi credentials, the two API keys, and the
// backend URL. Gitignored -- see secrets.h.example for the template. Kept out
// of this file because this file has to live in a public repository, and a
// credential that reaches git history cannot be taken back out of it.
#include "secrets.h"

// ---------------- Pins (from Mylibrary/pin_config.h) ----------------
#define LCD_SDIO0 4
#define LCD_SDIO1 5
#define LCD_SDIO2 6
#define LCD_SDIO3 7
#define LCD_SCLK 38
#define LCD_CS 12
#define LCD_RESET 39
#define LCD_WIDTH 466
#define LCD_HEIGHT 466

// Physical mounting rotation for the printed enclosure. 0/1/2/3 = 0°/90°/180°/270°.
// IMPORTANT: this is applied to the Canvas (software framebuffer) below, not
// the CO5300 panel driver -- the CO5300 hardware genuinely cannot do a true
// 90°/270° rotation (its driver only supports mirroring), which is why an
// earlier attempt to rotate at the panel level did nothing useful and threw
// a stray artifact on screen. The Canvas class rotates in software instead
// (see canvas->setRotation() in setup(), and touchToLogical() below which
// un-rotates touch input to match).
// Set to 1 as a first attempt at the 90° turn needed to sit right in the
// print. If the eyes still look sideways or mirrored, change this single
// number to 3 (the other 90° direction) and re-upload.
#define SCREEN_ROTATION 1

#define IIC_SDA 15
#define IIC_SCL 14
#define TP_INT 11
#define TP_RESET 40

// ---------------- Audio recording pins (Phase 3) ----------------
// Confirmed against the board schematic + Waveshare's own ESPHome config --
// this is the onboard dual-mic array (ES7210 codec) and TF card slot.
#define I2S_MIC_BCLK 9
#define I2S_MIC_WS 45
#define I2S_MIC_DIN 10
#define I2S_MIC_MCLK 42
#define ES7210_I2C_ADDR 0x40   // shares the same I2C bus as touch/RTC (IIC_SDA/IIC_SCL)

// ---------------- Speaker output (Phase 6b) ----------------
// The ES8311 codec drives the onboard speaker. It shares BCLK/WS/MCLK with
// the ES7210 microphone codec above -- only DOUT and the I2C address are
// its own. Confirmed against Waveshare's published ESPHome config for this
// exact board, whose mic pins match the ones already proven working here.
//
// Because the two codecs share a clock bus, playback and recording are
// deliberately never run at the same time. Every call site below either
// plays before recording starts or after it stops. See playTone().
#define I2S_SPK_DOUT 8         // ES8311 data in (ESP32 -> codec)
#define SPK_ENABLE_PIN 46      // power amp enable; confirmed as "#define PA 46"
#define ES8311_I2C_ADDR 0x18

// THE SPEAKER HAS ITS OWN MASTER CLOCK PIN, AND IT IS NOT THE MIC'S.
//
// Waveshare's own pin_config.h for this board defines both:
//     #define I2S_MCK_IO 16   <- ES8311 (speaker)
//     #define MCLKPIN    42   <- ES7210 (microphone)
//
// The board routes a separate MCLK to each codec. This cost five rounds of
// debugging: with no MCLK on 16, the ES8311 answers on I2C, accepts every
// register, reports its state machine powered, and consumes I2S data at the
// correct rate, while its DAC has no clock to convert with. Every diagnostic
// short of listening reports success.
//
// The ESP32's I2S peripheral emits MCLK on one pin only, so the two codecs
// cannot both be clocked at once. That is fine here: playback and recording
// are already mutually exclusive by design, so the I2S peripheral is
// reconfigured between the two pin sets on demand. See i2sSetSpeakerMode().
#define I2S_SPK_MCLK 16

// Master switch for every sound the robot makes. Set to 0 to compile the
// speaker out entirely -- the recording path, the eyes, and the HTTP API
// all behave exactly as they did before, which makes this a one-character
// rollback if playback ever misbehaves on real hardware.
#define SOUND_ENABLED 1

// How much elapsed focus time between encouragement chimes, in seconds.
// 600 (10 minutes) is the intended real value. Drop it to 60 while testing,
// otherwise confirming this feature works means sitting through a full
// session to hear one sound.
#define MOTIVATION_INTERVAL_SEC 600

#define SD_MOSI 1   // TF card slot -- wired as plain SPI, not SDMMC, per the schematic
#define SD_SCK 2
#define SD_MISO 3
#define SD_CS 41

#define REC_BUTTON_PIN 0  // onboard BOOT button, doubles as a physical record toggle

// Lets the robot format its own microSD card when it can't be mounted --
// useful when you have no card reader, or the card shipped as exFAT.
//
// Set this back to 0 once the card has mounted cleanly at least once.
// While it's on, ANY failed mount wipes the card, and a failed mount can
// just mean a dirty contact or a card that isn't pushed fully in. That's
// harmless on a blank card and a disaster on one holding real lectures.
#define SD_FORMAT_IF_UNMOUNTABLE 1

// Temporary. Runs a set of test writes at two points in setup() -- once
// before the display is initialised and once after -- to find out whether
// bringing up the AMOLED is what stops the SD card accepting writes.
// Set to 0 once the SD problem is solved.
#define SD_WRITE_DIAGNOSTIC 1
void sdWriteDiagnostic(const char *when);

// ---------------- WiFi credentials ----------------
// Values live in secrets.h (gitignored). Fallback network only -- once the
// setup portal has saved an SSID to NVS these are no longer consulted.
const char *WIFI_SSID = SECRET_WIFI_SSID;
const char *WIFI_PASSWORD = SECRET_WIFI_PASSWORD;

// ---------------- Eye look & feel — tweak freely ----------------
#define EYE_RADIUS 78     // size of each eye
#define EYE_OFFSET_X 100  // how far each eye sits from screen center
#define EYE_CENTER_Y 225  // vertical position of the eyes

// "Openness" = how much of the circle is showing (0 = invisible,
// 2*EYE_RADIUS = full circle). Bigger number = more open eye.
#define BLINK_OPENNESS 8     // fully closed (thin sliver)
#define IDLE_OPENNESS 60     // resting content crescent (matches your image)
#define SQUINT_OPENNESS 24   // tight happy squint during the touch reaction
#define WIDE_OPENNESS 120    // wide surprised look at the start of a touch

const uint16_t BG_COLOR = RGB565_BLACK;
uint16_t eyeColor = RGB565_WHITE;  // relaxed-mode crescent color — see colorForMode()

// Styled-mode eye colors (sleepy/angry/urgent each get their own fixed
// look instead of just a tinted crescent — see drawSleepyEye/drawAngryEye/
// drawUrgentEye below).
const uint16_t SLEEPY_EYE_COLOR = RGB565(205, 205, 215);       // muted gray-white, half-lidded
const uint16_t ANGRY_EYE_FILL = RGB565(250, 195, 35);          // warm yellow-orange
const uint16_t ANGRY_EYE_BORDER = RGB565(195, 120, 15);        // darker outline
const uint16_t URGENT_EYE_COLOR = RGB565(70, 180, 255);        // single flat blue -- no layered glow

// Sleepy's snore bubble -- a small glossy teardrop that grows and pops.
const uint16_t BUBBLE_FILL_COLOR = RGB565(180, 220, 245);
const uint16_t BUBBLE_BORDER_COLOR = RGB565(90, 130, 160);
const uint16_t BUBBLE_HIGHLIGHT_COLOR = RGB565(230, 245, 252);

const unsigned long REACTION_DURATION_MS = 1600;  // relaxed-mode widen/squint/sparkle reaction
const unsigned long STYLED_PULSE_MS = 500;         // quick touch pulse for the styled modes

// ---------------- Display + touch objects ----------------
Arduino_DataBus *bus = new Arduino_ESP32QSPI(
    LCD_CS /* CS */, LCD_SCLK /* SCK */, LCD_SDIO0 /* SDIO0 */, LCD_SDIO1 /* SDIO1 */,
    LCD_SDIO2 /* SDIO2 */, LCD_SDIO3 /* SDIO3 */);

Arduino_CO5300 *gfx = new Arduino_CO5300(
    bus, LCD_RESET /* RST */, 0 /* keep at 0 -- CO5300 can't truly rotate, see SCREEN_ROTATION above */, LCD_WIDTH, LCD_HEIGHT, 6, 0, 0, 0);

Arduino_Canvas *canvas = new Arduino_Canvas(LCD_WIDTH, LCD_HEIGHT, gfx);

TouchDrvCST92xx touch;
bool touchReady = false;

I2SClass micI2S;

// ---------------- SD card on its own SPI bus ----------------
// The SD card MUST NOT share a bus with the display.
//
// Diagnosed rather than guessed: identical test writes were run twice
// during setup(), once before canvas->begin() and once after. Before the
// display came up, 3 of 3 succeeded. After, 0 of 3. The only thing
// happening in between is the AMOLED initialising.
//
// The cause is that the ESP32-S3 has two general-purpose SPI peripherals,
// and both devices wanted the same one. Arduino's global `SPI` object is
// FSPI (SPI2), which is also what the display's QSPI driver claims. The
// display initialises second, so it wins, and every SD write afterwards
// fails. It also degraded the display itself -- the eye animation visibly
// slowed down, because two drivers were contending for one peripheral.
//
// Putting the card on HSPI (SPI3) gives each device a bus of its own.
// The ESP32-S3's GPIO matrix means any pins can be routed to either bus,
// so no rewiring is needed -- the same four pins, a different peripheral.
SPIClass sdSPI(HSPI);

// ---------------- Animation state ----------------
unsigned long nextBlinkAt = 0;
bool isReacting = false;
unsigned long reactionStartMs = 0;

// ---------------- WiFi + HTTP server (Phase 2) ----------------
WebServer server(80);
unsigned long lastWifiCheckAt = 0;

enum EyeMode { MODE_RELAXED, MODE_SLEEPY, MODE_ANGRY, MODE_URGENT };
EyeMode currentMode = MODE_RELAXED;

// ---------------- Focus timer (Pomodoro display) ----------------
// When the web app starts a focus session it pushes the countdown here
// and the screen becomes a timer instead of a face.
//
// KEY DESIGN CHOICE -- the robot ticks its own clock. The web app only
// pushes an occasional correction (every ~15s), and the firmware counts
// down locally in between using millis(). Pushing every second would
// mean 1500 HTTP requests over a 25-minute session, and any dropped
// packet or WiFi hiccup would visibly freeze the display. Counting
// locally means the timer stays smooth even if the network drops out
// entirely; the periodic push just re-syncs any drift.
bool timerActive = false;
long timerRemainingSec = 0;         // signed: lets it hit 0 cleanly without wrapping
long timerTotalSec = 0;
// Which 10-minute milestone last triggered an encouragement chime. Reset when
// a session starts, so every new session begins from zero rather than
// inheriting the previous one's progress.
long lastMotivationMilestone = 0;
// When the sleepy-mode breathing sound may next play. Absolute millis()
// deadline rather than a countdown, so a slow loop iteration cannot make it
// drift earlier.
unsigned long nextSnoreMs = 0;
String timerLabel = "FOCUS";
unsigned long timerLastTickMs = 0;  // when we last decremented locally
int lastDrawnTimerSec = -1;         // avoids redrawing an identical frame 50x/second
int lastDrawnArcDeg = -1;           // ...but the arc moves between whole seconds, so track it too
unsigned long lastTimerDrawMs = 0;  // rate limit: each redraw pushes a full 466x466 frame

const uint16_t TIMER_ARC_COLOR = RGB565(245, 158, 35);    // warm amber progress arc
const uint16_t TIMER_TRACK_COLOR = RGB565(38, 36, 33);    // faint unfilled ring
const uint16_t TIMER_TEXT_COLOR = RGB565_WHITE;
const uint16_t TIMER_DIM_COLOR = RGB565(150, 145, 138);   // "25 MIN" caption

// Forward declarations. The Arduino IDE normally generates these for you,
// but its auto-prototyping is easy to trip up (it skips functions whose
// signatures it can't parse cleanly) and the failure looks like a
// confusing "not declared in this scope" error far from the real cause.
// The HTTP handlers below sit earlier in the file than the drawing code
// they call, so declaring them explicitly makes that ordering safe.
void drawTimerScreen(float remainingF = -1.0f);
void refreshFace();
void scheduleNextBlink();

// Shared "apply" helpers, defined down in the SYNC section. These hold the
// logic that actually changes what's on screen; the HTTP handlers and the
// backend-polling task both call them rather than each having their own
// copy. Two code paths that set the same state independently is exactly how
// a display ends up disagreeing with itself.
bool applyEyeMode(const String &value);
void applyTimerState(long remaining, long total, const String &label);
void applyTimerStop();

const char *modeName(EyeMode m) {
  switch (m) {
    case MODE_SLEEPY: return "sleepy";
    case MODE_ANGRY: return "angry";
    case MODE_URGENT: return "urgent";
    default: return "relaxed";
  }
}

// Only the "relaxed" case still matters for on-screen color -- sleepy/angry/
// urgent now draw their own fixed-color shapes (see drawSleepyEye etc.), so
// eyeColor just needs to snap back to white whenever the mode returns to
// relaxed. The other branches are kept for reference / API responses.
uint16_t colorForMode(EyeMode m) {
  switch (m) {
    case MODE_SLEEPY: return RGB565(252, 220, 0);    // yellow
    case MODE_ANGRY: return RGB565(0, 220, 60);      // green
    case MODE_URGENT: return RGB565(252, 120, 0);    // orange
    default: return RGB565(248, 252, 248);           // white
  }
}

// ---------------- Shared state ----------------
// Declared here (rather than down in the Control Center section) so both
// the touch UI and the HTTP handlers below can read/write them.
bool inControlCenter = false;
uint8_t brightnessLevel = 2;
const uint8_t BRIGHTNESS_LEVELS[3] = {60, 140, 220};
uint8_t soundLevel = 2;  // 0=mute, 1=low, 2=high -- now actually drives the ES8311 DAC volume
bool isSynced = false;   // placeholder sync status -- red until a sync completes, then green

// ---------------- Networking hardening ----------------
const char *MDNS_HOSTNAME = "studybot";  // reachable at http://studybot.local/ once mDNS is up, even if the IP changes
const char *API_KEY = SECRET_API_KEY;  // value in secrets.h -- see checkApiKey() below
bool mdnsStarted = false;
unsigned long wifiReconnectCount = 0;  // bumps each time the board notices it dropped WiFi -- watch this in /status

// ---------------- ES7210 mic codec (Phase 3) ----------------
// Register map + init sequence ported from Espressif's own ES7210 driver
// (as shipped in ESPHome's es7210 component, itself derived from the
// esp-adf/esp-bsp reference driver) -- not hand-guessed from scratch.
// This driver only handles the I2C configuration side; actual audio comes
// over I2S (see micI2S below).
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
  if (Wire.endTransmission(false) != 0) return false;  // repeated start, keep the bus held
  if (Wire.requestFrom((int)ES7210_I2C_ADDR, 1) != 1) return false;
  *val = Wire.read();
  return true;
}

bool es7210UpdateRegBits(uint8_t reg, uint8_t mask, uint8_t data) {
  uint8_t regv;
  if (!es7210ReadReg(reg, &regv)) return false;
  regv = (regv & ~mask) | (mask & data);
  return es7210WriteReg(reg, regv);
}

// Initializes the codec for 2 mics (MIC1+MIC2, both onboard), 16kHz, 16-bit,
// I2S output on SDOUT1 -- 16kHz/16-bit mono is also exactly what Whisper
// wants as input later in Phase 3, so no resampling will be needed.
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

  // I2S format: 16-bit samples, mics 1+2 interleaved on SDOUT1
  ok &= es7210WriteReg(ES7210_SDP_INTERFACE1_REG11, 0x60);
  ok &= es7210WriteReg(ES7210_SDP_INTERFACE2_REG12, 0x00);

  // Clock coefficients for 16kHz with a 4.096MHz MCLK (256 x sample rate --
  // matches the 256x multiple the ESP32's I2S peripheral generates by
  // default for 16-bit audio).
  ok &= es7210WriteReg(ES7210_MAINCLK_REG02, 0xC1);  // adc_div=1 | doubler<<6 | dll<<7
  ok &= es7210WriteReg(ES7210_OSR_REG07, 0x20);
  ok &= es7210WriteReg(ES7210_LRCK_DIVH_REG04, 0x01);
  ok &= es7210WriteReg(ES7210_LRCK_DIVL_REG05, 0x00);

  // Mic gain -- 24dB is a reasonable starting point for room/lecture pickup.
  // If recordings come out too quiet or clipped, this register value (not
  // the 3dB-per-step math) is the thing to tune.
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

// ---------------- Audio recording (Phase 3) ----------------
const uint32_t REC_SAMPLE_RATE = 16000;
const uint16_t REC_BITS_PER_SAMPLE = 16;
const uint16_t REC_CHANNELS = 1;

// NVS handle. Declared up here rather than down in the SYNC section because
// two quite separate things need it and the recording code comes first in
// this file: nextRecordingFilename() reads the monotonic recording counter,
// and applyEyeMode() persists the last known eye mode. C++ resolves names in
// file order, so a declaration further down compiles as "not declared in
// this scope" at the earlier use.
Preferences prefs;

bool audioHardwareReady = false;
bool isRecording = false;
File recordingFile;
String currentRecordingPath;
uint32_t recordingBytesWritten = 0;
unsigned long recordingStartMs = 0;

void writeWavHeaderPlaceholder(File &f) {
  // Canonical 44-byte WAV/PCM header. riffSize and dataSize are unknown
  // until recording stops, so they're written as 0 here and patched in by
  // patchWavHeaderSizes() once the final byte count is known.
  uint8_t header[44] = {0};
  memcpy(header + 0, "RIFF", 4);
  memcpy(header + 8, "WAVE", 4);
  memcpy(header + 12, "fmt ", 4);
  uint32_t fmtChunkSize = 16;
  memcpy(header + 16, &fmtChunkSize, 4);
  uint16_t audioFormat = 1;  // PCM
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

void patchWavHeaderSizes(File &f, uint32_t dataBytes) {
  uint32_t riffSize = 36 + dataBytes;
  f.seek(4);
  f.write((uint8_t *)&riffSize, 4);
  f.seek(40);
  f.write((uint8_t *)&dataBytes, 4);
}

// ---------------- Speaker: ES8311 codec + tone synthesis ----------------
//
// WHY SYNTHESISED TONES AND NOT WAV FILES: a tone is generated into a small
// RAM buffer on the fly, so there are no audio assets to put on the SD card,
// nothing to go missing, and no SD read competing with anything else. It also
// means a sound can play when the card has failed to mount, which is exactly
// when you most want the robot to be able to tell you something is wrong.
// Recorded speech (a real spoken motivational line) is a genuine upgrade over
// this, but it needs files on the card and is a separate piece of work -- see
// the note on playMotivation() below.
//
// WHY PLAYBACK NEVER OVERLAPS RECORDING: both codecs are slaves on one shared
// I2S clock bus. Rather than trying to run them together, every sound here is
// placed either side of a recording, never during one. playTone() enforces
// that with an isRecording guard, so a future call site cannot break it by
// accident.

#if SOUND_ENABLED
bool es8311Ready = false;
// Byte counters from the most recent tone, reported by /sound/test. If
// requested is large and written is 0, the codec is not the problem: the I2S
// peripheral has no transmit channel and the audio never left the chip.
uint32_t lastPlayBytesRequested = 0;
uint32_t lastPlayBytesWritten = 0;

bool es8311WriteReg(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(ES8311_I2C_ADDR);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

bool es8311ReadReg(uint8_t reg, uint8_t *val) {
  Wire.beginTransmission(ES8311_I2C_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)ES8311_I2C_ADDR, 1) != 1) return false;
  *val = Wire.read();
  return true;
}

// ES8311 bring-up for 16 kHz / 16-bit mono playback, matching the clock the
// mic path already runs at so the shared bus never has to change rate.
//
// WHY THIS WAS REWRITTEN: the first version of this function returned true
// while producing no sound at all. Every I2C write was acknowledged, which
// is what it was checking, but an ACK only proves that *some* chip exists at
// this address and accepted a byte. It says nothing about whether the
// register values are correct or the DAC is actually powered. Two writes
// were missing entirely:
//
//   0x0D  analog power-up. Without it the digital side runs, the I2S data is
//         accepted, and the analog output stage is simply switched off.
//   0x00 bit6  master/slave select. The ESP32 generates BCLK and LRCK here,
//         so the codec must be the slave. Left as master, both sides drive
//         the clock lines and the codec never latches valid data.
//
// Both failure modes are silent and both report success, which is exactly
// why the diagnostics below now report bytes actually written to I2S rather
// than trusting a return value.
bool es8311Init() {
  bool ok = true;
  ok &= es8311WriteReg(0x00, 0x1F);  // reset, all blocks held
  delay(20);
  ok &= es8311WriteReg(0x00, 0x00);  // release reset
  delay(10);

  ok &= es8311WriteReg(0x01, 0x30);  // clock manager: MCLK from pin, clocks on
  ok &= es8311WriteReg(0x02, 0x00);  // MCLK pre-divider 1 (MCLK is already 256*Fs)
  // Clock coefficients for MCLK = 4.096 MHz (256 x 16 kHz), taken from the
  // ES8311 reference coefficient table rather than picked by hand. Two of
  // these were previously wrong: DAC oversampling was set to the ADC's
  // value (0x10) instead of 0x20, and the BCLK divider was one out. A codec
  // that cannot derive its DAC clock correctly will accept configuration,
  // report powered, consume I2S data, and output nothing.
  ok &= es8311WriteReg(0x03, 0x10);  // ADC oversampling rate
  ok &= es8311WriteReg(0x04, 0x20);  // DAC oversampling rate (was 0x10)
  ok &= es8311WriteReg(0x05, 0x00);  // ADC/DAC dividers, both 1
  ok &= es8311WriteReg(0x06, 0x04);  // BCLK divider (was 0x03)
  ok &= es8311WriteReg(0x07, 0x00);  // LRCK high byte
  ok &= es8311WriteReg(0x08, 0xFF);  // LRCK low byte

  ok &= es8311WriteReg(0x09, 0x0C);  // SDP in:  16-bit, standard I2S
  ok &= es8311WriteReg(0x0A, 0x0C);  // SDP out: 16-bit, standard I2S
  ok &= es8311WriteReg(0x0B, 0x00);
  ok &= es8311WriteReg(0x0C, 0x00);

  ok &= es8311WriteReg(0x10, 0x1F);  // VMID / bias
  ok &= es8311WriteReg(0x11, 0x7F);  // analog power-down cleared

  ok &= es8311WriteReg(0x0D, 0x01);  // ANALOG POWER UP -- was missing before
  ok &= es8311WriteReg(0x0E, 0x02);  // enable analog output stage
  ok &= es8311WriteReg(0x12, 0x00);  // DAC powered on
  ok &= es8311WriteReg(0x13, 0x10);  // route DAC to the speaker output
  ok &= es8311WriteReg(0x14, 0x1A);
  ok &= es8311WriteReg(0x1C, 0x6A);  // ADC equaliser / bypass defaults

  // DAC MUTE. Missing until now, and an independent explanation for silence
  // that survives everything else being correct: the DAC can be powered,
  // clocked, fed valid I2S data and set to full volume while still muted
  // here. 0x00 unmutes both the DSM and DEM paths.
  ok &= es8311WriteReg(0x31, 0x00);

  ok &= es8311WriteReg(0x32, 0xBF);  // DAC volume, overridden per-sound below
  ok &= es8311WriteReg(0x37, 0x08);  // DAC ramp rate, avoids a click on unmute
  // 0x44 selects what feeds the DAC. My previous value here was 0x08 with a
  // comment claiming it selected "I2S in, not ADC loopback" -- that comment
  // was wrong and so was the value. Bit 3 is the ADC-to-DAC internal
  // loopback used for factory test, so setting it routed the microphone
  // into the speaker and disconnected the I2S stream that playTone() was so
  // carefully filling. 0x00 takes DAC data from the serial port, which is
  // what we want.
  ok &= es8311WriteReg(0x44, 0x00);
  ok &= es8311WriteReg(0x45, 0x00);  // general purpose, no test modes

  // POWER UP THE CHIP STATE MACHINE. This must be last, after everything
  // else is configured.
  //
  // This is what was actually wrong. Bit 7 of REG00 is CSM_ON: with it
  // clear, the ES8311 still answers on I2C, still accepts and reports back
  // every register you write, still reports its analog stage as powered,
  // and still consumes I2S data at the correct rate -- while producing no
  // output at all. Every diagnostic short of listening says it is working.
  //
  // The previous version of this function did a read-modify-write to clear
  // bit 6 (master/slave) and preserved bit 7 as it found it, which was
  // zero. The /sound/test readback of reg00 = 0 is exactly that bug, and
  // is why reading registers back was worth the effort.
  //
  // 0x80 = CSM_ON set, bit 6 clear so the codec is the I2S slave (the
  // ESP32 generates BCLK and LRCK), no reset bits asserted.
  ok &= es8311WriteReg(0x00, 0x80);
  delay(10);
  return ok;
}

// ---------------- TCA9554 I/O expander ----------------
//
// The I2C scan found a device at 0x20, which on this board is a TCA9554
// I/O expander. That matters because on several Waveshare boards in this
// family the speaker amplifier's enable line is driven by the expander
// rather than by a direct ESP32 GPIO. If that is the case here, then
// GPIO46 has been doing nothing all along, and every other part of the
// audio chain being verifiably correct is exactly the symptom you would
// expect.
//
// Which expander bit is the amplifier is not documented anywhere I can
// verify, so rather than guess one, expanderEnableAllOutputs() drives all
// eight high at once. Driving them HIGH rather than LOW is the safe
// direction: reset lines on these boards are active-low, so high means
// "not held in reset".
#define TCA9554_I2C_ADDR 0x20
#define TCA9554_REG_OUTPUT 0x01
#define TCA9554_REG_CONFIG 0x03   // 1 = input, 0 = output

bool tca9554Write(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(TCA9554_I2C_ADDR);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

bool tca9554Read(uint8_t reg, uint8_t *val) {
  Wire.beginTransmission(TCA9554_I2C_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)TCA9554_I2C_ADDR, 1) != 1) return false;
  *val = Wire.read();
  return true;
}

// Drives every expander pin high as outputs. Returns false if the expander
// did not acknowledge, which also tells us 0x20 is something else entirely.
bool expanderEnableAllOutputs() {
  bool ok = true;
  ok &= tca9554Write(TCA9554_REG_OUTPUT, 0xFF);  // set the latch before
  ok &= tca9554Write(TCA9554_REG_CONFIG, 0x00);  // ...switching to outputs
  return ok;
}

// Which set of pins the single I2S peripheral is currently wired to.
bool i2sInSpeakerMode = false;
bool i2sLastSwitchOk = true;

// Repoints the I2S peripheral at the speaker codec: MCLK moves from GPIO42
// to GPIO16, and the data line from DIN (mic) to DOUT (speaker).
//
// Tearing down and rebuilding the peripheral is heavier than it looks, but
// it is the honest option. The alternative, routing one MCLK signal to two
// pins through the GPIO matrix, depends on undocumented signal indices and
// would be far more fragile than a few milliseconds of setup cost on a
// sound that only plays a handful of times an hour.
bool i2sSetSpeakerMode() {
  if (i2sInSpeakerMode) return true;
  micI2S.end();
  micI2S.setPins(I2S_MIC_BCLK, I2S_MIC_WS, I2S_SPK_DOUT, -1, I2S_SPK_MCLK);
  bool ok = micI2S.begin(I2S_MODE_STD, REC_SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
  i2sInSpeakerMode = ok;
  i2sLastSwitchOk = ok;
  if (!ok) Serial.println("I2S switch to speaker mode failed.");
  return ok;
}

// Restores the microphone pin set. Called after every sound, because
// recording is the feature that actually matters and it must never be left
// pointing at the wrong pins.
bool i2sSetMicMode() {
  micI2S.end();
  micI2S.setPins(I2S_MIC_BCLK, I2S_MIC_WS, -1, I2S_MIC_DIN, I2S_MIC_MCLK);
  bool ok = micI2S.begin(I2S_MODE_STD, REC_SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
  i2sInSpeakerMode = false;
  i2sLastSwitchOk = ok;
  if (!ok) Serial.println("I2S switch back to mic mode FAILED -- recording will not work until reboot.");
  return ok;
}

// Maps the existing 0/1/2 sound-level setting (already exposed in the
// on-device control centre and over HTTP) onto the codec's 0-255 DAC volume.
// Level 0 doesn't just set volume to zero, it skips playback entirely and
// leaves the amplifier disabled, so muted really means silent.
uint8_t soundLevelToDacVolume() {
  switch (soundLevel) {
    case 1: return 0x80;   // quiet, for a shared classroom
    case 2: return 0xC8;   // normal desk volume
    default: return 0x00;
  }
}

// Plays a fixed-frequency tone with a short fade in and out.
//
// The envelope is not decoration: a square-edged tone start produces an
// audible click through a small speaker, which sounds like a fault rather
// than a chime. Ramping the first and last few milliseconds removes it.
//
// Blocking on purpose. Every sound here is well under half a second, and the
// alternative (a non-blocking playback state machine driven from loop())
// would add real complexity to buy nothing a person could perceive.
void playTone(uint16_t freqHz, uint16_t durationMs, uint8_t volumeScale = 255) {
  if (!es8311Ready || soundLevel == 0) return;
  // Hard guard: the speaker codec and the mic codec share one clock bus, so
  // playing mid-recording would corrupt the very lecture being captured.
  if (isRecording) return;

  // Move MCLK to the speaker codec's pin. Without this the ES8311 has no
  // master clock and outputs nothing, which is the bug this whole function
  // spent five debugging rounds not producing sound because of.
  if (!i2sSetSpeakerMode()) {
    i2sSetMicMode();   // never leave the peripheral in a broken state
    return;
  }
  // The codec loses PLL lock whenever MCLK disappears, so re-assert the
  // chip state machine now that its clock is back. One I2C write, far
  // cheaper than re-running the whole init sequence per sound.
  es8311WriteReg(0x00, 0x80);
  delay(5);

  es8311WriteReg(0x32, soundLevelToDacVolume());
  digitalWrite(SPK_ENABLE_PIN, HIGH);
  delay(2);   // let the amp settle before the first sample, avoids a click

  const uint32_t totalSamples = (uint32_t)REC_SAMPLE_RATE * durationMs / 1000;
  const uint32_t rampSamples = REC_SAMPLE_RATE * 8 / 1000;  // 8 ms each end
  static int16_t chunk[256];
  uint32_t written = 0;

  lastPlayBytesRequested = 0;
  lastPlayBytesWritten = 0;

  while (written < totalSamples) {
    uint32_t n = totalSamples - written;
    if (n > 256) n = 256;
    for (uint32_t i = 0; i < n; i++) {
      uint32_t s = written + i;
      float amplitude = 1.0f;
      if (s < rampSamples) amplitude = (float)s / rampSamples;
      else if (s > totalSamples - rampSamples) amplitude = (float)(totalSamples - s) / rampSamples;
      float sample = sinf(2.0f * PI * freqHz * (float)s / REC_SAMPLE_RATE);
      chunk[i] = (int16_t)(sample * amplitude * 9000.0f * (volumeScale / 255.0f));
    }
    size_t want = n * sizeof(int16_t);
    // The return value is the whole point of this diagnostic: if the I2S
    // peripheral was never given a TX channel, write() returns 0 and the
    // firmware would otherwise report a perfectly successful silent sound.
    size_t got = micI2S.write((uint8_t *)chunk, want);
    lastPlayBytesRequested += want;
    lastPlayBytesWritten += got;
    written += n;
  }

  // Hold the amp on briefly so the tail of the buffer is actually driven out
  // rather than cut off mid-decay by the amp switching off.
  delay(8);
  digitalWrite(SPK_ENABLE_PIN, LOW);  // amp off between sounds, saves power and hiss

  // Always hand the I2S peripheral back to the microphone. Recording is the
  // feature the whole product depends on; a chime is not worth risking it.
  i2sSetMicMode();
}

// Rising two-note chime: "I started listening."
void playRecordStartSound() {
  playTone(880, 90);
  playTone(1320, 130);
}

// Falling two-note chime, deliberately the inverse of the start sound so the
// two are distinguishable without having to remember which is which.
void playRecordStopSound() {
  playTone(1320, 90);
  playTone(880, 130);
}

// Soft low swell, used as the sleepy-mode breathing cue. Quiet by design:
// this plays while you are trying to work, so it has to read as ambient
// rather than as a notification.
void playSnoreSound() {
  playTone(180, 420, 70);
  playTone(140, 260, 45);
}

// Gentle three-note phrase partway through a focus session.
//
// HONEST SCOPE NOTE: this is a chime, not speech. A robot that actually
// speaks a motivational sentence needs pre-recorded audio on the SD card
// (generate the clips on the laptop, e.g. macOS `say`, save as 16 kHz mono
// WAV, then stream them from the card through this same I2S path). That is a
// real and worthwhile next step, but it is a different piece of work from
// tone synthesis, and pretending a chime is speech would be dishonest about
// what the product does. The encouraging *text* is drawn on the screen by
// the caller; this sound exists to make you look up and read it.
void playMotivationSound() {
  playTone(660, 110);
  playTone(880, 110);
  playTone(1100, 180);
}
#else
// Sound compiled out: every call site below becomes a no-op, so the rest of
// the firmware needs no #if guards of its own.
void playTone(uint16_t freqHz, uint16_t durationMs, uint8_t volumeScale = 255) {}
void playRecordStartSound() {}
void playRecordStopSound() {}
void playSnoreSound() {}
void playMotivationSound() {}
#endif

// Initializes the codec, I2S input, and SD card. Non-fatal on failure --
// unlike the display, the eyes should keep working even if recording can't.
bool initAudioHardware() {
  bool codecOk = es7210Init();
  if (!codecOk) {
    Serial.println("ES7210 init failed -- check I2C wiring/address (expect 0x40).");
  }

  // Microphone pin set, and the resting state of the peripheral. An earlier
  // version passed the speaker's DOUT here too, on the assumption that one
  // I2S instance could serve both codecs at once. It cannot: they have
  // different MCLK pins (42 for the mic, 16 for the speaker), and the ESP32
  // emits MCLK on one pin only. Playback now switches the peripheral over
  // temporarily and switches straight back, so this stays mic-only.
  micI2S.setPins(I2S_MIC_BCLK, I2S_MIC_WS, -1, I2S_MIC_DIN, I2S_MIC_MCLK);
  bool i2sOk = micI2S.begin(I2S_MODE_STD, REC_SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
  if (!i2sOk) {
    Serial.println("I2S mic init failed.");
  }

#if SOUND_ENABLED
  // Amplifier starts disabled and is only raised around an actual sound, so
  // a failed codec init can never leave the speaker sitting there hissing.
  pinMode(SPK_ENABLE_PIN, OUTPUT);
  digitalWrite(SPK_ENABLE_PIN, LOW);

  // Configure the codec while its master clock is actually running. The
  // ES8311 will accept register writes without MCLK, which is precisely how
  // this bug hid for so long, but it cannot lock its clocks or produce
  // output. Switch to the speaker pin set, initialise, then hand the
  // peripheral straight back to the microphone.
  bool switched = i2sSetSpeakerMode();
  es8311Ready = switched && es8311Init();
  i2sSetMicMode();
  if (!es8311Ready) {
    // Deliberately not fatal, and deliberately not folded into the return
    // value below: a robot that cannot chime should still record lectures.
    Serial.println("ES8311 speaker codec init failed -- sounds disabled, recording unaffected.");
  } else {
    Serial.println("ES8311 speaker codec ready.");
  }
#endif

  sdSPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);   // HSPI, not the display's bus

  // First attempt: mount normally, without touching the card's contents.
  bool sdOk = SD.begin(SD_CS, sdSPI);

#if SD_FORMAT_IF_UNMOUNTABLE
  if (!sdOk) {
    // Second attempt: let the ESP32 format the card itself.
    //
    // This exists because a card can't always be formatted on the
    // computer -- a MacBook with no card reader can't prepare one at all,
    // and cards over 32GB ship as exFAT, which this SD library cannot
    // mount. Formatting on-device removes the need for a reader entirely,
    // since every file then moves over WiFi via /files.
    //
    // DANGER, and the reason this is behind a flag: this wipes the card.
    // A failed mount does not always mean a blank card -- dirty contacts,
    // a partially seated card, or a loose wire all look identical to "no
    // filesystem" from here. If that happens once you have real lecture
    // recordings on the card, this would destroy them.
    //
    // So: leave this on until the card mounts cleanly once, then set it
    // back to 0. It is a setup tool, not a runtime feature.
    Serial.println("SD mount failed. SD_FORMAT_IF_UNMOUNTABLE is on -- FORMATTING the card now.");
    Serial.println("  (any existing data on it will be lost; set the flag to 0 once setup is done)");
    sdOk = SD.begin(SD_CS, sdSPI, 4000000, "/sd", 5, /*format_if_mount_failed=*/true);
    if (sdOk) {
      Serial.println("Card formatted and mounted successfully.");
    }
  }
#endif

  if (!sdOk) {
    Serial.println("SD card init failed.");
    Serial.println("  - is a card actually inserted, and pushed all the way in?");
    Serial.println("  - cards over 32GB ship as exFAT, which this library cannot mount");
    Serial.println("  - if formatting on-device also failed, the card may be too large or faulty");
  } else {
    uint8_t type = SD.cardType();
    Serial.print("SD card ready -- type ");
    Serial.print(type == CARD_MMC ? "MMC" : type == CARD_SD ? "SDSC" : type == CARD_SDHC ? "SDHC" : "UNKNOWN");
    Serial.print(", ");
    Serial.print((uint32_t)(SD.cardSize() / (1024 * 1024)));
    Serial.print(" MB total, ");
    Serial.print((uint32_t)((SD.totalBytes() - SD.usedBytes()) / (1024 * 1024)));
    Serial.println(" MB free");
  }

#if SD_WRITE_DIAGNOSTIC
  if (sdOk) sdWriteDiagnostic("BEFORE display init");
#endif

  return codecOk && i2sOk && sdOk;
}

#if SD_WRITE_DIAGNOSTIC
// Tries a few file writes and reports which succeed.
//
// Called twice from setup(): once before the display is brought up and
// once after. The first run passed every test while the first real
// recording attempt failed, and the only significant thing happening in
// between is canvas->begin(). If the second run fails where the first
// passed, then initialising the AMOLED is what breaks SD access -- most
// likely because both want the same SPI peripheral.
void sdWriteDiagnostic(const char *when) {
  Serial.printf("---- SD write diagnostic (%s) ----\n", when);
  const char *names[] = { "/t.txt", "/lec1.wav", "/lecture_1.wav" };
  int passed = 0;
  for (int i = 0; i < 3; i++) {
    File f = SD.open(names[i], FILE_WRITE);
    if (f) {
      size_t n = f.print("test");
      f.close();
      Serial.printf("  %-16s CREATED (%u bytes)\n", names[i], (unsigned)n);
      SD.remove(names[i]);
      passed++;
    } else {
      Serial.printf("  %-16s FAILED\n", names[i]);
    }
  }
  Serial.printf("  %d of 3 succeeded, free heap %u\n", passed, (unsigned)ESP.getFreeHeap());
  Serial.println("---- end ----");
}
#endif

// Recording filenames must be unique for the LIFETIME OF THE DEVICE, not
// just unique among the files currently sitting in the SD root.
//
// The original version scanned the root for the lowest free index. That was
// correct while recordings never moved -- but uploaded files are now moved
// into /sent, which frees their index again. The next recording would reuse
// it, and two different lectures would end up sharing a name. That caused
// two failures, one visible and one silent:
//
//   * visible: moving the new /lecture_2.wav into /sent failed forever,
//     because /sent/lecture_2.wav already existed and FAT rename will not
//     overwrite. The upload then retried in an endless loop.
//   * silent, and much worse: the server stores uploads by filename, so the
//     second lecture_2.wav OVERWROTE the first one. A lecture would simply
//     disappear with nothing anywhere reporting a problem.
//
// The counter therefore lives in NVS, not on the SD card. Flash survives the
// card being swapped, /sent being emptied, and files being deleted by hand --
// none of which can hand out a number twice.
String nextRecordingFilename() {
  uint32_t idx = prefs.getULong("recIdx", 0);

  String path;
  // The counter alone guarantees uniqueness; this loop only covers the
  // awkward first boot after upgrading from the old scheme, where files
  // named by the previous scheme may already occupy low numbers.
  do {
    idx++;
    path = "/lecture_" + String(idx) + ".wav";
  } while (SD.exists(path) || SD.exists("/sent/lecture_" + String(idx) + ".wav"));

  // Persist BEFORE returning, so a crash or power loss during the recording
  // cannot hand the same number out again on the next boot. Burning an
  // occasional index on a failed recording is free; reusing one is not.
  prefs.putULong("recIdx", idx);
  return path;
}

void drawRecordingIndicator() {
  refreshFace();  // draw the current mode's normal face first, then overlay a marker
  canvas->fillCircle(30, 30, 12, RGB565(230, 40, 40));
  canvas->drawCircle(30, 30, 12, RGB565_WHITE);
  canvas->flush();
}

bool startRecording() {
  if (isRecording) return true;

  // Chime BEFORE isRecording is set and before the file is opened, for two
  // reasons: playTone() refuses to run while isRecording is true (shared
  // clock bus), and this way the ding is never captured at the head of the
  // recording itself.
  playRecordStartSound();

  String path = nextRecordingFilename();
  recordingFile = SD.open(path, FILE_WRITE);

  if (!recordingFile) {
    // Writing the same filename succeeds during setup() but failed here
    // on the first attempt, so the interesting question is what changed
    // in between -- not whether the card works at all. Report enough to
    // tell those apart instead of the old generic "check the SD card".
    Serial.print("Failed to create recording file: ");
    Serial.println(path);
    Serial.printf("  card type=%u, size=%lu MB, free heap=%u\n",
                  (unsigned)SD.cardType(),
                  (unsigned long)(SD.cardSize() / (1024 * 1024)),
                  (unsigned)ESP.getFreeHeap());

    // Can the card still take ANY file right now?
    File probe = SD.open("/probe.tmp", FILE_WRITE);
    if (probe) {
      probe.close();
      SD.remove("/probe.tmp");
      Serial.println("  ...but /probe.tmp was created fine, so the card is alive.");
      Serial.println("     That points at this specific filename or a stale handle, not the hardware.");
    } else {
      Serial.println("  ...and /probe.tmp failed too, so the card or SPI bus has gone away since boot.");

      // Remount and try once more. A transient SPI glitch shouldn't cost
      // you a whole lecture when re-initialising takes milliseconds.
      Serial.println("  attempting remount...");
      SD.end();
      delay(50);
      if (SD.begin(SD_CS, sdSPI)) {
        Serial.println("  remount OK -- retrying the recording file.");
        recordingFile = SD.open(path, FILE_WRITE);
      } else {
        Serial.println("  remount FAILED.");
      }
    }
  }

  if (!recordingFile) {
    Serial.println("Giving up on this recording -- see the diagnosis above.");
    return false;
  }
  writeWavHeaderPlaceholder(recordingFile);
  currentRecordingPath = path;
  recordingBytesWritten = 0;
  recordingStartMs = millis();
  isRecording = true;
  drawRecordingIndicator();
  Serial.print("Recording started: ");
  Serial.println(path);
  return true;
}

void stopRecording() {
  if (!isRecording) return;
  patchWavHeaderSizes(recordingFile, recordingBytesWritten);
  recordingFile.close();
  isRecording = false;
  Serial.print("Recording stopped: ");
  Serial.print(currentRecordingPath);
  Serial.print(" (");
  Serial.print(recordingBytesWritten);
  Serial.println(" bytes)");
  refreshFace();  // clear the recording marker, resume normal animated eyes

  // After the file is closed and isRecording is false, so the tone can
  // actually play and lands outside the saved audio.
  playRecordStopSound();
}

// Call every loop() iteration -- pulls whatever audio the I2S peripheral has
// buffered and appends it straight to the open file. Checking available()
// first (rather than blocking on readBytes()) keeps this from stalling the
// rest of loop() when there's nothing new yet.
void recordingTick() {
  if (!isRecording) return;

  static uint8_t buf[1024];
  size_t avail = micI2S.available();
  if (avail == 0) return;
  size_t toRead = avail < sizeof(buf) ? avail : sizeof(buf);
  size_t got = micI2S.readBytes((char *)buf, toRead);
  if (got > 0) {
    recordingFile.write(buf, got);
    recordingBytesWritten += got;
  }
}

// Debounced BOOT-button handling -- press to start, press again to stop.
bool recButtonLastState = HIGH;
unsigned long recButtonLastChangeMs = 0;
const unsigned long REC_BUTTON_DEBOUNCE_MS = 50;

void handleRecordButton() {
  bool state = digitalRead(REC_BUTTON_PIN);
  unsigned long now = millis();
  if (state != recButtonLastState && (now - recButtonLastChangeMs) > REC_BUTTON_DEBOUNCE_MS) {
    recButtonLastChangeMs = now;
    recButtonLastState = state;
    if (state == LOW) {  // BOOT button is active-low
      if (isRecording) {
        stopRecording();
      } else {
        startRecording();
      }
    }
  }
}

// Plays every sound on demand, and reports exactly why it couldn't if it
// couldn't. This exists because "no sound came out" has several possible
// causes that are indistinguishable from the outside: the codec never
// initialised, the volume is muted, sound was compiled out, or the tone
// played fine and the speaker is not physically connected. Guessing between
// those wastes far more time than an endpoint that just says which it is.
//
// Deliberately a read-safe GET as well as POST, so it can be triggered by
// pasting a URL into a browser with no tooling at all.
void handleSoundTest() {
  addCorsHeaders();
#if !SOUND_ENABLED
  server.send(200, "application/json",
              "{\"ok\":false,\"reason\":\"SOUND_ENABLED is 0 in the firmware\"}");
#else
  if (!es8311Ready) {
    server.send(200, "application/json",
                "{\"ok\":false,\"reason\":\"ES8311 codec did not initialise -- check the serial log at boot\"}");
    return;
  }
  if (soundLevel == 0) {
    server.send(200, "application/json",
                "{\"ok\":false,\"reason\":\"sound level is muted -- raise it in the control centre\"}");
    return;
  }
  if (isRecording) {
    server.send(200, "application/json",
                "{\"ok\":false,\"reason\":\"recording in progress -- playback is blocked on purpose\"}");
    return;
  }

  // Drive every I/O-expander pin high before playing. On this board family
  // the speaker amplifier's enable line is often on the expander at 0x20
  // rather than on a direct ESP32 GPIO, and at this point the expander is
  // the only link in the chain still unproven: I2S transmits the full byte
  // count, the codec state machine reports powered, the DAC is unmuted and
  // the volume register reads back correct.
  //
  // High rather than low is the safe direction, reset lines on these boards
  // are active-low.
  uint8_t expCfgBefore = 0xFF, expOutBefore = 0xFF;
  bool expanderPresent = tca9554Read(TCA9554_REG_CONFIG, &expCfgBefore);
  tca9554Read(TCA9554_REG_OUTPUT, &expOutBefore);
  bool expanderWriteOk = expanderEnableAllOutputs();
  delay(5);

  // A single long, loud tone rather than the three short chimes. If the
  // speaker is working at all but quietly, a 1.5 s continuous tone at full
  // scale is far easier to notice than three 100 ms blips.
  playTone(1000, 1500, 255);

  // Read a couple of registers back. If these read as 0xFF or 0x00 across
  // the board, the I2C transaction is succeeding against nothing real.
  uint8_t reg00 = 0, reg0D = 0, reg32 = 0;
  bool r00 = es8311ReadReg(0x00, &reg00);
  bool r0D = es8311ReadReg(0x0D, &reg0D);
  bool r32 = es8311ReadReg(0x32, &reg32);

  // Scan the I2C bus so the reply proves what is actually present, rather
  // than assuming the address in the #define is correct.
  String found = "";
  for (uint8_t a = 8; a < 120; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) {
      if (found.length()) found += ",";
      found += String(a, HEX);
    }
  }

  String json = "{\"ok\":true";
  json += ",\"sound_level\":" + String(soundLevel);
  json += ",\"i2s_bytes_requested\":" + String(lastPlayBytesRequested);
  json += ",\"i2s_bytes_written\":" + String(lastPlayBytesWritten);
  json += ",\"reg00\":" + String(r00 ? (int)reg00 : -1);
  json += ",\"reg0D\":" + String(r0D ? (int)reg0D : -1);
  json += ",\"reg32\":" + String(r32 ? (int)reg32 : -1);
  json += ",\"i2c_devices\":\"" + found + "\"";
  json += ",\"spk_enable_pin\":" + String(SPK_ENABLE_PIN);
  json += ",\"expander_present\":" + String(expanderPresent ? "true" : "false");
  json += ",\"expander_write_ok\":" + String(expanderWriteOk ? "true" : "false");
  json += ",\"expander_config_before\":" + String((int)expCfgBefore);
  json += ",\"expander_output_before\":" + String((int)expOutBefore);
  json += ",\"spk_mclk_pin\":" + String(I2S_SPK_MCLK);
  json += ",\"mic_mclk_pin\":" + String(I2S_MIC_MCLK);
  json += ",\"i2s_mode_switch_ok\":" + String(i2sLastSwitchOk ? "true" : "false");
  json += "}";
  server.send(200, "application/json", json);
#endif
}

// Finds the speaker amplifier enable line by experiment rather than by
// guesswork, because it is not documented anywhere I can verify for this
// board revision.
//
// Every other link in the audio chain has already been proven good by
// /sound/test: I2S transmits the full byte count, the codec acknowledges,
// the analog stage reports powered, the volume register reads back correct.
// What remains is whether anything is switching the amplifier on. This
// endpoint drives all eight I/O-expander pins high and plays a long tone.
//
//   GET /sound/sweep          all expander pins high, then one long tone
//   GET /sound/sweep?pin=N    only expander bit N high (0-7), then a tone
//
// Run the plain version first. If you hear it, run the numbered versions to
// find which single bit is responsible, so the firmware can drive just that
// one instead of all of them.
void handleSoundSweep() {
  addCorsHeaders();
#if !SOUND_ENABLED
  server.send(200, "application/json", "{\"ok\":false,\"reason\":\"SOUND_ENABLED is 0\"}");
#else
  uint8_t cfgBefore = 0xFF, outBefore = 0xFF;
  bool readOk = tca9554Read(TCA9554_REG_CONFIG, &cfgBefore);
  tca9554Read(TCA9554_REG_OUTPUT, &outBefore);

  // ?state=low drives the expander pins low instead of high. Amplifier
  // enable lines are usually active-high, which is why high was tried
  // first, but shutdown-style pins are active-low and the two are
  // indistinguishable from outside the chip. This is the other half of that
  // hypothesis, and it is one flash to rule out.
  bool driveHigh = !(server.hasArg("state") && server.arg("state") == "low");

  bool expanderOk;
  int testedPin = -1;
  if (server.hasArg("pin")) {
    testedPin = server.arg("pin").toInt();
    if (testedPin < 0 || testedPin > 7) testedPin = 0;
    uint8_t mask = (uint8_t)(1 << testedPin);
    // When driving low, set every OTHER pin high so only the pin under test
    // is low -- otherwise this cannot distinguish which pin mattered.
    expanderOk = tca9554Write(TCA9554_REG_OUTPUT, driveHigh ? mask : (uint8_t)~mask);
    expanderOk &= tca9554Write(TCA9554_REG_CONFIG, 0x00);
  } else {
    expanderOk = tca9554Write(TCA9554_REG_OUTPUT, driveHigh ? 0xFF : 0x00);
    expanderOk &= tca9554Write(TCA9554_REG_CONFIG, 0x00);
  }

  // Belt and braces: hold the direct GPIO high too, so this test does not
  // depend on which of the two theories is right.
  digitalWrite(SPK_ENABLE_PIN, HIGH);
  playTone(1000, 1500, 255);
  digitalWrite(SPK_ENABLE_PIN, LOW);

  String json = "{\"ok\":true";
  json += ",\"expander_present\":" + String(readOk ? "true" : "false");
  json += ",\"expander_write_ok\":" + String(expanderOk ? "true" : "false");
  json += ",\"tested_pin\":" + String(testedPin);
  json += ",\"config_before\":" + String((int)cfgBefore);
  json += ",\"output_before\":" + String((int)outBefore);
  json += ",\"i2s_bytes_written\":" + String(lastPlayBytesWritten);
  json += "}";
  server.send(200, "application/json", json);
#endif
}

// Adds permissive CORS headers so a web app running on another device/origin
// (a laptop dev server, a phone browser, etc.) is allowed to call this API.
void addCorsHeaders() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
}

// Answers a browser's CORS preflight request for any of our routes.
void handleOptions() {
  addCorsHeaders();
  server.send(204);
}

// server.on() only matches exact URIs, so "/files/<name>" (a variable
// filename) can't be registered directly -- it's caught here instead and
// dispatched by HTTP method. Anything else genuinely is a 404.
void handleNotFound() {
  String uri = server.uri();
  if (uri.startsWith("/files/")) {
    HTTPMethod method = server.method();
    if (method == HTTP_GET) { handleFileServe(); return; }
    if (method == HTTP_DELETE) { handleFileDelete(); return; }
    if (method == HTTP_OPTIONS) { handleOptions(); return; }
  }
  addCorsHeaders();
  server.send(404, "application/json", "{\"error\":\"not found\"}");
}

// Tiny hand-rolled extractor for a single string field out of a flat JSON
// object, e.g. pulling "mode" out of {"mode":"urgent"}. Deliberately not a
// full JSON parser -- avoids pulling in ArduinoJson for one field, and the
// web app only ever needs to send this one key on this endpoint.
String extractJsonStringValue(const String &body, const String &key) {
  String needle = "\"" + key + "\"";
  int keyIdx = body.indexOf(needle);
  if (keyIdx == -1) return "";
  int colonIdx = body.indexOf(':', keyIdx + needle.length());
  if (colonIdx == -1) return "";
  int q1 = body.indexOf('"', colonIdx + 1);
  if (q1 == -1) return "";
  int q2 = body.indexOf('"', q1 + 1);
  if (q2 == -1) return "";
  return body.substring(q1 + 1, q2);
}

// Checks for API_KEY in a "key" query/form param, or a "key" field in a JSON
// body -- whichever the caller used. Only gates state-changing endpoints
// (currently just /mode); /status and / stay open since they're read-only.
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
      "<html><body style='font-family:sans-serif;max-width:420px;margin:40px auto'>"
      "<h2>StudyBot Eyes</h2>"
      "<p>Mode: <b>" + String(modeName(currentMode)) + "</b></p>"
      "<p>IP: " + WiFi.localIP().toString() + " &nbsp;|&nbsp; " + String(MDNS_HOSTNAME) + ".local</p>"
      "<p>Quick test -- taps here POST to /mode:</p>"
      "<button onclick=\"setMode('relaxed')\">Relaxed</button> "
      "<button onclick=\"setMode('sleepy')\">Sleepy</button> "
      "<button onclick=\"setMode('angry')\">Angry</button> "
      "<button onclick=\"setMode('urgent')\">Urgent</button>"
      "<p id='result' style='color:#555'></p>"
      "<script>"
      "function setMode(m){"
      "fetch('/mode',{method:'POST',headers:{'Content-Type':'application/json'},"
      "body:JSON.stringify({mode:m, key:'" + String(API_KEY) + "'})})"
      ".then(r=>r.json()).then(d=>{"
      "document.getElementById('result').innerText=JSON.stringify(d);"
      "}).catch(e=>{document.getElementById('result').innerText='error: '+e;});"
      "}"
      "</script>"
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
  json += "\"wifi_connected\":" + String(WiFi.status() == WL_CONNECTED ? "true" : "false") + ",";
  json += "\"wifi_rssi\":" + String(WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0) + ",";
  json += "\"wifi_reconnect_count\":" + String(wifiReconnectCount) + ",";
  json += "\"free_heap\":" + String(ESP.getFreeHeap()) + ",";
  json += "\"min_free_heap\":" + String(ESP.getMinFreeHeap()) + ",";
  json += "\"brightness_level\":" + String(brightnessLevel) + ",";
  json += "\"sound_level\":" + String(soundLevel) + ",";
  json += "\"synced\":" + String(isSynced ? "true" : "false") + ",";
  json += "\"in_control_center\":" + String(inControlCenter ? "true" : "false") + ",";
  json += "\"timer_active\":" + String(timerActive ? "true" : "false") + ",";
  json += "\"timer_remaining\":" + String(timerActive ? timerRemainingSec : 0) + ",";
  json += "\"timer_total\":" + String(timerActive ? timerTotalSec : 0) + ",";
  json += "\"audio_hardware_ready\":" + String(audioHardwareReady ? "true" : "false") + ",";
  json += "\"recording\":" + String(isRecording ? "true" : "false") + ",";
  json += "\"recording_file\":\"" + (isRecording ? currentRecordingPath : String("")) + "\",";
  json += "\"recording_bytes\":" + String(recordingBytesWritten);
  json += "}";
  server.send(200, "application/json", json);
}

// Handles both GET (query string) and POST (form body or JSON body) --
// the web app can use whichever is convenient, e.g.:
//   GET  /mode?mode=urgent&key=...
//   POST /mode   body: mode=urgent&key=...          (form-urlencoded)
//   POST /mode   body: {"mode":"urgent","key":"..."} (application/json)
// Requires a valid API key since this one changes device state -- see
// checkApiKey() above.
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
    value = server.arg("value");  // legacy query-param name, still accepted
  } else if (server.hasArg("plain")) {
    // WebServer stores the raw body here when the content-type isn't
    // form-urlencoded -- this is where a JSON POST body shows up.
    value = extractJsonStringValue(server.arg("plain"), "mode");
  }

  if (value.length() == 0) {
    server.send(400, "application/json", "{\"error\":\"missing mode -- send ?mode=... or a JSON body like {\\\"mode\\\":\\\"urgent\\\"}\"}");
    return;
  }

  if (!applyEyeMode(value)) {
    server.send(400, "application/json", "{\"error\":\"unknown mode -- use relaxed|sleepy|angry|urgent\"}");
    return;
  }
  server.send(200, "application/json", "{\"mode\":\"" + String(modeName(currentMode)) + "\"}");
}

// Numeric sibling of extractJsonStringValue -- reads an unquoted number
// out of a flat JSON object, e.g. 1500 from {"remaining":1500}. Returns
// `fallback` if the key is missing or isn't followed by a number, so a
// malformed body degrades to a default instead of a garbage countdown.
long extractJsonNumberValue(const String &body, const String &key, long fallback) {
  String needle = "\"" + key + "\"";
  int keyIdx = body.indexOf(needle);
  if (keyIdx == -1) return fallback;
  int colonIdx = body.indexOf(':', keyIdx + needle.length());
  if (colonIdx == -1) return fallback;

  int i = colonIdx + 1;
  while (i < (int)body.length() && (body[i] == ' ' || body[i] == '\t')) i++;
  int start = i;
  if (i < (int)body.length() && (body[i] == '-' || body[i] == '+')) i++;
  int digits = 0;
  while (i < (int)body.length() && isDigit(body[i])) { i++; digits++; }
  if (digits == 0) return fallback;
  return body.substring(start, i).toInt();
}

// POST /timer -- show a countdown instead of the eyes.
//   body: {"remaining":1500,"total":1500,"label":"FOCUS","key":"..."}
//   or:   /timer?remaining=1500&total=1500&label=FOCUS&key=...
//
// The web app calls this once when a session starts and then every ~15s
// to correct drift; the firmware counts down on its own in between (see
// the timer state block near the top). Key-gated like /mode, since it
// takes over the display.
void handleTimer() {
  addCorsHeaders();
  if (!checkApiKey()) {
    server.send(401, "application/json", "{\"error\":\"missing or invalid key\"}");
    return;
  }

  long remaining = -1, total = -1;
  String label;

  if (server.hasArg("remaining")) remaining = server.arg("remaining").toInt();
  if (server.hasArg("total")) total = server.arg("total").toInt();
  if (server.hasArg("label")) label = server.arg("label");

  if (server.hasArg("plain")) {
    String body = server.arg("plain");
    if (remaining < 0) remaining = extractJsonNumberValue(body, "remaining", -1);
    if (total < 0) total = extractJsonNumberValue(body, "total", -1);
    if (label.length() == 0) label = extractJsonStringValue(body, "label");
  }

  if (remaining < 0) {
    server.send(400, "application/json", "{\"error\":\"missing 'remaining' (seconds left)\"}");
    return;
  }
  if (total <= 0) total = remaining > 0 ? remaining : 1;
  if (remaining > total) remaining = total;   // a ring can't be more than full

  label.toUpperCase();
  if (label.length() == 0) label = "FOCUS";
  if (label.length() > 10) label = label.substring(0, 10);  // keep it on one line

  applyTimerState(remaining, total, label);

  server.send(200, "application/json",
              "{\"timer\":true,\"remaining\":" + String(timerRemainingSec) +
              ",\"total\":" + String(timerTotalSec) + "}");
}

// POST /timer/stop -- hand the screen back to the eyes.
void handleTimerStop() {
  addCorsHeaders();
  if (!checkApiKey()) {
    server.send(401, "application/json", "{\"error\":\"missing or invalid key\"}");
    return;
  }
  applyTimerStop();
  server.send(200, "application/json", "{\"timer\":false,\"mode\":\"" + String(modeName(currentMode)) + "\"}");
}

// POST /record/start and POST /record/stop -- the WiFi-command half of
// Phase 3's "triggered by button/WiFi command" requirement. Same API key
// gating as /mode, since these also change device state.
void handleRecordStart() {
  addCorsHeaders();
  if (!checkApiKey()) {
    server.send(401, "application/json", "{\"error\":\"missing or invalid key\"}");
    return;
  }
  if (isRecording) {
    server.send(200, "application/json", "{\"recording\":true,\"file\":\"" + currentRecordingPath + "\"}");
    return;
  }
  bool ok = startRecording();
  if (ok) {
    server.send(200, "application/json", "{\"recording\":true,\"file\":\"" + currentRecordingPath + "\"}");
  } else {
    server.send(500, "application/json", "{\"error\":\"failed to start recording -- check the SD card\"}");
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
  stopRecording();
  server.send(200, "application/json", "{\"recording\":false,\"file\":\"" + path + "\",\"bytes\":" + String(bytes) + "}");
}

// Shared validation for a "/files/<name>" path -- only ever accepts the
// exact lecture_N.wav pattern this firmware itself writes, and rejects
// anything with a slash or ".." in it. That's not just tidiness: without
// this check a filename could be crafted to read/delete other files on the
// card (path traversal), so every handler below calls this first.
bool parseAndValidateFileName(const String &uri, String &outName) {
  String prefix = "/files/";
  if (!uri.startsWith(prefix)) return false;
  String name = uri.substring(prefix.length());
  if (name.length() == 0) return false;
  if (name.indexOf('/') != -1 || name.indexOf("..") != -1) return false;
  if (!name.startsWith("lecture_") || !name.endsWith(".wav")) return false;
  outName = name;
  return true;
}

// GET /files?key=... -- lists recorded lecture WAVs with their sizes, so a
// laptop-side sync script (see transcribe.py) knows what's available to
// pull down before transcribing. Gated by the API key like /record/* --
// these are actual lecture recordings, not just status info.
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
    // entry.name() on this SD library returns just the filename, no leading
    // slash -- filter to the lecture_N.wav files this firmware writes, skip
    // anything else that might land on the card.
    String name = String(entry.name());
    if (!entry.isDirectory() && name.startsWith("lecture_") && name.endsWith(".wav")) {
      if (!first) json += ",";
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

// GET /files/<name>?key=... -- streams one recorded WAV back over HTTP.
// This is exactly what fetch_from_device() in transcribe.py was waiting on.
// Reached via the catch-all in handleNotFound() below, since the ESP32
// WebServer library's server.on() only matches exact URIs and has no
// built-in way to capture a variable filename in the path.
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
    server.send(409, "application/json", "{\"error\":\"file is still being recorded -- stop recording first\"}");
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

// DELETE /files/<name>?key=... -- removes a WAV once it's been synced and
// transcribed, so an 8GB card doesn't slowly fill up with lectures nobody
// needs on-device anymore. Deliberately a separate explicit call rather
// than auto-deleting after a GET, since a laptop might fetch a file to
// retry a failed transcription.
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
    server.send(409, "application/json", "{\"error\":\"file is still being recorded -- stop recording first\"}");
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

// =====================================================================
// WiFi PROVISIONING -- choosing a network without recompiling
// =====================================================================
//
// WHY. WIFI_SSID and WIFI_PASSWORD above are compiled in, which means
// changing network requires a laptop, the Arduino IDE, a USB cable and a
// reflash. That is workable for a device that never leaves one desk and
// impossible for one you carry to school, where the useful networks are a
// phone hotspot today and something else tomorrow.
//
// It is also how a real WiFi password ends up committed to source control.
// The credentials sitting in this file are a live home network's, and the
// moment this repository becomes public they are public too. Storing them in
// NVS instead means the source contains no secrets at all.
//
// HOW IT BEHAVES. On boot the device tries the network saved in NVS, falling
// back to the compiled-in constants so an existing setup keeps working
// untouched. If that fails, it raises its own access point called
// "StudyBot-Setup"; join it from a phone, open the page, pick a network, and
// it saves and reconnects. No cable, no IDE.
//
// WHAT IT DOES NOT DO. WPA2-Enterprise (the username-and-password networks
// most schools use) and captive portals are out of scope -- the first needs
// 802.1X provisioning this UI has no way to collect, and the second needs a
// browser the device does not have. The hotspot path exists precisely because
// those two are unlikely to ever work here.

const char *SETUP_AP_SSID = "StudyBot-Setup";
// WPA2 requires 8 characters minimum. An open access point would be simpler,
// but it would broadcast a form that accepts your home WiFi password to
// anyone in range, so it gets a password even though that is mildly annoying.
const char *SETUP_AP_PASS = "studybot";

bool setupApActive = false;

String storedSsid() {
  String s = prefs.getString("wifi_ssid", "");
  return s.length() ? s : String(WIFI_SSID);
}

String storedPass() {
  // Only fall back to the compiled-in password when the compiled-in SSID is
  // also what we're using. Pairing a saved SSID with a hardcoded password
  // from a different network would fail in a way that looks like a typo.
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
  // AP_STA rather than plain AP: keeps the station interface alive so the
  // network scan on the setup page actually works. In pure AP mode
  // scanNetworks() returns nothing, and a setup page that cannot list any
  // networks is not much of a setup page.
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(SETUP_AP_SSID, SETUP_AP_PASS);
  setupApActive = true;
  Serial.println("--------------------------------------------------");
  Serial.printf("WiFi setup mode. Join '%s' (password: %s)\n",
                SETUP_AP_SSID, SETUP_AP_PASS);
  Serial.print("Then open http://");
  Serial.println(WiFi.softAPIP());
  Serial.println("--------------------------------------------------");
}

void stopSetupPortal() {
  if (!setupApActive) return;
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

// GET /setup -- the form.
void handleSetupPage() {
  addCorsHeaders();

  // Scanning takes a couple of seconds and blocks, which is acceptable on a
  // page the user just deliberately opened, and much better than asking them
  // to type an SSID exactly right from memory.
  int n = WiFi.scanNetworks();

  String html =
      "<!doctype html><html><head><meta charset='utf-8'>"
      "<meta name='viewport' content='width=device-width,initial-scale=1'>"
      "<title>StudyBot WiFi</title><style>"
      "body{font-family:-apple-system,system-ui,sans-serif;max-width:400px;margin:32px auto;padding:0 18px;background:#17130f;color:#f2ece2}"
      "h2{margin:0 0 4px}p{color:#a49c8f;font-size:14px;margin:0 0 20px}"
      "select,input,button{width:100%;padding:11px;margin:6px 0 14px;border-radius:9px;"
      "border:1px solid #3a352d;background:#221d17;color:#f2ece2;font-size:15px;box-sizing:border-box}"
      "button{background:#f5a623;color:#17130f;font-weight:600;border:0}"
      "label{font-size:13px;font-weight:600}</style></head><body>"
      "<h2>StudyBot WiFi</h2><p>Pick a network for the robot to use.</p>"
      "<form method='POST' action='/setup'>"
      "<label>Network</label><select name='ssid' id='ssid'>";

  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i);
    if (s.length() == 0) continue;
    html += "<option value='" + s + "'>" + s + " (" + String(WiFi.RSSI(i)) + " dBm)</option>";
  }
  html += "</select>"
          "<label>Or type it</label>"
          "<input name='ssid_manual' placeholder='Hidden or missing network'>"
          "<label>Password</label>"
          "<input name='pass' type='password' placeholder='Network password'>"
          // The device key travels in the form, matching the pattern the
          // built-in test page already uses. On the setup AP this is fine --
          // the AP itself is WPA2 protected.
          "<input type='hidden' name='key' value='" + String(API_KEY) + "'>"
          "<button type='submit'>Save and connect</button>"
          "</form>"
          "<p style='font-size:12.5px'>The robot will restart its WiFi and try to join. "
          "If it fails it comes back to this setup network.</p>"
          "</body></html>";

  server.send(200, "text/html", html);
}

// POST /setup -- save and reconnect.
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

  // Reply BEFORE tearing down the network. Reconnecting drops the client's
  // connection to this very page, so a response sent afterwards never
  // arrives and the phone shows a confusing error for what was a success.
  server.send(200, "text/html",
              "<!doctype html><html><body style='font-family:system-ui;background:#17130f;color:#f2ece2;"
              "max-width:400px;margin:40px auto;padding:0 18px'>"
              "<h2>Saved</h2><p>Trying to join <b>" + ssid + "</b>. "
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
  if (t < 0) t = 0;
  if (t > 1) t = 1;
  return a + (int16_t)((b - a) * t);
}

// ---------------- Control Center ----------------
#define LONG_PRESS_MS 5000       // hold this long to open/close the control center
#define DOUBLE_TAP_MS 350        // max gap between taps to count as a double-tap

// Layout: two tall pill sliders (Brightness, Sound) + a stacked trio of
// square icon tiles (WiFi, Sync, Close), all inside a 316x316 area
// centered on the 466x466 canvas (75px margin on every side).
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

bool wasTouchedLastFrame = false;
unsigned long touchDownAt = 0;
bool longPressFired = false;
int16_t lastTouchX = 0, lastTouchY = 0;

bool pendingTap = false;          // true while waiting to see if a 2nd tap follows
unsigned long lastTapUpAt = 0;    // when the most recent short tap released

// The touch controller is separate hardware from the display and always
// reports raw physical-panel coordinates -- it has no idea the Canvas is
// rotating what gets drawn. This applies the inverse of that same rotation
// so a touch lines up with whatever's actually on screen at that spot.
// Based on the standard Adafruit_GFX/Arduino_GFX canvas rotation convention;
// if taps land on the wrong control-center button, this is the first place
// to double check against SCREEN_ROTATION.
void touchToLogical(int16_t rawX, int16_t rawY, int16_t &outX, int16_t &outY) {
  switch (SCREEN_ROTATION) {
    case 1:
      outX = rawY;
      outY = (LCD_WIDTH - 1) - rawX;
      break;
    case 2:
      outX = (LCD_WIDTH - 1) - rawX;
      outY = (LCD_HEIGHT - 1) - rawY;
      break;
    case 3:
      outX = (LCD_HEIGHT - 1) - rawY;
      outY = rawX;
      break;
    default:  // case 0
      outX = rawX;
      outY = rawY;
      break;
  }
}

bool hitTest(int16_t x, int16_t y, int16_t x1, int16_t y1, int16_t x2, int16_t y2) {
  return x >= x1 && x <= x2 && y >= y1 && y <= y2;
}

void cycleBrightness() {
  brightnessLevel = (brightnessLevel + 1) % 3;
  gfx->setBrightness(BRIGHTNESS_LEVELS[brightnessLevel]);
}

void cycleSound() {
  soundLevel = (soundLevel + 1) % 3;
}

void toggleWiFiButton() {
  if (WiFi.status() == WL_CONNECTED) {
    WiFi.disconnect(true);  // disconnect + radio off, keeps saved credentials
  } else {
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);  // connects in the background
  }
}

// ---- small vector-icon helpers (everything is drawn with primitives --
// no image assets, so it works straight off the canvas) ----

// A filled ring segment between rInner and rOuter, sweeping from
// startDeg to endDeg (0=east/+x, 90=south/+y, matching screen coords).
// Used for the WiFi arcs and the sync/refresh arrows.
void fillArcBand(int16_t cx, int16_t cy, int16_t rOuter, int16_t rInner,
                  float startDeg, float endDeg, uint16_t color) {
  const int steps = 8;  // fewer segments = less triangle math per frame, snappier redraws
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

// A little triangular arrowhead sitting tangent to a circle of radius r,
// at angleDeg, pointing in the direction of increasing angle.
void drawArcArrowhead(int16_t cx, int16_t cy, int16_t r, float angleDeg,
                       float sizePx, uint16_t color) {
  float a = angleDeg * DEG_TO_RAD;
  float px = cx + r * cos(a), py = cy + r * sin(a);
  float tx = -sin(a), ty = cos(a);  // tangent = direction of travel
  float nx = cos(a), ny = sin(a);   // normal = radial direction
  int16_t tipX = (int16_t)(px + tx * sizePx), tipY = (int16_t)(py + ty * sizePx);
  int16_t b1x = (int16_t)(px + nx * sizePx * 0.65f), b1y = (int16_t)(py + ny * sizePx * 0.65f);
  int16_t b2x = (int16_t)(px - nx * sizePx * 0.65f), b2y = (int16_t)(py - ny * sizePx * 0.65f);
  canvas->fillTriangle(tipX, tipY, b1x, b1y, b2x, b2y, color);
}

// Sun glyph: a small circle with 8 tapered rays.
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

// Speaker glyph: driver box + flaring cone, with sound-wave arcs that
// build up one at a time as the level goes 0 (mute) -> 1 (low) -> 2 (high).
void drawSpeakerIcon(int16_t cx, int16_t cy, uint8_t level, uint16_t color) {
  canvas->fillRect(cx - 16, cy - 6, 8, 12, color);
  canvas->fillTriangle(cx - 8, cy - 6, cx - 8, cy + 6, cx + 6, cy - 15, color);
  canvas->fillTriangle(cx - 8, cy + 6, cx + 6, cy - 15, cx + 6, cy + 15, color);
  if (level >= 1) fillArcBand(cx + 2, cy, 15, 12, -35, 35, color);
  if (level >= 2) fillArcBand(cx + 2, cy, 23, 20, -40, 40, color);
}

// WiFi glyph: a dot plus nested "rainbow" arcs above it, all centered
// on the dot -- the classic wifi-signal look.
void drawWifiIcon(int16_t cx, int16_t cy, uint16_t color) {
  int16_t dotY = cy + 10;  // shift down so the glyph sits centered in its tile
  canvas->fillCircle(cx, dotY, 4, color);
  fillArcBand(cx, dotY, 15, 10, 180, 360, color);
  fillArcBand(cx, dotY, 25, 20, 180, 360, color);
}

// Sync/refresh glyph: two opposing curved arrows chasing each other.
void drawSyncIcon(int16_t cx, int16_t cy, uint16_t color) {
  const int16_t r = 20;
  const int16_t thickness = 5;
  fillArcBand(cx, cy, r, r - thickness, -55, 150, color);
  drawArcArrowhead(cx, cy, r - thickness / 2, 150, 8, color);
  fillArcBand(cx, cy, r, r - thickness, 125, 330, color);
  drawArcArrowhead(cx, cy, r - thickness / 2, 330, 8, color);
}

// Cross/X glyph for the Close tile -- two thick diagonal strokes.
void drawCrossIcon(int16_t cx, int16_t cy, uint16_t color) {
  const int16_t armLen = 16;
  const int16_t halfThickness = 2;
  for (int16_t t = -halfThickness; t <= halfThickness; t++) {
    canvas->drawLine(cx - armLen + t, cy - armLen, cx + armLen + t, cy + armLen, color);
    canvas->drawLine(cx - armLen + t, cy + armLen, cx + armLen + t, cy - armLen, color);
  }
}

// A tall capsule "level" button -- background track color, with a
// lighter fill rising from the bottom to show how full it is (0..1),
// and an icon sitting near the bottom.
void drawLevelPill(int16_t x1, int16_t y1, int16_t x2, int16_t y2,
                    float level, void (*drawIcon)(int16_t, int16_t, uint16_t),
                    uint16_t iconColor) {
  if (level < 0) level = 0;
  if (level > 1) level = 1;
  int16_t w = x2 - x1, h = y2 - y1;
  int16_t radius = w / 2;

  canvas->fillRoundRect(x1, y1, w, h, radius, RGB565(90, 115, 112));  // track
  int16_t fillH = (int16_t)(h * level);
  if (fillH > 0) {
    canvas->fillRoundRect(x1, y2 - fillH, w, fillH, radius, RGB565(230, 245, 240));  // fill
  }
  drawIcon(x1 + w / 2, y2 - 42, iconColor);
}

void drawSpeakerIconWrap(int16_t cx, int16_t cy, uint16_t color) { drawSpeakerIcon(cx, cy, soundLevel, color); }

// A rounded-square icon tile (WiFi / Sync).
void drawIconTile(int16_t x1, int16_t y1, int16_t x2, int16_t y2,
                   uint16_t bgColor, void (*drawIcon)(int16_t, int16_t, uint16_t),
                   uint16_t iconColor) {
  canvas->fillRoundRect(x1, y1, x2 - x1, y2 - y1, ICON_TILE_RADIUS, bgColor);
  drawIcon((x1 + x2) / 2, (y1 + y2) / 2, iconColor);
}

void drawControlCenter(bool syncFlash) {
  canvas->fillScreen(BG_COLOR);

  float brightnessLevelFrac = (brightnessLevel + 1) / 3.0f;
  drawLevelPill(PILL1_X1, PILL_Y1, PILL1_X2, PILL_Y2, brightnessLevelFrac,
                drawSunIcon, RGB565(255, 200, 60));

  float soundLevelFrac = (soundLevel + 1) / 3.0f;
  drawLevelPill(PILL2_X1, PILL_Y1, PILL2_X2, PILL_Y2, soundLevelFrac,
                drawSpeakerIconWrap, RGB565(120, 200, 240));

  bool wifiOn = WiFi.status() == WL_CONNECTED;
  drawIconTile(ICON_X1, ICON1_Y1, ICON_X2, ICON1_Y2,
               wifiOn ? RGB565(70, 140, 230) : RGB565(110, 110, 110),
               drawWifiIcon, RGB565_WHITE);

  // Sync tile: green once synced, red until it is. A brief white flash
  // overrides both on tap, purely as press feedback.
  uint16_t syncBg = syncFlash ? RGB565(245, 245, 245)
                    : isSynced ? RGB565(40, 200, 100)
                               : RGB565(225, 70, 70);
  drawIconTile(ICON_X1, ICON2_Y1, ICON_X2, ICON2_Y2, syncBg, drawSyncIcon, RGB565_WHITE);

  drawIconTile(ICON_X1, ICON3_Y1, ICON_X2, ICON3_Y2, RGB565(75, 78, 85), drawCrossIcon, RGB565_WHITE);

  canvas->flush();
}

void triggerSync() {
  // Placeholder -- there's no real backend to sync with yet (that's Phase 4).
  // Tapping flips the synced state so the red/green feedback is live and
  // ready to wire up to an actual HTTP call once the task server exists.
  Serial.println("Sync requested (placeholder -- nothing to sync with yet)");
  drawControlCenter(true);   // quick white flash = tap feedback
  delay(150);
  isSynced = !isSynced;
  drawControlCenter(false);  // settles into green (synced) or red (not synced)
}

void closeControlCenter() {
  inControlCenter = false;
  refreshFace();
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
    // tapped the gap between buttons -- close
    closeControlCenter();
  }
}

void toggleControlCenter() {
  if (inControlCenter) {
    closeControlCenter();
  } else {
    inControlCenter = true;
    drawControlCenter(false);
  }
}

// One eye = a white circle with a same-size black circle punched out
// of the top, leaving a crescent. Bigger "openness" pushes the black
// circle further away, so less of the white gets covered.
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
    if (random(3) == 0) drawSparkle(leftX - EYE_RADIUS - 16, EYE_CENTER_Y - EYE_RADIUS - 4, 5);
    if (random(3) == 0) drawSparkle(rightX + EYE_RADIUS + 16, EYE_CENTER_Y - EYE_RADIUS - 4, 5);
    if (random(3) == 0) drawSparkle(LCD_WIDTH / 2, EYE_CENTER_Y - EYE_RADIUS - 30, 4);
  }

  canvas->flush();
}

// ---- styled (non-relaxed) eye shapes ----
// Each takes a "scale" multiplier (1.0 = normal size, used for the touch
// pulse) plus a shape-specific extra param used only by that mode's blink
// animation (xOffset for the left-right shimmy, widthFactor for the pill
// squeeze) -- pass 0 / 1.0f respectively when just drawing the resting look.

// Sleepy: a soft horizontal capsule -- half-lidded, resting eyes.
// xOffset shifts it sideways for the post-snore "waking up" shimmy.
void drawSleepyEye(int16_t cx, int16_t cy, float scale, int16_t xOffset) {
  int16_t barW = (int16_t)(EYE_RADIUS * 1.7f * scale);
  int16_t barH = (int16_t)(26 * scale);
  if (barH < 2) barH = 2;
  int16_t drawCx = cx + xOffset;
  canvas->fillRoundRect(drawCx - barW / 2, cy - barH / 2, barW, barH, barH / 2, SLEEPY_EYE_COLOR);
}

// Angry: a half-dome (flat top, round bottom) with a darker outline, like a
// lowered, stern eyelid. xOffset shifts it sideways for the shimmy "blink".
void drawAngryEye(int16_t cx, int16_t cy, float scale, int16_t xOffset) {
  int16_t r = (int16_t)(EYE_RADIUS * scale);
  int16_t drawCx = cx + xOffset;
  canvas->fillCircle(drawCx, cy, r, ANGRY_EYE_BORDER);
  canvas->fillCircle(drawCx, cy, r - 5, ANGRY_EYE_FILL);
  canvas->fillRect(drawCx - r - 2, cy - r - 2, (r + 2) * 2, r + 2, BG_COLOR);  // mask off the top half
}

// Urgent: a solid blue capsule. A rounded rect whose corner radius is half
// its shorter side is a perfect circle when width == height, and turns into
// a narrow vertical pill as the width shrinks -- that single shape covers
// both the resting circle (widthFactor 1.0) and the blink (see
// playUrgentBlink()), no separate glow layers needed.
void drawUrgentEye(int16_t cx, int16_t cy, float scale, float widthFactor) {
  int16_t h = (int16_t)(2 * EYE_RADIUS * scale);
  int16_t w = (int16_t)(h * widthFactor);
  if (w < 6) w = 6;
  int16_t radius = min(w, h) / 2;
  canvas->fillRoundRect(cx - w / 2, cy - h / 2, w, h, radius, URGENT_EYE_COLOR);
}

// Sleepy's snore bubble -- rounded body + a pointed tip attached flush to
// the circle's edge via trig, so the join looks seamless. growT is 0..1.
void drawTeardrop(int16_t cx, int16_t cy, int16_t rr, uint16_t color) {
  if (rr < 2) return;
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
  if (growT <= 0.03f) return;
  const float maxRadius = 26.0f;  // medium size cap
  int16_t r = (int16_t)(maxRadius * growT);
  if (r < 2) return;

  drawTeardrop(cx, cy, r + 2, BUBBLE_BORDER_COLOR);  // outline
  drawTeardrop(cx, cy, r, BUBBLE_FILL_COLOR);        // body

  if (r > 6) {
    canvas->fillCircle(cx + r / 3, cy - r / 4, max(2, r / 5), BUBBLE_HIGHLIGHT_COLOR);  // glossy shine
  }
}

// Draws both eyes in whichever styled shape matches mode m, at the given
// scale. Not used for MODE_RELAXED -- that still goes through drawFace().
void drawStyledFace(EyeMode m, float scale) {
  canvas->fillScreen(BG_COLOR);

  int16_t leftX = LCD_WIDTH / 2 - EYE_OFFSET_X;
  int16_t rightX = LCD_WIDTH / 2 + EYE_OFFSET_X;

  switch (m) {
    case MODE_SLEEPY:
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
      break;  // MODE_RELAXED is handled by drawFace() instead
  }

  canvas->flush();
}

// ---------------- Focus timer screen ----------------
//
// A thick progress ring with rounded ends, the remaining time in the
// middle, and a label underneath.
//
// The arc is drawn by walking the angle in small steps and stamping a
// filled circle at each point. That's deliberately simple: it gives
// correctly rounded end caps for free (the first and last circles ARE
// the caps), needs no arc primitive from the graphics library, and has
// no seams where segments meet. It's more pixel writes than a proper
// filled-arc routine would be, but this only redraws once per second
// into an off-screen buffer, so the cost is irrelevant here.
void drawThickArc(int16_t cx, int16_t cy, int16_t radius, int16_t thickness,
                  float startDeg, float sweepDeg, uint16_t color) {
  if (sweepDeg <= 0) return;
  int16_t r = thickness / 2;
  // One step per ~0.6 degrees of travel keeps the stamped circles
  // overlapping at this radius, so the arc reads as solid, not beaded.
  int steps = (int)(sweepDeg / 0.6f);
  if (steps < 2) steps = 2;
  for (int i = 0; i <= steps; i++) {
    float a = (startDeg + (sweepDeg * i) / steps) * DEG_TO_RAD;
    int16_t px = cx + (int16_t)(radius * cos(a));
    int16_t py = cy + (int16_t)(radius * sin(a));
    canvas->fillCircle(px, py, r, color);
  }
}

// Centres a string horizontally. The built-in font is 6x8 px per
// character before scaling, so a line is (6 * size * length) wide.
void drawCenteredText(const char *text, int16_t cy, uint8_t size, uint16_t color) {
  int16_t w = (int16_t)(strlen(text) * 6 * size);
  canvas->setTextColor(color);
  canvas->setTextSize(size);
  canvas->setCursor(LCD_WIDTH / 2 - w / 2, cy);
  canvas->print(text);
}

// `remainingF` is the time left in FRACTIONAL seconds, used only for the
// arc. Pass -1 to fall back to the whole-second counter.
//
// The arc and the digits deliberately use different precision. The digits
// should tick once a second and sit still in between -- a flickering
// clock is unreadable. The arc, though, was previously redrawn only when
// the digits changed, which on a 25-minute timer means it moved 0.24 of a
// degree at a time. Correct, but invisible: it looked frozen, which makes
// the whole thing feel broken. Feeding it sub-second time lets it creep
// continuously.
void drawTimerScreen(float remainingF) {
  canvas->fillScreen(BG_COLOR);

  const int16_t cx = LCD_WIDTH / 2;
  const int16_t cy = LCD_HEIGHT / 2;
  const int16_t radius = 190;
  const int16_t thickness = 34;

  long remaining = timerRemainingSec < 0 ? 0 : timerRemainingSec;
  float arcSeconds = (remainingF >= 0.0f) ? remainingF : (float)remaining;
  if (arcSeconds < 0.0f) arcSeconds = 0.0f;
  float frac = (timerTotalSec > 0) ? arcSeconds / (float)timerTotalSec : 0.0f;
  if (frac > 1.0f) frac = 1.0f;

  // Full faint track first, then the amber arc on top of it.
  drawThickArc(cx, cy, radius, thickness, 0, 359.4f, TIMER_TRACK_COLOR);

  // Starts at 12 o'clock (-90 degrees) and shrinks clockwise as time
  // runs out -- the remaining arc IS the remaining time, so a glance
  // from across the room reads correctly without needing the digits.
  if (frac > 0.001f) {
    drawThickArc(cx, cy, radius, thickness, -90.0f, 360.0f * frac, TIMER_ARC_COLOR);
  }

  // Small filled knob at the arc's start, matching the reference design.
  int16_t knobX = cx + (int16_t)(radius * cos(-90.0f * DEG_TO_RAD));
  int16_t knobY = cy + (int16_t)(radius * sin(-90.0f * DEG_TO_RAD));
  canvas->fillCircle(knobX, knobY, thickness / 2 + 4, TIMER_ARC_COLOR);
  canvas->fillCircle(knobX, knobY, thickness / 2 - 6, BG_COLOR);

  // "25 MIN" caption
  char caption[16];
  snprintf(caption, sizeof(caption), "%ld MIN", timerTotalSec / 60);
  drawCenteredText(caption, cy - 92, 3, TIMER_DIM_COLOR);

  // Big MM:SS. Rounding UP means a timer started at 25:00 shows "25:00"
  // rather than immediately flicking to 24:59, and it only reads 00:00
  // when time has genuinely run out.
  long shown = remaining;
  char clock[12];
  snprintf(clock, sizeof(clock), "%02ld:%02ld", shown / 60, shown % 60);
  drawCenteredText(clock, cy - 32, 8, TIMER_TEXT_COLOR);

  // Label underneath (FOCUS / BREAK)
  char label[16];
  timerLabel.toCharArray(label, sizeof(label));
  drawCenteredText(label, cy + 78, 3, TIMER_ARC_COLOR);

  canvas->flush();
  canvas->setTextSize(1);  // leave text state as we found it for other screens
}

// Redraws whatever the eyes should currently look like: the relaxed
// crescent for MODE_RELAXED, or the matching styled shape otherwise.
// Call this any time the mode changes or an animation finishes.
void refreshFace() {
  if (timerActive) {
    drawTimerScreen();
    return;
  }
  if (currentMode == MODE_RELAXED) {
    drawFace(IDLE_OPENNESS, false);
  } else {
    drawStyledFace(currentMode, 1.0f);
  }
}

void playBlink() {
  for (int16_t o = IDLE_OPENNESS; o >= BLINK_OPENNESS; o -= 12) {
    drawFace(o, false);
    delay(12);
  }
  delay(50);
  for (int16_t o = BLINK_OPENNESS; o <= IDLE_OPENNESS; o += 12) {
    drawFace(o, false);
    delay(12);
  }
  drawFace(IDLE_OPENNESS, false);
}

// Urgent's "blink": the circle squeezes down to a narrow vertical pill and
// back out, using the same shape drawUrgentEye already draws at rest.
void playUrgentBlink() {
  int16_t leftX = LCD_WIDTH / 2 - EYE_OFFSET_X;
  int16_t rightX = LCD_WIDTH / 2 + EYE_OFFSET_X;

  for (float wf = 1.0f; wf >= 0.3f; wf -= 0.14f) {
    canvas->fillScreen(BG_COLOR);
    drawUrgentEye(leftX, EYE_CENTER_Y, 1.0f, wf);
    drawUrgentEye(rightX, EYE_CENTER_Y, 1.0f, wf);
    canvas->flush();
    delay(18);
  }
  delay(70);
  for (float wf = 0.3f; wf <= 1.0f; wf += 0.14f) {
    canvas->fillScreen(BG_COLOR);
    drawUrgentEye(leftX, EYE_CENTER_Y, 1.0f, wf);
    drawUrgentEye(rightX, EYE_CENTER_Y, 1.0f, wf);
    canvas->flush();
    delay(18);
  }
  refreshFace();  // guarantees an exact, fully-open resting frame
}

// Shared left-right shimmy: both eyes move together, in sync, damping back
// to center. Used as angry's whole "blink", and again after sleepy's snore
// bubble pops (the "waking up" twitch).
void shimmyStep(const int16_t *offsets, int count, void (*drawEye)(int16_t, int16_t, float, int16_t)) {
  int16_t leftX = LCD_WIDTH / 2 - EYE_OFFSET_X;
  int16_t rightX = LCD_WIDTH / 2 + EYE_OFFSET_X;
  for (int i = 0; i < count; i++) {
    canvas->fillScreen(BG_COLOR);
    drawEye(leftX, EYE_CENTER_Y, 1.0f, offsets[i]);
    drawEye(rightX, EYE_CENTER_Y, 1.0f, offsets[i]);
    canvas->flush();
    delay(60);
  }
}

// Angry's "blink": both dome eyes shimmy left-right together, no shape change.
void playAngryBlink() {
  const int16_t offsets[] = {10, -10, 6, -6, 0};
  shimmyStep(offsets, 5, drawAngryEye);
  refreshFace();
}

// Sleepy's "blink": a snore bubble grows between the eyes and pops, then
// the dashes do the same shimmy as angry -- a little startled-awake twitch.
void playSleepyBlink() {
  int16_t leftX = LCD_WIDTH / 2 - EYE_OFFSET_X;
  int16_t rightX = LCD_WIDTH / 2 + EYE_OFFSET_X;
  int16_t bubbleX = LCD_WIDTH / 2 + 40;  // shifted right so the tip (not the body center) points at the midpoint between the eyes
  int16_t bubbleY = EYE_CENTER_Y + 90;  // floats below the dashes, between them -- nose position

  const int growSteps = 10;
  for (int i = 1; i <= growSteps; i++) {
    float t = (float)i / growSteps;
    canvas->fillScreen(BG_COLOR);
    drawSleepyEye(leftX, EYE_CENTER_Y, 1.0f, 0);
    drawSleepyEye(rightX, EYE_CENTER_Y, 1.0f, 0);
    drawSnoreBubble(bubbleX, bubbleY, t);
    canvas->flush();
    delay(40);
  }
  delay(120);  // hold at peak size briefly before popping

  canvas->fillScreen(BG_COLOR);  // pop -- bubble just vanishes
  drawSleepyEye(leftX, EYE_CENTER_Y, 1.0f, 0);
  drawSleepyEye(rightX, EYE_CENTER_Y, 1.0f, 0);
  canvas->flush();
  delay(80);

  const int16_t offsets[] = {10, -10, 6, -6, 0};
  shimmyStep(offsets, 5, drawSleepyEye);
  refreshFace();
}

void scheduleNextBlink() {
  nextBlinkAt = millis() + random(2500, 6000);
}

// =====================================================================
// SYNC -- the robot asks the backend what to show, instead of waiting to
// be told
// =====================================================================
//
// WHY THIS EXISTS. Everything in the WebServer section above works by the
// backend opening a connection TO this device at studybot.local. That is
// only possible while both sit on the same network. Carry the robot to
// school and it breaks completely -- not slowly, not intermittently, but
// absolutely -- because a device behind a NAT router or a school firewall
// has no address the outside world can dial. No choice of hosting provider
// fixes that; it is a property of how the networks in between work.
//
// So the direction inverts. This device makes an OUTBOUND request, which
// essentially every network permits, and asks "what should I be showing?".
// The server never needs to reach us.
//
// WHAT STILL WORKS WITH NO NETWORK AT ALL. Everything the robot does on its
// own: the countdown (it ticks locally off millis(), see the timer state
// block near the top), recording to SD, the buttons, the control center,
// and the eyes -- which now restore their last known mode from NVS at boot
// rather than defaulting to relaxed. Connectivity changes what the robot
// *knows*, never whether it *works*. That ordering matters, because the
// main reason to carry it to school is recording lectures, and school is
// exactly where the network is least likely to cooperate.
//
// THREADING, AND THE ONE RULE THAT MATTERS. The HTTP request runs in its own
// ===========================================================================
// TLS — talking to a backend that is on the public internet
// ===========================================================================
//
// Render serves HTTPS only and redirects plain HTTP, so once SYNC_BASE_URL
// points at the deployed backend every request here has to be encrypted.
//
// WHY VERIFICATION MATTERS HERE SPECIFICALLY. This device sends DEVICE_SECRET
// in an Authorization header on every single poll. Without certificate
// checking, anything that can answer for the hostname -- a hostile access
// point, a poisoned DNS reply on a network that isn't ours -- receives that
// token in cleartext-to-them, and from then on can read our state and upload
// files to our server from anywhere. Encryption without verification protects
// against passive listening but not against being talked to by the wrong
// server, which is the threat that actually applies to a device that roams.
//
// WHY THE CA BUNDLE RATHER THAN A PINNED CERTIFICATE. Pinning one root CA is
// smaller and is what most ESP32 examples show. It also breaks silently: TLS
// certificates are reissued every few months, and if the issuer ever changes
// root, this robot stops syncing with no error a user could interpret. The
// bundle is Mozilla's trust store compiled into the firmware -- the same set
// a browser trusts -- so it keeps working across reissues and CA changes. It
// costs about 64KB of flash, and this board has 16MB.
//
// LOCAL DEVELOPMENT STILL WORKS. If SYNC_BASE_URL starts with http:// the
// plain client is used and no TLS is set up at all, so pointing secrets.h
// back at a laptop on the LAN behaves exactly as it did before -- no
// certificate for a private IP to fail against, and no handshake cost.

// The bundle is linked in by the ESP32 core; these declarations expose it.
// Both ends are needed: setCACertBundle takes a pointer AND a length, because
// the bundle arrives as a linker symbol rather than a real array, so sizeof()
// on it would return the size of a pointer instead of the data.
extern const uint8_t rootca_crt_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t rootca_crt_bundle_end[] asm("_binary_x509_crt_bundle_end");

// Escape hatch. If setCACertBundle does not compile on your ESP32 core
// version, set this to 0 to fall back to an unverified TLS connection. That
// still encrypts, and it will work -- but it drops the protection described
// above, so treat it as a way to get moving, not as the finished state.
#define TLS_VERIFY_CERTIFICATE 1

// Tests the macro from secrets.h rather than the SYNC_BASE_URL variable,
// which is declared further down this file. A preprocessor macro has no
// ordering to get wrong, so this cannot break again if either block moves.
static inline bool syncUsesTls() {
  return strncmp(SECRET_SYNC_BASE_URL, "https://", 8) == 0;
}

// 4 seconds was right for a LAN request to a laptop two metres away. It is far
// too tight for the deployed backend, for three reasons that stack:
//
//   1. TLS. The handshake is several extra round trips, and verifying a
//      certificate chain is real public-key arithmetic on a microcontroller.
//   2. Distance. The server is in Singapore, ~55ms away, so each of those
//      round trips costs something a LAN request never paid.
//   3. Cold start. A free Render instance spins down after 15 minutes idle
//      and takes up to a minute to wake, and the request that wakes it is the
//      one left waiting for that whole minute.
//
// So the timeout follows the scheme. This does NOT make a cold start
// invisible -- nothing on the device could -- but the request still reaches
// Render and still triggers the wake. A handful of failed polls followed by
// normal operation is the expected first minute after an idle period, not a
// fault worth chasing. syncTask blocks on core 0 and never draws, so waiting
// longer here costs nothing on screen.
const unsigned long SYNC_HTTP_TIMEOUT_MS_LAN = 4000;
const unsigned long SYNC_HTTP_TIMEOUT_MS_TLS = 15000;
#define SYNC_HTTP_TIMEOUT_MS (syncUsesTls() ? SYNC_HTTP_TIMEOUT_MS_TLS : SYNC_HTTP_TIMEOUT_MS_LAN)

// Applies our trust settings to a secure client. Kept in one function so the
// poll path and the upload path cannot end up with different security
// postures -- the same reason applyEyeMode and friends exist.
static void configureTlsClient(WiFiClientSecure &client) {
#if TLS_VERIFY_CERTIFICATE
  client.setCACertBundle(
      rootca_crt_bundle_start,
      (size_t)(rootca_crt_bundle_end - rootca_crt_bundle_start));
#else
  client.setInsecure();
#endif
  // A handshake against an unreachable host should give up on the same
  // schedule as the request it belongs to, rather than blocking a core.
  client.setTimeout(SYNC_HTTP_TIMEOUT_MS / 1000);
}

// FreeRTOS task pinned to core 0, because HTTPClient blocks until the server
// answers and doing that inside loop() would freeze touch input and stutter
// the countdown for as long as the request took. But that task NEVER touches
// the display. It parses the response into a small struct and stops. All
// drawing happens in syncApplyTick(), called from loop() on core 1, because
// two cores drawing into the same framebuffer at once corrupts it. Parse on
// core 0, draw on core 1, hand over via one mutex. Do not shortcut this.

// ---- Where to sync from -------------------------------------------------
// Point this at your laptop's LAN IP while developing (find it with
// `ipconfig getifaddr en0` on macOS). It becomes an https:// cloud URL once
// the backend is deployed -- at which point this needs WiFiClientSecure and
// a root CA, and the task stack below has to grow for the TLS handshake.
// Plain HTTP against your laptop first, on purpose: it isolates "does the
// polling logic work" from "does TLS fit in RAM", which are two separate
// problems and much easier to debug apart than together.
// NOTE: this is a DHCP address -- your router leases it and can hand your Mac
// a different one after a router reboot or a few days away. When that happens
// the robot silently stops syncing and nothing on screen explains why, which
// is a genuinely annoying half hour to debug. Reserve 192.168.68.103 for your
// Mac in the router's DHCP settings. (The problem disappears entirely once
// this becomes a stable public hostname instead of a LAN IP.)
const char *SYNC_BASE_URL = SECRET_SYNC_BASE_URL;  // value in secrets.h -- changes per deployment

// Must match DEVICE_SECRET in Backend/.env. Deliberately NOT the same value
// as API_KEY above: that one authenticates the backend to this device on the
// LAN, this one authenticates this device to the backend. Note that API_KEY
// is printed into the device's own test page (see handleRoot), so anything
// sharing its value is effectively public to everyone on your WiFi.
const char *DEVICE_SECRET = SECRET_DEVICE_SECRET;  // value in secrets.h

// 5s is a deliberate compromise. Faster feels more responsive when ticking a
// task off in the browser; slower saves battery, because each poll wakes the
// WiFi radio and the radio dominates power draw on this board. Revisit with
// a multimeter once the new battery is in, not by guessing.
const unsigned long SYNC_INTERVAL_MS = 5000;

// Every Nth poll, ask for the full state instead of sending ?since=rev.
// Conditional polling means an unchanged server returns a bodyless 304, but
// it also means small drift corrections (which deliberately do not bump rev
// server-side) never reach us. An occasional full read reconciles the
// countdown without giving up the cheap common case.
const int SYNC_FULL_REFRESH_EVERY = 12;   // ~once a minute at 5s intervals

// SYNC_HTTP_TIMEOUT_MS is defined in the TLS section above, because it has to
// exist before configureTlsClient() uses it.

// ---- Non-volatile storage ----------------------------------------------
// `prefs` is declared near the recording globals further up the file -- see
// the note there for why it cannot live down here.

// ---- Handoff between the sync task (core 0) and loop() (core 1) ---------
struct SyncState {
  char mode[10];
  bool timerActive;
  long timerRemaining;
  long timerTotal;
  char timerLabel[12];
  long rev;
};

SyncState pendingSync;
volatile bool syncResultPending = false;
SemaphoreHandle_t syncMutex = nullptr;
long lastAppliedRev = -1;
bool syncEverSucceeded = false;
unsigned long syncLastOkMs = 0;
unsigned long syncFailureCount = 0;

// ---- Shared "apply" helpers --------------------------------------------
// Called from the HTTP handlers AND from syncApplyTick(). Both entry points
// must produce identical results, which is why this logic lives in one place
// instead of being copied into each.

bool applyEyeMode(const String &value) {
  EyeMode requested;
  if (value == "relaxed") requested = MODE_RELAXED;
  else if (value == "sleepy") requested = MODE_SLEEPY;
  else if (value == "angry") requested = MODE_ANGRY;
  else if (value == "urgent") requested = MODE_URGENT;
  else return false;

  bool changed = (requested != currentMode);
  currentMode = requested;
  eyeColor = colorForMode(currentMode);

  // Only write NVS when the mode genuinely changed. Flash has a finite
  // erase/write budget (order 100k cycles per sector), and this device polls
  // all day -- writing the same value back every 5 seconds would be roughly
  // 17,000 needless writes per day and would eventually wear the sector out
  // for no benefit whatsoever.
  if (changed) {
    prefs.putUChar("mode", (uint8_t)currentMode);
  }

  if (!inControlCenter && !isReacting) {
    refreshFace();  // show the new mode immediately instead of waiting for the next blink
  }
  return true;
}

void applyTimerState(long remaining, long total, const String &label) {
  // Only a transition from "no timer" to "timer" counts as a new session.
  // The browser re-pushes roughly every 15 s to correct drift, so resetting
  // unconditionally would rewind the milestone counter on every resync and
  // re-fire the same encouragement chime over and over.
  //
  // Seeded from elapsed time rather than 0 so that a session picked up
  // mid-way (robot rebooted, or the browser reconnecting) does not fire
  // chimes for milestones that already passed while it was away.
  if (!timerActive) {
    long alreadyElapsed = total - remaining;
    lastMotivationMilestone = alreadyElapsed > 0 ? alreadyElapsed / MOTIVATION_INTERVAL_SEC : 0;
  }

  timerActive = true;
  timerRemainingSec = remaining;
  timerTotalSec = total;
  timerLabel = label;
  timerLastTickMs = millis();
  lastDrawnTimerSec = -1;   // force an immediate redraw
  lastDrawnArcDeg = -1;

  // Leaving the control center open over a timer would hide it, so close it.
  inControlCenter = false;
  isReacting = false;

  drawTimerScreen();
}

void applyTimerStop() {
  timerActive = false;
  lastDrawnTimerSec = -1;
  lastDrawnArcDeg = -1;
  if (!inControlCenter) {
    refreshFace();
    scheduleNextBlink();
  }
}

// ---- JSON helpers -------------------------------------------------------
// Boolean sibling of the two extractors further up. Needed because Flask
// emits `"active": false` (with a space) when debug is on and
// `"active":false` (without) when it is off -- so skipping whitespace after
// the colon is not optional, it is the difference between working on your
// laptop and working in production.
bool extractJsonBoolValue(const String &body, const String &key, bool fallback) {
  String needle = "\"" + key + "\"";
  int keyIdx = body.indexOf(needle);
  if (keyIdx == -1) return fallback;
  int colonIdx = body.indexOf(':', keyIdx + needle.length());
  if (colonIdx == -1) return fallback;
  int i = colonIdx + 1;
  while (i < (int)body.length() && (body[i] == ' ' || body[i] == '\t')) i++;
  if (body.startsWith("true", i)) return true;
  if (body.startsWith("false", i)) return false;
  return fallback;
}

// ---- Uploading recordings ----------------------------------------------
//
// The other half of offline-first. Recording works with no network at all --
// it always has, it just writes to SD -- but until now the file could only
// leave the device by the backend reaching in and pulling it, which is
// impossible from school. So the device pushes instead, whenever it next
// finds itself somewhere with a working connection. In practice that means:
// record all day at school, walk home, and the lectures upload themselves.
//
// SCALE, BECAUSE IT DRIVES EVERY DECISION BELOW. 16kHz 16-bit mono is 1.92 MB
// per minute. A 20-minute lecture is ~38MB and a full day of 6-7 of them is
// around 200MB. That is why files are uploaded ONE AT A TIME and marked done
// individually: if a 200MB batch failed at 90% and had to restart from the
// beginning, it would likely never finish. Per-file granularity means the
// worst case for any failure is re-sending one lecture, not all of them.
//
// SD CARD SAFETY. recordingTick() writes audio to this same card from
// loop() on core 1, and the Arduino SD library is not thread-safe. Reading
// from core 0 at the same time risks corrupting the file being recorded --
// which is the single most valuable thing on the device. The rule here is
// therefore simple and absolute: RECORDING ALWAYS WINS. An upload never
// starts while recording, and an upload already in flight abandons itself
// mid-stream the moment recording begins (see RecordingAwareFile below).
// Abandoning an upload costs nothing -- the server rejects the short body
// and the file is retried later -- while corrupting a recording is
// unrecoverable. The asymmetry makes the choice obvious.

const char *SENT_DIR = "/sent";

// Generous, unlike the 4s poll timeout: a 38MB file over WiFi takes minutes,
// not seconds, and cutting it off early would mean it never completes.
const unsigned long UPLOAD_HTTP_TIMEOUT_MS = 300000;  // 5 min per file

bool uploadInProgress = false;
unsigned long uploadsCompleted = 0;

// Files to leave alone for the rest of this session.
//
// findNextPendingRecording() always returns the FIRST pending .wav it finds,
// so one file that cannot be dealt with does not merely fail -- it blocks
// every recording behind it, forever. This list is what lets the queue step
// over a problem file and keep going.
//
// Deliberately RAM-only, not persisted: whatever went wrong may well be
// transient (a card glitch, a full directory), and a reboot should give
// every file one more honest attempt rather than condemning it permanently.
// Nothing is ever deleted -- a skipped file stays in the root where it can
// be recovered by hand over /files.
const int MAX_SKIPPED = 8;
String skippedFiles[MAX_SKIPPED];
int skippedCount = 0;

bool isSkipped(const String &name) {
  for (int i = 0; i < skippedCount; i++) {
    if (skippedFiles[i] == name) return true;
  }
  return false;
}

bool skipFile(const String &name) {
  if (skippedCount >= MAX_SKIPPED) return false;
  skippedFiles[skippedCount++] = name;
  return true;
}

// A Stream that reads from an SD file but stops dead if recording starts.
//
// HTTPClient::sendRequest() streams the whole file internally, so there is no
// point between chunks where we could check a flag ourselves. Wrapping the
// File in a Stream that performs the check inside read() puts the guard
// exactly where the SD access happens. Returning 0 bytes ends the transfer
// early, which is precisely what we want: the body arrives short, the server
// rejects it as incomplete (it compares against Content-Length), and nothing
// is marked as sent.
class RecordingAwareFile : public Stream {
 public:
  explicit RecordingAwareFile(File &f)
      : _f(f), _aborted(false), _sent(0), _nextReportAt(2000000UL) {}

  bool aborted() const { return _aborted; }
  uint32_t sent() const { return _sent; }

  int available() override {
    if (isRecording) { _aborted = true; return 0; }
    return _f.available();
  }
  int read() override {
    if (isRecording) { _aborted = true; return -1; }
    int c = _f.read();
    if (c >= 0) _sent++;
    return c;
  }
  int peek() override {
    if (isRecording) { _aborted = true; return -1; }
    return _f.peek();
  }
  size_t readBytes(char *buffer, size_t length) override {
    if (isRecording) { _aborted = true; return 0; }
    int n = _f.read((uint8_t *)buffer, length);
    if (n > 0) {
      _sent += n;
      // Progress every 2MB. A 29MB upload takes minutes, and without this a
      // failure is just "HTTP -3" with no indication of whether it died at
      // 1MB or 28MB -- which are completely different problems. Free heap is
      // printed alongside because a slow leak during a long transfer would
      // show up here and nowhere else.
      if (_sent >= _nextReportAt) {
        Serial.printf("  upload progress: %lu / %lu bytes (heap %u)\n",
                      (unsigned long)_sent, (unsigned long)_f.size(),
                      (unsigned)ESP.getFreeHeap());
        _nextReportAt += 2000000UL;
      }
    }
    return n > 0 ? (size_t)n : 0;
  }
  // Stream is bidirectional in Arduino's class hierarchy; this one is
  // read-only, so the write half is a no-op rather than a silent surprise.
  size_t write(uint8_t) override { return 0; }
  void flush() override {}

 private:
  File &_f;
  bool _aborted;
  uint32_t _sent;           // bytes handed to HTTPClient so far
  uint32_t _nextReportAt;   // next _sent value that triggers a progress line
};

// Finds the oldest .wav still sitting in the root of the card. Uploaded files
// are MOVED to /sent rather than deleted, so "has this been uploaded?" is
// answered by which directory it is in -- no manifest file to fall out of
// sync with reality, and no risk of deleting a lecture that never actually
// arrived. Pruning /sent is a deliberate manual decision for now.
bool findNextPendingRecording(String &nameOut) {
  File root = SD.open("/");
  if (!root) return false;
  bool found = false;
  while (true) {
    File entry = root.openNextFile();
    if (!entry) break;
    if (!entry.isDirectory()) {
      String n = String(entry.name());
      if (n.startsWith("/")) n = n.substring(1);
      String lower = n; lower.toLowerCase();
      // Skip the file currently being recorded into -- it is open for
      // writing and its WAV header sizes are still the zero placeholders
      // written by writeWavHeaderPlaceholder(), so uploading it now would
      // send audio the server reads as a zero-length file.
      // currentRecordingPath carries a leading slash ("/lecture_3.wav"),
      // which is why it is compared against the unstripped form.
      bool isTheLiveFile = isRecording && (currentRecordingPath == ("/" + n));
      if (lower.endsWith(".wav") && !isTheLiveFile && !isSkipped(n)) {
        nameOut = n;
        found = true;
      }
    }
    entry.close();
    if (found) break;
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
  if (size <= 44) {   // header only, no audio
    f.close();
    Serial.printf("upload: %s is empty, skipping\n", name.c_str());
    return false;
  }

  Serial.printf("upload: sending %s (%u bytes, rssi %d)...\n",
                name.c_str(), (unsigned)size, (int)WiFi.RSSI());

  // Turn OFF WiFi modem sleep for the duration of the upload.
  //
  // The ESP32 defaults to WIFI_PS_MIN_MODEM, which parks the radio between
  // router beacons to save power. For short requests that is invisible and
  // genuinely worth having. For a sustained multi-megabyte transfer it is
  // ruinous: every packet waits for the radio to wake, and on a weak link
  // (this robot sees about -79 dBm, where retransmissions are already
  // frequent) the two effects multiply. Measured before this change: 1460
  // bytes per ~575ms, roughly 2.5 KB/s, which would put a 29MB lecture at
  // over three hours.
  //
  // Deliberately scoped to the upload rather than switched off globally. The
  // radio staying awake is a real and continuous battery cost, and the device
  // spends almost all of its life polling a few hundred bytes every 5
  // seconds, where sleep costs nothing and saves a lot.
  bool sleepWasOn = WiFi.getSleep();
  WiFi.setSleep(false);

  // The secure client is declared unconditionally but only used when the URL
  // is https. Stack-allocated alongside the HTTPClient so both are torn down
  // together on every exit path below -- a TLS context leaked once per failed
  // upload would exhaust the heap over a school day of retries.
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
    // Early-exit path: must restore power save here too, or a failure to even
    // open the connection leaves the radio permanently awake.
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

  // Restore whatever the power-save setting was before, on every exit path --
  // success, failure, or abort. Leaving the radio awake after a failed upload
  // would quietly drain the battery for the rest of the day, and a failed
  // upload is exactly the case where nobody is watching.
  WiFi.setSleep(sleepWasOn);

  if (aborted) {
    Serial.printf("upload: %s abandoned -- recording started (will retry)\n", name.c_str());
    return false;
  }
  if (code != 200) {
    // Report HOW FAR it got, not just that it failed. "-3 after 28.9 of 29.5
    // MB" and "-3 after 0.1 MB" point at completely different causes -- the
    // first is the server or connection giving up near the end, the second is
    // something rejecting the request almost immediately.
    float pct = size ? (100.0f * sent / size) : 0.0f;
    Serial.printf("upload: %s failed, HTTP %d after %lu/%lu bytes (%.1f%%) in %lus, heap %u\n",
                  name.c_str(), code, (unsigned long)sent, (unsigned long)size,
                  pct, tookMs / 1000, (unsigned)ESP.getFreeHeap());
    return false;
  }

  Serial.printf("upload: %s sent %lu bytes in %lus (%.0f KB/s)\n",
                name.c_str(), (unsigned long)sent, tookMs / 1000,
                tookMs ? (sent / 1024.0f) / (tookMs / 1000.0f) : 0.0f);

  // Only now, with a 200 confirming the server has every byte, is it safe to
  // consider this file dealt with.
  if (!SD.exists(SENT_DIR)) SD.mkdir(SENT_DIR);
  String dest = String(SENT_DIR) + "/" + name;

  if (!SD.rename(path.c_str(), dest.c_str())) {
    // FAT rename refuses to overwrite, so the usual cause is a file of this
    // name already sitting in /sent. With unique filenames that should now be
    // impossible, but "should be impossible" is not a reason to loop forever
    // if it happens: the first version of this code re-uploaded the same
    // 38MB file every few seconds, indefinitely, because a failed move left
    // it looking pending on the next pass.
    Serial.printf("upload: %s uploaded but could not be moved to %s\n",
                  name.c_str(), SENT_DIR);
    if (!skipFile(name)) {
      Serial.println("upload: skip list full -- pausing uploads this session");
    }
    return true;   // the bytes ARE on the server; this is a tidying failure
  }

  Serial.printf("upload: %s done, moved to %s\n", name.c_str(), SENT_DIR);
  uploadsCompleted++;
  return true;
}

// One file per call. Returning to the poll loop between files keeps eye and
// timer updates flowing during what may be several minutes of uploading --
// the robot should not go unresponsive just because it is busy catching up.
void uploadTick() {
  if (isRecording) return;          // recording always wins
  if (WiFi.status() != WL_CONNECTED) return;

  String name;
  if (!findNextPendingRecording(name)) return;

  uploadInProgress = true;
  uploadRecording(name);
  uploadInProgress = false;
}

// ---- The polling task (core 0 -- parses, never draws) -------------------
void syncTask(void *param) {
  int pollCount = 0;

  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      // Offline is an ordinary state for this device, not an error. Say
      // nothing, change nothing, and check again shortly -- whatever is on
      // screen stays on screen, which is exactly right.
      vTaskDelay(pdMS_TO_TICKS(SYNC_INTERVAL_MS));
      continue;
    }

    String url = String(SYNC_BASE_URL) + "/api/device/state";
    bool fullRefresh = (pollCount % SYNC_FULL_REFRESH_EVERY == 0);
    if (!fullRefresh && lastAppliedRev >= 0) {
      url += "?since=" + String(lastAppliedRev);
    }
    pollCount++;

    // STATIC, NOT PER-ITERATION. This is the single most important line in
    // the sync path once the backend is remote.
    //
    // Declared inside the loop, every poll built a new TLS session from
    // nothing: TCP connect, then a full handshake including verifying the
    // server's certificate chain against the bundle -- real public-key
    // arithmetic, seconds of it on a microcontroller, every five seconds
    // forever. That is what produced the intermittent -1 and -11 errors: the
    // handshake sometimes simply took longer than the request was allowed to.
    //
    // It is also indefensible on battery. The radio is the dominant power
    // draw on this board, and this design kept it awake and the CPU busy
    // doing cryptography 17,000 times a day to fetch a few hundred bytes.
    //
    // Static + setReuse(true) means one handshake, then ordinary requests
    // over the connection already open. The failure mode is benign: if the
    // server closes the connection, HTTPClient reconnects on the next call.
    static WiFiClientSecure secureClient;
    static HTTPClient http;
    static bool tlsConfigured = false;

    http.setReuse(true);        // keep-alive: don't tear the connection down
    http.setTimeout(SYNC_HTTP_TIMEOUT_MS);
    http.setConnectTimeout(SYNC_HTTP_TIMEOUT_MS);

    bool opened;
    if (syncUsesTls()) {
      // Trust settings only need applying once; re-applying would discard the
      // session we are trying to keep.
      if (!tlsConfigured) {
        configureTlsClient(secureClient);
        tlsConfigured = true;
      }
      opened = http.begin(secureClient, url);
    } else {
      opened = http.begin(url);
    }
    if (!opened) {
      syncFailureCount++;
      vTaskDelay(pdMS_TO_TICKS(SYNC_INTERVAL_MS));
      continue;
    }
    http.addHeader("Authorization", String("Bearer ") + DEVICE_SECRET);

    int code = http.GET();

    if (code == 304) {
      // Nothing changed. By far the most common outcome, and the whole
      // reason for sending ?since= -- no body to download, no redraw.
      syncEverSucceeded = true;
      syncLastOkMs = millis();
    } else if (code == 200) {
      String body = http.getString();

      String mode = extractJsonStringValue(body, "mode");
      const long REV_MISSING = -999999L;
      long parsedRev = extractJsonNumberValue(body, "rev", REV_MISSING);

      // VALIDATE BEFORE TRUSTING. A 200 does not mean the response came from
      // our backend. A captive portal -- the thing standing between this
      // device and the internet on most school networks -- answers every
      // request with 200 and a login page. Feeding that HTML to the
      // extractors yields mode="" and no timer fields, and applying it blind
      // would read as "no session running" and STOP A POMODORO THE USER IS
      // IN THE MIDDLE OF. The correct response to an unrecognisable payload
      // is to ignore it completely and keep displaying what we already know.
      bool looksLikeOurs =
          parsedRev != REV_MISSING &&
          (mode == "relaxed" || mode == "sleepy" || mode == "angry" || mode == "urgent");

      if (!looksLikeOurs) {
        syncFailureCount++;
        Serial.println("sync: 200 but payload isn't device state -- ignoring "
                       "(captive portal or wrong URL?)");
      } else {
        SyncState s;
        mode.toCharArray(s.mode, sizeof(s.mode));
        s.rev = parsedRev;
        s.timerActive = extractJsonBoolValue(body, "active", false);
        s.timerRemaining = extractJsonNumberValue(body, "remaining", 0);
        s.timerTotal = extractJsonNumberValue(body, "total", 0);
        String lbl = extractJsonStringValue(body, "label");
        if (lbl.length() == 0) lbl = "FOCUS";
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
      // 401 means the secret is wrong; anything else is usually the backend
      // being down or unreachable. Both are logged and otherwise ignored --
      // there is nothing useful to show the user on a 466x466 face, and
      // blanking the screen because a server is briefly down would be worse
      // than simply continuing with what we already know.
      syncFailureCount++;
      // Negative values are HTTPClient's own errors, not server responses,
      // and the raw number is meaningless without the library header open.
      // Naming them matters here because the three likely causes -- a slow
      // TLS handshake, a sleeping free instance, and a wrong secret -- need
      // completely different fixes, and "HTTP -11" points at none of them.
      const char *why = "";
      switch (code) {
        case -1:  why = " (connection failed -- server asleep, or TLS refused)"; break;
        case -11: why = " (read timeout -- handshake or cold start took too long)"; break;
        case -5:  why = " (connection lost mid-request)"; break;
        case 401: why = " (DEVICE_SECRET here does not match the server's)"; break;
        case 502:
        case 503: why = " (backend waking up -- normal after idle)"; break;
      }
      Serial.printf("sync: HTTP %d%s  [heap %u, rssi %d]\n",
                    code, why, (unsigned)ESP.getFreeHeap(), (int)WiFi.RSSI());
    }

    http.end();

    // Catch up on any recordings waiting to go out. Deliberately AFTER the
    // state poll, so eye and timer updates are never delayed behind what may
    // be several minutes of uploading -- and only one file per pass, so the
    // poll gets a turn between each.
    uploadTick();

    vTaskDelay(pdMS_TO_TICKS(SYNC_INTERVAL_MS));
  }
}

// ---- Applying the result (core 1, from loop() -- draws) -----------------
void syncApplyTick() {
  if (!syncResultPending) return;

  SyncState s;
  if (xSemaphoreTake(syncMutex, 0) != pdTRUE) {
    return;  // task holds it right now; try again next loop, no rush
  }
  s = pendingSync;
  syncResultPending = false;
  xSemaphoreGive(syncMutex);

  applyEyeMode(String(s.mode));

  if (s.timerActive) {
    applyTimerState(s.timerRemaining, s.timerTotal, String(s.timerLabel));
  } else if (timerActive) {
    // Server says no session; we think there is one. The server is the
    // source of truth for whether a session exists -- it is where the user
    // pressed stop.
    applyTimerStop();
  }

  lastAppliedRev = s.rev;
  isSynced = true;   // drives the green/red dot in the control center
}

void startSyncTask() {
  syncMutex = xSemaphoreCreateMutex();
  xTaskCreatePinnedToCore(
      syncTask, "studybot_sync",
      8192,          // stack: enough for plain HTTP. TLS needs ~16384 --
                     // raise this at the same time you switch to https,
                     // or it will crash with a stack canary panic.
      nullptr,
      1,             // low priority: never delay drawing for a network read
      nullptr,
      0);            // core 0, leaving core 1 to loop() and the display
  Serial.println("Sync task started (core 0).");
}

void setup() {
  Serial.begin(115200);
  delay(200);

  // Restore the last known eye mode BEFORE anything draws a face, so a
  // reboot -- flat battery, reset button, a crash in a lecture hall -- comes
  // back showing the real workload instead of a cheerful "relaxed" that
  // happens to be wrong. There may be no network for hours afterwards to
  // correct it, which is precisely why this is worth persisting.
  prefs.begin("studybot", false);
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
    touch.setMaxCoordinates(LCD_WIDTH, LCD_HEIGHT);
    touch.setMirrorXY(true, true);
    Serial.print("Touch controller found: ");
    Serial.println(touch.getModelName());
  } else {
    Serial.println("Touch controller not found -- eyes will still blink, but won't react to touch.");
  }

  pinMode(REC_BUTTON_PIN, INPUT_PULLUP);
  audioHardwareReady = initAudioHardware();
  if (!audioHardwareReady) {
    Serial.println("Audio hardware not fully ready -- eyes will still work, but recording may not.");
  }

  // Short boot chime. Its real job is diagnostic: if you hear this at
  // power-up, then the codec, the amplifier enable line, the I2S output path
  // and the physical speaker connection are all working, and any later
  // silence is a logic problem rather than a hardware one. If you hear
  // nothing here, nothing else in the sound system will work either, so
  // start debugging at the serial log rather than at the call sites.
  playTone(1046, 120);

  if (!canvas->begin()) {
    Serial.println("Display init failed. Check Tools > PSRAM is set to 'OPI PSRAM', and check wiring.");
    while (1) delay(1000);
  }
  canvas->setRotation(SCREEN_ROTATION);  // the real rotation happens here, not on gfx -- see comment above
  gfx->setBrightness(BRIGHTNESS_LEVELS[brightnessLevel]);

#if SD_WRITE_DIAGNOSTIC
  // Same test as before, now that the AMOLED is up. If these fail where
  // the earlier run passed, the display is what's breaking SD access.
  if (audioHardwareReady) sdWriteDiagnostic("AFTER display init");
#endif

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
  server.on("/sound/test", HTTP_POST, handleSoundTest);
  server.on("/sound/test", HTTP_GET, handleSoundTest);
  server.on("/sound/test", HTTP_OPTIONS, handleOptions);
  server.on("/sound/sweep", HTTP_GET, handleSoundSweep);
  server.on("/sound/sweep", HTTP_POST, handleSoundSweep);
  server.on("/sound/sweep", HTTP_OPTIONS, handleOptions);
  server.on("/record/start", HTTP_POST, handleRecordStart);
  server.on("/record/start", HTTP_OPTIONS, handleOptions);
  server.on("/record/stop", HTTP_POST, handleRecordStop);
  server.on("/record/stop", HTTP_OPTIONS, handleOptions);
  server.on("/files", HTTP_GET, handleFilesList);
  server.on("/files", HTTP_OPTIONS, handleOptions);
  // "/files/<name>" (GET/DELETE/OPTIONS) is handled inside handleNotFound()
  // above, since this library can't register a route with a variable
  // filename in the path.
  server.on("/setup", HTTP_GET, handleSetupPage);
  server.on("/setup", HTTP_POST, handleSetupSave);
  server.on("/setup", HTTP_OPTIONS, handleOptions);
  server.onNotFound(handleNotFound);
  server.begin();
  Serial.println("HTTP server ready (serves once WiFi is connected).");

  // Started unconditionally, even with no WiFi: the task checks connectivity
  // itself and idles quietly until there is some. Gating it on a successful
  // connection here would mean a robot that booted somewhere without WiFi
  // never synced again even after walking back into range.
  startSyncTask();
}

// Sleepy-mode breathing cue.
//
// Every guard here exists for a reason, and the reasons are mostly about not
// being annoying: sleepy mode is the 1-2 pending tasks state, which is where
// this robot will spend most of its life sitting on a desk while its owner
// works. A sound that fired often, or during a focus session, or while a
// lecture was being recorded, would get the speaker muted permanently within
// a day, which would also cost the genuinely useful recording chimes.
//
// The interval is randomised rather than fixed so it reads as breathing
// rather than as a metronome, which is both more convincing and less
// irritating over a long session.
void snoreTick() {
  unsigned long now = millis();

  // Not while recording (shared clock bus, and it would land in the lecture),
  // not during a focus session (the screen belongs to the timer and the user
  // is concentrating), not in any other eye mode, and not when muted.
  if (isRecording || timerActive || currentMode != MODE_SLEEPY || soundLevel == 0) {
    nextSnoreMs = 0;   // re-arm, so leaving sleepy mode and returning waits again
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

void loop() {
  handleRecordButton();
  recordingTick();
  snoreTick();
  // Applies whatever the sync task fetched on core 0. Must run here rather
  // than in the task itself -- this is the function that draws, and only
  // core 1 may touch the framebuffer.
  syncApplyTick();

  // The web server must be serviced in setup-AP mode too, not just when
  // joined to a network. WiFi.status() is never WL_CONNECTED while running as
  // an access point, so the original condition alone would leave the setup
  // page unreachable -- the one situation where it is the only way in.
  if (WiFi.status() == WL_CONNECTED || setupApActive) {
    server.handleClient();
  }

  if (WiFi.status() == WL_CONNECTED) {
    if (setupApActive) {
      // Joined a network while the setup AP was still up (either the user
      // completed setup, or a flaky network came back on its own). The AP has
      // done its job and costs power and radio time, so close it.
      stopSetupPortal();
    }
    if (!mdnsStarted) {
      // WiFi wasn't ready during setup() -- catch it here once it comes online
      if (MDNS.begin(MDNS_HOSTNAME)) {
        MDNS.addService("http", "tcp", 80);
        mdnsStarted = true;
        Serial.println("mDNS ready (started late).");
      }
    }
  } else if (!setupApActive && millis() - lastWifiCheckAt > 10000) {
    // Not retrying while the setup portal is open: WiFi.reconnect() would
    // fight the access point for the radio, and the user is in the middle of
    // telling us which network to use anyway.
    lastWifiCheckAt = millis();
    wifiReconnectCount++;
    Serial.println("WiFi disconnected, retrying...");
    WiFi.reconnect();
  }

  unsigned long now = millis();
  bool touchedNow = touchReady && touch.isPressed();

  if (touchedNow) {
    int16_t xArr[1], yArr[1];
    if (touch.getPoint(xArr, yArr, 1) > 0) {
      touchToLogical(xArr[0], yArr[0], lastTouchX, lastTouchY);
    }
  }

  if (touchedNow && !wasTouchedLastFrame) {
    // touch just started
    touchDownAt = now;
    longPressFired = false;
  }

  if (touchedNow && !longPressFired && (now - touchDownAt > LONG_PRESS_MS)) {
    // held for 5s -- open/close the control center
    longPressFired = true;
    pendingTap = false;  // this hold wasn't a tap, cancel any pending decision
    toggleControlCenter();
  }

  if (!touchedNow && wasTouchedLastFrame && !longPressFired) {
    // a short tap just ended
    if (inControlCenter) {
      // already inside the control center -- a single tap acts immediately
      handleControlCenterTap(lastTouchX, lastTouchY);
      pendingTap = false;
    } else if (pendingTap && (now - lastTapUpAt <= DOUBLE_TAP_MS)) {
      // this is the 2nd tap of a double-tap -- open the control center
      pendingTap = false;
      toggleControlCenter();
    } else {
      // could be the start of a double-tap -- wait briefly to find out
      pendingTap = true;
      lastTapUpAt = now;
    }
  }

  wasTouchedLastFrame = touchedNow;

  // if the double-tap window passed with no 2nd tap, treat it as a single
  // tap -- play the normal touch reaction
  if (pendingTap && !touchedNow && (now - lastTapUpAt > DOUBLE_TAP_MS)) {
    pendingTap = false;
    if (!inControlCenter && !isReacting && !isRecording) {
      isReacting = true;
      reactionStartMs = now;
    }
  }

  if (inControlCenter) {
    delay(20);
    return;
  }

  // ---- focus timer ----
  // Owns the screen while active, so it sits ahead of the blink and
  // reaction logic below and returns early.
  //
  // Counts down from millis() deltas rather than assuming this loop runs
  // at any particular rate -- the loop's timing varies with WiFi work and
  // touch handling, so counting iterations would drift badly over 25
  // minutes. Whole seconds are subtracted and the remainder carried
  // forward in timerLastTickMs, so no fraction of a second is lost.
  if (timerActive) {
    unsigned long sinceTick = now - timerLastTickMs;

    // Fractional time left, so the arc can move smoothly between the
    // whole-second steps the digits take.
    float remainingF = (float)timerRemainingSec - (sinceTick / 1000.0f);
    if (remainingF < 0.0f) remainingF = 0.0f;

    if (sinceTick >= 1000) {
      long wholeSeconds = sinceTick / 1000;
      timerRemainingSec -= wholeSeconds;
      timerLastTickMs += wholeSeconds * 1000UL;
      if (timerRemainingSec < 0) timerRemainingSec = 0;

      // Mid-session encouragement, once per elapsed 10 minutes.
      //
      // Driven off elapsed time rather than a fixed interval timer so it
      // cannot fire twice for the same milestone if the loop stalls, and so
      // a session shorter than 10 minutes stays silent -- interrupting a
      // 5-minute sprint would be noise, not encouragement.
      //
      // Never fires in the final 60 seconds: a chime immediately before the
      // end-of-session chime reads as a malfunction.
      long elapsed = timerTotalSec - timerRemainingSec;
      long milestone = elapsed / MOTIVATION_INTERVAL_SEC;
      if (milestone > lastMotivationMilestone && timerRemainingSec > 60) {
        lastMotivationMilestone = milestone;
        playMotivationSound();
      }
    }

    // Redraw when the digits change OR the arc has moved a whole degree.
    //
    // Tying redraws to the arc rather than the clock makes the update rate
    // scale with the timer length automatically: a 1-minute timer sweeps a
    // degree every 0.17s and animates smoothly, while a 25-minute one only
    // needs a frame every 4s. Each repaint pushes a full 466x466 buffer, so
    // there's also a hard floor of 80ms between frames to stop a very short
    // timer from starving WiFi and touch handling.
    int arcDeg = (timerTotalSec > 0) ? (int)(360.0f * remainingF / (float)timerTotalSec) : 0;
    bool digitsChanged = (timerRemainingSec != lastDrawnTimerSec);
    bool arcMoved = (arcDeg != lastDrawnArcDeg);
    bool rateOk = (now - lastTimerDrawMs >= 80);

    if (digitsChanged || (arcMoved && rateOk)) {
      lastDrawnTimerSec = timerRemainingSec;
      lastDrawnArcDeg = arcDeg;
      lastTimerDrawMs = now;
      drawTimerScreen(remainingF);
    }

    // At zero, hold the finished screen and wait for the web app to send
    // /timer/stop. Deliberately NOT auto-dismissing: if the laptop is
    // asleep or off WiFi, "00:00" still on screen is the correct thing
    // to show, and silently reverting to eyes would look like the
    // session never happened.
    delay(20);
    return;
  }

  if (isReacting) {
    unsigned long elapsed = now - reactionStartMs;

    if (currentMode == MODE_RELAXED) {
      // full widen -> happy squint + sparkles -> ease back to crescent
      if (elapsed >= REACTION_DURATION_MS) {
        isReacting = false;
        refreshFace();
        scheduleNextBlink();
      } else if (elapsed < 180) {
        float t = elapsed / 180.0;
        drawFace(lerp(IDLE_OPENNESS, WIDE_OPENNESS, t), false);
      } else if (elapsed < 1400) {
        float t = (elapsed - 180) / 200.0;
        int16_t openness = lerp(WIDE_OPENNESS, SQUINT_OPENNESS, t);
        drawFace(openness, true);
      } else {
        float t = (elapsed - 1400) / (float)(REACTION_DURATION_MS - 1400);
        drawFace(lerp(SQUINT_OPENNESS, IDLE_OPENNESS, t), false);
      }
    } else {
      // styled modes (sleepy/angry/urgent): quick grow-and-settle pulse,
      // since a crescent-style blink/squint doesn't fit these shapes
      if (elapsed >= STYLED_PULSE_MS) {
        isReacting = false;
        refreshFace();
        scheduleNextBlink();
      } else if (elapsed < 200) {
        float t = elapsed / 200.0f;
        drawStyledFace(currentMode, 1.0f + 0.18f * t);
      } else {
        float t = (elapsed - 200) / (float)(STYLED_PULSE_MS - 200);
        drawStyledFace(currentMode, 1.18f - 0.18f * t);
      }
    }

    delay(25);
    return;
  }

  if (now >= nextBlinkAt) {
    if (!isRecording) {
      switch (currentMode) {
        case MODE_RELAXED: playBlink(); break;
        case MODE_SLEEPY: playSleepyBlink(); break;
        case MODE_ANGRY: playAngryBlink(); break;
        case MODE_URGENT: playUrgentBlink(); break;
      }
    }
    scheduleNextBlink();
  }

  delay(20);
}
