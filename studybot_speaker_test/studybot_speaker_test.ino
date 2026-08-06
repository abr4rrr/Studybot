/*
  StudyBot -- standalone speaker test
  ==========================================================================
  Nothing here but the speaker. No display, no WiFi, no SD card, no
  microphone, no eyes. If this makes a sound, the ES8311 path works and the
  problem is somewhere in how the main firmware drives it. If this is silent
  too, the fault is the board or the speaker wiring and no amount of work in
  the main firmware would ever have fixed it.

  WHAT THIS TESTS, AND WHY
  --------------------------------------------------------------------------
  Five rounds of debugging in the main firmware produced a codec that
  reported success on every measurable axis and made no sound: I2S accepted
  the full byte count, the ES8311 acknowledged every register and read them
  back correctly, its state machine reported powered, the volume register
  held its value, and the speaker itself was proven good with a battery.

  Waveshare's own 08_ES8311 demo differs from the main firmware in one way
  that matters, and it is not the register sequence:

      i2s.begin(..., I2S_SLOT_MODE_STEREO, I2S_STD_SLOT_BOTH)

  The main firmware used I2S_SLOT_MODE_MONO, because that is correct for the
  microphone, and playback was bolted onto the same configuration. A codec
  expecting a two-slot I2S frame and receiving a one-slot frame will clock
  in data it cannot interpret and output silence, while every register you
  can read still says it is healthy.

  This sketch therefore copies the demo's I2S configuration exactly, and
  keeps everything else as simple as possible.

  PIN VALUES are taken from Waveshare's own pin_config.h for this board:
      #define MCLKPIN 42   #define BCLKPIN 9   #define WSPIN 45
      #define DOPIN   10   #define DIPIN   8   #define PA    46
  Note their DOPIN/DIPIN are named from the CODEC's point of view, so from
  the ESP32's side dout = 8 and din = 10. Getting that backwards is easy and
  costs hours.

  HOW TO USE
  --------------------------------------------------------------------------
  1. Open this in Arduino IDE. Select the same board settings as the main
     firmware. PSRAM setting does not matter here, nothing uses it.
  2. Upload, then open Serial Monitor at 115200.
  3. It plays a 1 second beep every 2 seconds, forever, and prints what it
     did each time.

  Expected serial output on success:
      I2S started OK
      ES8311 init OK  (reg00=0x80 reg0D=... reg32=...)
      beep #1 ... wrote 64000 of 64000 bytes
*/

#include <Wire.h>
#include "ESP_I2S.h"

// ---- Pins, from Waveshare's pin_config.h ----
#define PIN_I2S_MCLK 42
#define PIN_I2S_BCLK 9
#define PIN_I2S_WS   45
#define PIN_I2S_DOUT 8    // ESP32 -> codec  (their "DIPIN")
#define PIN_I2S_DIN  10   // codec -> ESP32  (their "DOPIN")
#define PIN_PA       46   // power amplifier enable

#define PIN_IIC_SDA 15
#define PIN_IIC_SCL 14
#define ES8311_ADDR 0x18

#define SAMPLE_RATE 16000

I2SClass i2s;
bool codecOk = false;

// --------------------------------------------------------------------------
// ES8311 register access
// --------------------------------------------------------------------------
bool wr(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(ES8311_ADDR);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

bool rd(uint8_t reg, uint8_t *val) {
  Wire.beginTransmission(ES8311_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)ES8311_ADDR, 1) != 1) return false;
  *val = Wire.read();
  return true;
}

// Init for 16 kHz, 16-bit, MCLK = 256 x Fs, codec as I2S slave.
bool es8311Init() {
  bool ok = true;
  ok &= wr(0x00, 0x1F);          // reset everything
  delay(20);
  ok &= wr(0x00, 0x00);          // release reset
  delay(10);

  ok &= wr(0x01, 0x30);          // clock manager: MCLK from pin, clocks on
  ok &= wr(0x02, 0x00);          // MCLK divider 1 (already 256 x Fs)
  ok &= wr(0x03, 0x10);          // ADC oversampling
  ok &= wr(0x04, 0x20);          // DAC oversampling
  ok &= wr(0x05, 0x00);          // ADC/DAC dividers = 1
  ok &= wr(0x06, 0x04);          // BCLK divider
  ok &= wr(0x07, 0x00);          // LRCK high byte
  ok &= wr(0x08, 0xFF);          // LRCK low byte

  ok &= wr(0x09, 0x0C);          // serial in:  16-bit I2S
  ok &= wr(0x0A, 0x0C);          // serial out: 16-bit I2S
  ok &= wr(0x0B, 0x00);
  ok &= wr(0x0C, 0x00);

  ok &= wr(0x10, 0x1F);          // bias / VMID
  ok &= wr(0x11, 0x7F);          // analog powered
  ok &= wr(0x0D, 0x01);          // analog power up
  ok &= wr(0x0E, 0x02);          // output stage on
  ok &= wr(0x12, 0x00);          // DAC on
  ok &= wr(0x13, 0x10);          // DAC -> speaker output
  ok &= wr(0x14, 0x1A);
  ok &= wr(0x1C, 0x6A);

  ok &= wr(0x31, 0x00);          // DAC UNMUTED
  ok &= wr(0x32, 0xC8);          // DAC volume, fairly loud
  ok &= wr(0x37, 0x08);          // ramp, avoids a click
  ok &= wr(0x44, 0x00);          // DAC takes data from I2S, not ADC loopback
  ok &= wr(0x45, 0x00);

  ok &= wr(0x00, 0x80);          // chip state machine ON, codec is I2S slave
  delay(10);
  return ok;
}

// --------------------------------------------------------------------------
// Tone generation
//
// STEREO, so every sample is written twice: once for the left slot, once for
// the right. This is the specific thing being tested. Writing mono samples
// into a two-slot frame is what silence looks like when everything else is
// configured correctly.
// --------------------------------------------------------------------------
void playBeep(uint16_t freqHz, uint16_t ms) {
  digitalWrite(PIN_PA, HIGH);
  delay(2);

  const uint32_t totalFrames = (uint32_t)SAMPLE_RATE * ms / 1000;
  const uint32_t rampFrames = SAMPLE_RATE * 8 / 1000;   // 8 ms fade each end
  static int16_t chunk[256];                            // 128 stereo frames
  uint32_t done = 0, wrote = 0, asked = 0;

  while (done < totalFrames) {
    uint32_t n = totalFrames - done;
    if (n > 128) n = 128;

    for (uint32_t i = 0; i < n; i++) {
      uint32_t s = done + i;
      float amp = 1.0f;
      if (s < rampFrames) amp = (float)s / rampFrames;
      else if (s > totalFrames - rampFrames) amp = (float)(totalFrames - s) / rampFrames;
      int16_t v = (int16_t)(sinf(2.0f * PI * freqHz * (float)s / SAMPLE_RATE) * amp * 12000.0f);
      chunk[i * 2]     = v;   // left
      chunk[i * 2 + 1] = v;   // right
    }

    size_t want = n * 2 * sizeof(int16_t);
    wrote += i2s.write((uint8_t *)chunk, want);
    asked += want;
    done += n;
  }

  delay(10);                      // let the tail out before killing the amp
  digitalWrite(PIN_PA, LOW);

  Serial.printf("  wrote %u of %u bytes\n", (unsigned)wrote, (unsigned)asked);
}

// --------------------------------------------------------------------------

void setup() {
  Serial.begin(115200);
  delay(1500);                    // give the serial monitor time to attach
  Serial.println();
  Serial.println("=== StudyBot standalone speaker test ===");

  pinMode(PIN_PA, OUTPUT);
  digitalWrite(PIN_PA, LOW);

  Wire.begin(PIN_IIC_SDA, PIN_IIC_SCL);

  // Report what is actually on the bus, so a missing codec is obvious
  // rather than being inferred from silence.
  Serial.print("I2C devices:");
  for (uint8_t a = 8; a < 120; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) Serial.printf(" 0x%02X", a);
  }
  Serial.println();

  // EXACTLY the demo's I2S configuration. Stereo with both slots is the
  // difference being tested; the main firmware used mono.
  i2s.setPins(PIN_I2S_BCLK, PIN_I2S_WS, PIN_I2S_DOUT, PIN_I2S_DIN, PIN_I2S_MCLK);
  if (!i2s.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT,
                 I2S_SLOT_MODE_STEREO, I2S_STD_SLOT_BOTH)) {
    Serial.println("I2S start FAILED -- nothing else can work, stopping.");
    while (true) delay(1000);
  }
  Serial.println("I2S started OK");

  codecOk = es8311Init();
  uint8_t r00 = 0, r0D = 0, r32 = 0;
  rd(0x00, &r00); rd(0x0D, &r0D); rd(0x32, &r32);
  Serial.printf("ES8311 init %s  (reg00=0x%02X reg0D=0x%02X reg32=0x%02X)\n",
                codecOk ? "OK" : "FAILED", r00, r0D, r32);
  if (!codecOk) {
    Serial.println("  -> codec did not accept its configuration. Check 0x18 is in the I2C list above.");
  }

  Serial.println("Beeping once every 2 seconds. Listen to the speaker.");
}

void loop() {
  static uint32_t n = 0;
  n++;
  Serial.printf("beep #%u\n", (unsigned)n);
  playBeep(1000, 1000);
  delay(1000);
}
