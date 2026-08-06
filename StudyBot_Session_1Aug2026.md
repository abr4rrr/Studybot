# StudyBot — Session Summary, 1 August 2026

*Attach this to a new chat along with `StudyBot_Context.md` and say "here's
where I got to." It covers everything done in this session and, more
usefully, everything still unproven.*

---

## What changed in this session

### 1. Documentation — Draft 2 written

`Documentation/StudyBot_Draft2.docx`

- **Origin story rewritten.** The viral-robot-post narrative is gone
  entirely. Section 1 now opens on exam-season overwhelm: classwork, term
  exams and finals landing together, losing track of tasks, struggling to
  hold focus on one thing while others compete for attention. Then the
  capacity-not-willpower argument, then wanting a study companion present
  during class rather than another app to remember to open, then the honest
  motivation point, then wanting to build something physical.
- **Product-already-built evidence removed** from sections 1 to 3, since
  Criterion A must not claim the product exists yet. Two specific lines
  went: "Phases 1 to 5 already work" in the Achievable box, and the
  past-tense "the build was deliberately front-loaded" in Time-bound, which
  now reads as a forward plan.
- Sections 4 and 5 (Success Criteria, Action Plan) left as they were,
  including the "Complete" statuses, on the reading that Criterion B is
  where building happens.

**Known gap flagged and not yet resolved:** the new origin story promises
lecture notes and "check what I missed," but SC1-SC10 only scope to
extracted assignments. Either the personal-connection section overclaims,
or there is a real feature gap. Worth deciding before the next draft.

### 2. Public demo deployment — built and verified

`studybot-demo/` — a separate, clean copy of the web app with sample data,
ready to push to GitHub and host on Render. `DEPLOY.md` inside has the exact
steps.

- Verified end to end in a sandbox: seeded, booted under gunicorn, all pages
  returned 200, banner rendered, eye-mode maths correct, re-seeding proved
  idempotent, robot-unreachable handled cleanly.
- **Render, not Vercel.** Vercel is serverless: the blocking transcription
  call and SQLite would both break there. Render runs Flask as a persistent
  process, so nothing had to be redesigned.
- Free tier sleeps after 15 minutes idle and takes 30-60 s to wake. **Open
  the link a few minutes before presenting.**
- `DEMO_MODE=1` shows a banner saying it is sample data, not real usage.
  This matters for SC10 integrity: nobody should mistake seeded data for
  evidence of real use.
- **Deliberately not multi-user.** There is no login and one shared
  database, so putting the real app on a public URL would let anyone edit
  your journal. Letting others "build their own" honestly means publishing
  the code so they run their own local instance, not a shared backend. Worth
  a line in the documentation's future-evolution section.

### 3. Backend autostart

`Backend/com.abrar.studybot.plist` + `AUTOSTART_SETUP.md`. Two commands, run
once, and Flask starts at every login. Not yet confirmed installed — the
backend was found not running later in the session.

### 4. Speaker support — written, still not working

Firmware changes in `studybot_code.ino`, all behind `#define SOUND_ENABLED 1`
so setting it to `0` reverts everything.

- Rising chime on record start, falling on stop, sequenced so neither lands
  inside the recording.
- Encouragement chime every `MOTIVATION_INTERVAL_SEC` (600) of elapsed focus
  time, guarded so the browser's 15-second resync cannot re-trigger it.
- Sleepy-mode breathing sound at randomised 25-45 s intervals, silent during
  recording, focus sessions, other eye modes, and when muted.
- Boot chime, `/sound/test` and `/sound/sweep` diagnostic endpoints.
- The existing sound-level slider now actually drives DAC volume.

**It does not make any sound yet. See the debugging section below.**

### 5. Test material

- `Lecture_Test_Script_5min.md` — a 5-minute biology lecture to read aloud.
  Contains two genuine assignments (a paragraph due Thursday, chapter 12
  reading due Tuesday) and one trap sentence about finishing a worksheet in
  class, modelled directly on the over-extraction bug.
- `Sound_And_Timer_Test.md` — step-by-step runbook.
- `studybot_speaker_test/studybot_speaker_test.ino` — standalone speaker
  test, no display/WiFi/SD/mic. **This is the next thing to run.**

---

## The ES8311 speaker debugging (strong process-journal material)

Six attempts, no sound. Recording this honestly because the failures are
worth more than a fix would have been.

**The symptom that made this hard:** every measurable signal reported
success. I2S accepted the full byte count at the correct rate, the codec
acknowledged every register write and read the values back correctly, its
state machine reported powered, the volume register held its value, and the
speaker was independently proven good with a battery click test. Only
listening disagreed.

**Genuine bugs found and fixed along the way:**

1. `reg00` bit 7 (`CSM_ON`, the chip state machine) was never set. A
   read-modify-write intended to select slave mode faithfully preserved bit
   7 as it found it, which was zero. Caught only because the diagnostic read
   registers back rather than trusting write acknowledgements.
2. Register `0x31`, the DAC mute, was never cleared.
3. Register `0x44` was set to `0x08` with a comment claiming it selected
   "I2S in, not ADC loopback". Bit 3 *is* the loopback, so the value did the
   opposite of the comment and disconnected the DAC from the I2S stream.
4. DAC oversampling was set to the ADC's value, and the BCLK divider was one
   out.

**Wrong turns, and why:**

- I based the pin map on a third-party ESPHome config that listed a single
  shared MCLK. Waveshare's own `pin_config.h` has two MCLK defines, which
  led to changing the speaker MCLK to GPIO 16. **That was wrong** — their
  `08_ES8311` demo passes `MCLKPIN` = 42, the same pin as the microphone.
  GPIO 16 is defined in the header but unused by the demo.
- Chased a TCA9554 I/O expander at 0x20 as a possible amplifier enable.
  Tested high and low, both silent. The expander's pins were all inputs by
  default, meaning the firmware had never used it. Waveshare's header
  confirms `#define PA 46`, so the original GPIO46 was right.

**The current live hypothesis, untested:** Waveshare's demo calls

```cpp
i2s.begin(..., I2S_SLOT_MODE_STEREO, I2S_STD_SLOT_BOTH);
```

while the firmware used `I2S_SLOT_MODE_MONO`, which is correct for the
microphone and was inherited by playback. A codec expecting a two-slot I2S
frame and receiving one slot will clock in data it cannot interpret and
output silence, with every readable register still reporting health. That
fits every observation.

`studybot_speaker_test.ino` tests exactly this, in isolation. Outcomes:

- **Beeps** → port the stereo configuration into the main firmware.
- **Silent but serial shows `I2S started OK` and `ES8311 init OK` with
  `reg00=0x80`** → software is correct and the fault is the amplifier or SPK
  connector on the board.
- **`0x18` missing from the I2C scan** → codec unreachable, board fault.

**Also needs reverting in the main firmware once resolved:** the speaker
MCLK is currently set to GPIO 16 and should go back to 42. The I2S
mode-switching added around playback may also be unnecessary, and it carries
real risk — it tears down and rebuilds the peripheral that recording depends
on.

---

## Still unproven, in priority order

**Highest priority, has a deadline**

1. **The 5-minute lecture extraction test has still not been run.** The
   database still contains only the two tasks from the 21-second test,
   including the phantom `Finish Physics exam 2` row the prompt fix was
   meant to prevent. Until a 5-minute recording is synced, the extractor fix
   is unverified. This is SC2, a real success criterion.
2. **Delete that phantom task** once the new sync confirms the fix.
3. **Turn off `SD_WRITE_DIAGNOSTIC` and `SD_FORMAT_IF_UNMOUNTABLE`** before
   the shell goes on. The second is dangerous: while on, any failed mount
   wipes the card, and a failed mount can just mean a dirty contact.
4. **Print 4-6 August**, workshop access is limited to those dates.

**The timer desync, deliberately not fixed**

The robot and browser differ by about 6 seconds. Not fixed because the
correct fix depends on the direction of the error, and guessing wrong would
double it rather than remove it. Needed: both numbers read at the same
moment, the "Mirrored on the robot (NNN ms)" figure, and whether the gap
stays constant, grows, or snaps back every 15 seconds.

- Robot shows **less** time → lead compensation overshooting, fix in
  `focus.html`.
- Robot shows **more** → value going stale in transit, compensate more.
- Gap resets every 15 s then regrows → firmware countdown rate is wrong.
- Gap never resets → resync is not reaching the robot.

Note the previous session's timer fixes may never have been flashed, which
would explain the symptom entirely.

**After the sound question is settled**

- Verify a recording still contains real audio, since playback now
  reconfigures the I2S peripheral that recording depends on.
- Decide whether the sleepy breathing sound is too annoying to keep.
- Spoken motivational lines would need pre-recorded WAVs on the SD card.
  What exists now is a chime, not speech.

**Before publishing**

- Rotate the Groq API key, it was pasted into chat during testing.
- Move the WiFi password and `API_KEY` into a gitignored `secrets.h`.
- Confirm `Backend/.env` is not tracked.

---

## Honest scope note

Sound appears in **none** of the ten success criteria. The extraction test,
the print run, and four weeks of real use all do. If the standalone test
does not resolve the speaker quickly, `SOUND_ENABLED 0` and ship it silent.
The debugging above is genuinely strong evidence for Criteria B and C — a
documented dead end with register-level reasoning and a deliberate descoping
decision scores better than a feature that was never in the criteria.
