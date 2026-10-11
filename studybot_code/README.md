# StudyBot firmware

Open `studybot_code.ino` in Arduino IDE. Keep the existing private `secrets.h`
in the same folder; do not include its contents in screenshots or commits.

Use **esp32 by Espressif Systems** (currently installed: 3.3.12), with:

| Setting | Value |
| --- | --- |
| Board | ESP32S3 Dev Module |
| PSRAM | OPI PSRAM |
| Flash size | 16MB |
| Partition | 16M Flash (3MB APP/9.9MB FATFS) |
| USB mode | Hardware CDC and JTAG |
| USB CDC on boot | Enabled |
| Upload mode | UART0 / Hardware CDC |
| Erase all flash | Disabled |
| Serial Monitor | 115200 baud |

The sketch uses the existing GFX Library for Arduino 1.6.9 and SensorLib 0.5.0.
On an Apple Silicon Mac, use the Apple Silicon version of Arduino IDE.

The microSD card must already be FAT32. Startup mounts it without formatting,
creating sample files or deleting recordings. If creating a recording fails,
the firmware retries once after remounting the card.

Recording controls, BOOT recording, expressions, WiFi setup,
authenticated device APIs, website timers, reminders and the offline timer
remain available. The control-center Sync button requests a real server
refresh, and its colour follows successful recent communication.

StudyBot operates silently. Speaker playback has been removed and the speaker
amplifier stays off; microphone recording remains available.

A small battery icon and percentage appear at the top of every screen. The
firmware reads the board's AXP2101 fuel gauge every five seconds without
changing charging or power settings. Green with a lightning mark means charging;
red means 15% or less. With USB power and no battery, it shows `USB`.
An unavailable gauge or invalid percentage shows `--%` rather than a guessed level.

Eyes use antialiased edges and eased, 280-millisecond blinks, with animation
frames scheduled every 16 milliseconds. Solid eye areas are filled as spans;
only curved edges need per-pixel coverage calculations. Blinks transfer just
the eye region, while zap animations also include the sparkles. Static battery
and recording indicators stay in place. Partial display regions follow the even
coordinate alignment used in the [manufacturer's example](https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-1.75/blob/main/examples/arduino/08_ES8311/08_ES8311.ino).
The running timer ring has a
124-pixel radius; the existing button sizes and touch targets are unchanged.

Keep the current upright face orientation, with the SD-card slot at the top:

- Swipe down from that edge to open the control panel. Swipe up or tap its
  close icon to return.
- Swipe left or right to open the app list. Tap an app to open it, and use
  the back arrow to return.
- Double tap the idle face for the zap animation. A single tap on the idle
  face does not change its expression.
- Press BOOT briefly to start or stop recording, or use Record class.
  A small red dot stays visible above the face or timer while recording.
  It only shows status: touching it, swiping or changing screens does not
  stop recording. Stop through BOOT or the Record class button.
  A failed start opens Record class
  with a microphone/SD-card error instead of showing a recording indicator.

WAV headers and audio are checkpointed every two seconds to reduce data
loss during an unexpected restart. Empty or header-only WAV files are
excluded from the upload queue so they cannot block later recordings.
Existing recordings are preserved. The Serial Monitor identifies deliberate
stops and prints the ESP32 reset reason at startup.

Keep the sketch and its `StudyBot*.h` headers together when opening or copying
the sketch. Upload the
updated sketch to the robot to apply firmware changes. Publishing the
website does not update the robot's firmware.

Physical website synchronization also needs the updated backend. The browser
robot preview uses simulated hardware and does not verify microphone or SD
performance.
