# Sound + Timer Test Runbook

*Written 1 August 2026, after adding speaker support.*

---

## Status: what is actually fixed, and what is only written

Being precise about this matters, because "fixed" and "written but never
run" look identical in a file and completely different on a desk.

| Item | State | Proven? |
|---|---|---|
| Speaker: record start/stop chimes | Written today | **No. Never run on hardware.** |
| Speaker: focus-session encouragement chime | Written today | **No.** |
| Speaker: sleepy-mode breathing sound | Written today | **No.** |
| Boot chime + `/sound/test` endpoint | Written today | **No.** |
| Focus timer arc + lag fixes | Written in a previous session | **No. Build status says applied, not retested.** |
| SD card on HSPI (the SPI conflict fix) | Fixed earlier | Yes, confirmed twice in serial log |
| Extractor over-extraction fix | Written earlier | **No. Still needs the 5-minute lecture test.** |

**Nothing about the sound has been "fixed" in the sense of proven working.**
I cannot compile or flash from here, so what I actually did was:

1. Write the feature against the board's real pins (confirmed from
   Waveshare's own published config, whose microphone pins match the ones
   already working in your firmware).
2. Make every failure mode *identifiable in one step* instead of silent, so
   that if it does not work, you find out why in seconds rather than
   guessing. That is what the boot chime and `/sound/test` are for.
3. Make it instantly reversible: `#define SOUND_ENABLED 0` at the top of
   the `.ino` compiles the entire speaker system out and returns the
   firmware to exactly what you have working now.

**The single most likely reason you heard nothing when you pressed BOOT is
that this code was not on the board yet.** It was written minutes before you
tested. Start at Step 1.

---

## Step 1 — Flash the firmware

This is not a formality. Two of the three symptoms you reported are fully
explained by the board running older firmware.

1. Open `studybot_code/studybot_code.ino` in the Arduino IDE.
2. **Tools → PSRAM must be "OPI PSRAM".** If this is wrong the display
   fails to initialise and the board looks dead.
3. Tools → Port → select the board.
4. Upload. Wait for "Done uploading".
5. Open Serial Monitor at **115200 baud** and press the reset button.

---

## Step 2 — The boot chime (the most important single test)

**Listen to the robot as it powers up.** You should hear one short beep,
about a tenth of a second, shortly after boot.

- **You hear it** → the codec, the amplifier enable line, the I2S output
  path, and the physical speaker connection are ALL working. Any silence
  later is a logic problem, not a hardware one. Skip to Step 4.
- **You hear nothing** → go to Step 3, do not skip it.

In the serial log, look for exactly one of these two lines:

```
ES8311 speaker codec ready.
ES8311 speaker codec init failed -- sounds disabled, recording unaffected.
```

Write down which one you got. That single line splits the problem in half.

---

## Step 3 — If there was no sound: find out which failure it is

Open this in any browser on the same WiFi:

```
http://studybot.local/sound/test
```

It attempts all three sounds and replies with JSON telling you what
happened. Match the reply below.

### `{"ok":false,"reason":"ES8311 codec did not initialise ..."}`

The codec is not responding on I2C. In likely order:

1. **The register sequence is wrong.** This is the most probable cause and
   it is my fault, not yours: I wrote the ES8311 init from the reference
   sequence without being able to verify it on your board. The fix is to
   open Waveshare's own `08_ES8311` demo (in their sample code pack for
   this exact board), find its codec init function, and replace the body of
   `es8311Init()` with their register writes. Their sequence is known-good
   on this hardware.
2. **The I2C address is different.** I used `0x18`, the ES8311 default.
   Scan the bus to check what is actually there. If a device answers at
   `0x19` instead (the chip has a strap-selectable address), change
   `ES8311_I2C_ADDR`.

### `{"ok":false,"reason":"sound level is muted ..."}`

Open the control centre on the robot (double-tap the face, or hold 5s) and
raise the sound level. This one is genuinely just a setting.

### `{"ok":false,"reason":"SOUND_ENABLED is 0 ..."}`

The firmware was compiled with sound switched off. Set `#define
SOUND_ENABLED 1` near the top of the `.ino` and reflash.

### `{"ok":true, ...}` but you still hear nothing

The firmware believes it played three sounds. So the problem is after the
codec:

1. **Is the speaker actually plugged into the speaker connector?** It is a
   small JST connector on the board, easy to have seated imperfectly.
2. **Amplifier enable pin.** I used GPIO46, from Waveshare's config. If
   their board revision differs, the amp never turns on and everything else
   still reports success. Test by temporarily changing
   `digitalWrite(SPK_ENABLE_PIN, LOW)` at the end of `playTone()` to `HIGH`
   so the amp stays on permanently, and listen for faint hiss. Hiss means
   the pin is right and something else is wrong; total silence means the
   pin is wrong.

---

## Step 4 — Record start/stop chimes

1. Press the **BOOT** button once.
   - Expect: a **rising** two-note chime, then the red recording dot on the
     screen.
2. Talk for about ten seconds.
3. Press **BOOT** again.
   - Expect: a **falling** two-note chime, and the eyes return.

Then verify the chimes are **not inside the recording**, which is the whole
reason they are sequenced the way they are:

```bash
export BOT=studybot.local
export KEY=studybot-secret-2026
curl -s "http://$BOT/files?key=$KEY" | python3 -m json.tool
curl -s -o chime_test.wav "http://$BOT/files/lecture_1.wav?key=$KEY"
```

Play `chime_test.wav`. **It should start with your voice, not with a beep.**
If you hear the beep at the start of the file, tell me: it means the tone is
being captured, and the ordering guard needs to change.

---

## Step 5 — Sleepy-mode breathing sound

The snore only plays when **all** of these are true: eye mode is sleepy,
nothing is recording, no focus session is running, and sound is not muted.

1. Make sure the robot is in sleepy mode. Easiest way, from a browser:
   `http://studybot.local/mode` and set it, or just have 1-2 pending tasks
   in the Planner.
2. Leave the robot alone and listen for about a minute.
3. Expect a soft low two-part sound at a **random** interval between 25 and
   45 seconds. The randomness is deliberate, a fixed interval sounds like a
   metronome, not breathing.

**Judge this one by ear and tell me if it is annoying.** I made it quiet and
infrequent on purpose, because sleepy mode is where the robot will spend
most of its life, and a sound you get sick of is a sound you will mute,
which would also cost you the useful recording chimes. If it is still too
much, the honest fix might be to remove it rather than tune it.

---

## Step 6 — Focus-session encouragement chime

Real interval is 10 minutes, which is impractical to test. To test it in one
minute instead:

1. In the `.ino`, change:
   ```c
   #define MOTIVATION_INTERVAL_SEC 600
   ```
   to `60`.
2. Reflash.
3. Start a 5-minute focus session in the web app.
4. Expect a rising three-note chime at roughly 1, 2, 3 and 4 minutes
   elapsed, and **no chime in the final 60 seconds** (a chime immediately
   before the session ends reads as a fault).
5. **Change it back to 600 and reflash** when you are done testing.

Also confirm it does **not** fire repeatedly every 15 seconds. The browser
re-pushes the timer to the robot every 15s to correct drift, and an earlier
version of this logic would have re-triggered on every push. If you hear it
machine-gunning, that guard is broken and I need to know.

**Honest note on this feature:** it is a chime, not speech. You asked for a
motivational *line*. Real spoken lines need pre-recorded audio files on the
SD card, which is a separate piece of work. I did not want to ship a beep
and call it a motivational message.

---

## Step 7 — The 6-second timer desync

I have **not** fixed this, deliberately, because the fix depends on which
direction the error goes and I could not tell from your description. Fixing
the wrong direction would double the error instead of removing it.

Here is what I need. After reflashing:

1. Start a **10-minute** focus session in the web app.
2. Wait about 30 seconds for it to settle.
3. Look at the browser and the robot **at the same moment** and write down
   both numbers exactly. For example: `browser 09:24, robot 09:18`.
4. Wait until you have seen the "Mirrored on the robot (NNN ms)" note under
   the timer in the browser, and write that millisecond number down too.
5. Watch for another 30 seconds and note whether the gap **stays the same,
   grows, or snaps back** at some point.

Those three pieces of information distinguish between the possible causes:

- **Robot shows LESS time than browser** → the lead compensation is
  overshooting. Fix is in `focus.html`, reduce or remove `MAX_LEAD_MS`.
- **Robot shows MORE time than browser** → the value is going stale in
  transit. Fix is to increase compensation, or to timestamp the push and
  have the firmware subtract the transit time itself.
- **Gap resets every 15 seconds, then grows again** → the robot's own
  countdown is running at the wrong rate between resyncs, which is a
  firmware clock problem, a different fix entirely.
- **Gap never resets** → the resync is not reaching the robot at all, and
  the "Mirrored on the robot" note will tell us.

Send me those numbers and I will fix the actual cause rather than a guessed
one.

---

## Step 8 — Still outstanding, unrelated to sound

- **The 5-minute lecture extraction test.** Still not done. Your database
  still contains only the two tasks from the 21-second test, including the
  phantom `Finish Physics exam 2` row that the prompt fix was supposed to
  prevent. Until a 5-minute recording is synced, the extractor fix is
  unverified.
- **Delete that stale phantom task** once the new sync confirms the fix.
- **Turn off `SD_WRITE_DIAGNOSTIC` and `SD_FORMAT_IF_UNMOUNTABLE`** before
  the shell goes on. The second one is genuinely dangerous long-term: while
  it is on, any failed mount wipes the card, and a failed mount can just
  mean a dirty contact.
