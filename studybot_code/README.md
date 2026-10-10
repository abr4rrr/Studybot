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

Recording controls, BOOT recording, sounds, expressions, WiFi setup,
authenticated device APIs, website timers, reminders and the offline timer
remain available. The control-center Sync button requests a real server
refresh, and its colour follows successful recent communication.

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

These controls use the sketch, `StudyBotInput.h` and `StudyBotRecording.h`;
keep all three files in this folder when opening or copying the sketch. Upload the
updated sketch to the robot to apply firmware changes. Publishing the
website does not update the robot's firmware.

Physical website synchronization also needs the updated backend. The browser
robot preview uses simulated hardware and does not verify microphone or SD
performance.
