# StudyBot — Build Status

*Last updated: 31 July 2026, after the first successful end-to-end run.*

**DONE** — verified, evidence noted · **CHECK** — built, not yet confirmed in
the real world · **OPEN** — known gap

---

## Today's milestone

The full chain ran on real hardware for the first time:

**microphone → SD card → WiFi → Whisper → Groq → database → web UI**

A 21-second recording produced a correctly extracted assignment with the
right resolved date. Every phase is now proven at least once.

---

## Phase status

| Phase | Status | Evidence |
|---|---|---|
| 1–2 · Eyes, touch, WiFi, HTTP API | **DONE** | Runs on the board |
| 3 · Recording to SD, fetch over WiFi | **DONE** | 675,840-byte WAV, RMS 815, clean audio |
| 4 · Whisper + Groq extraction | **DONE** | Correct task, "third august" → 2026-08-03 |
| 5 · Web app | **CHECK** | Planner + Lecture Sync used for real; other pages unviewed |
| 6 · Focus timer on the robot | **CHECK** | Ran, two bugs found and fixed, **fixes not yet retested** |
| 7 · Physical build | **OPEN** | Printing 4–6 August |

---

## Bugs found and fixed today

**SD writes failed after the display initialised.** The card mounted, reported
7664 MB free, and passed every write test — then the first recording failed.
Running identical tests either side of `canvas->begin()` showed 3/3 before and
0/3 after. Cause: the ESP32-S3 has two SPI peripherals and both the display and
the SD card were claiming the same one. The display initialised second and won.
It also degraded the display itself — the eye animation visibly slowed. Fixed by
moving the card to HSPI. No rewiring; the GPIO matrix routes the same four pins
to a different controller.

**The extractor over-extracted.** From *"today we are going to finish Physics
exam 2 and please do the homework of Physics section 3 by third august"* it
created **two** tasks. The exam sentence describes a lesson activity, not
homework, and it was still marked HIGH confidence. This matters because the
robot's expression reads the pending-task count, so a phantom task makes it look
more stressed than reality. Fixed with two new prompt rules, using this exact
sentence as the worked example.

**The timer arc looked frozen.** It only repainted when the digits changed —
0.24° per redraw on a 25-minute timer. Correct, but invisible. Now driven by
fractional time and repainted per whole degree, so the frame rate scales with
timer length.

**The robot's timer lagged the browser.** The countdown value went stale in
transit; the robot started counting from whatever number arrived. Now led by
half the measured round trip.

---

## Left to do

### Immediate — before printing

- [ ] Retest the timer after the arc and lag fixes
- [ ] Re-run the sync and confirm only ONE task comes back
- [ ] Delete the stale "Finish Physics exam 2" task
- [ ] **Record 5+ minutes.** Everything is proven on 21 seconds. A real lecture
      is ~92 MB: sustained SD writing, a long transfer on a −70 dBm link, and
      Whisper taking minutes. Genuinely untested and the most likely place
      something new breaks.
- [ ] Turn off `SD_WRITE_DIAGNOSTIC` and `SD_FORMAT_IF_UNMOUNTABLE`

### Never seen with your own eyes

The whole front end except Planner and Lecture Sync:

- [ ] Dashboard, Journal, Progress, About
- [ ] Inside StudyBot — the scroll-driven exploded view, and whether the Neo
      colours look right
- [ ] Focus Mode's zen mode
- [ ] Any of it on a phone

### Physical build (4–6 August)

- [ ] Print 6 Neo parts, multi-colour: cream head front/back, red body and hood,
      black headphones and button
- [ ] microSD clearance — only ~2.1 mm between board edge and head wall. Fit the
      card once and leave it; it won't be swappable without opening the head
- [ ] Confirm where the microSD slot actually is (reverse of the PCB — inferred,
      not measured)
- [ ] Speaker fit behind the ~29 × 20 mm grille
- [ ] Nothing wide directly behind the PCB — the cavity narrows to 21.9 mm
      half-width, less than the board's own 22.5 mm radius
- [ ] **Don't wire the shell button to GPIO 0** if avoidable, or accept that
      holding it during power-up drops the chip into download mode and the robot
      looks dead
- [ ] Assemble and run untethered on battery — **never tested**

### Product gaps

- [ ] **Recording and the timer both want the screen.** Undefined behaviour if
      you start recording mid-focus-session. The timer currently wins by
      accident, not design.
- [ ] Eye mode ignores deadlines — flat count of unfinished tasks. Deferred
      until there's real usage to tune against.
- [ ] Streaks use UTC, so a late-night session can land on the next day.
- [ ] `/api/sync` blocks for the whole transcription.

### For the MYP, not the build

- [ ] **Use it for real, for at least a week.** Progress is empty until then,
      and MYP wants evidence of a product that was actually used.
- [ ] Photos and video of the assembled robot working
- [ ] Process journal — the debugging history below is the strongest material
- [ ] Evaluation against your original SMART criteria

### Before publishing anything

- [ ] Rotate the Groq API key — it was pasted into chat during testing
- [ ] Move the WiFi password and `API_KEY` into a gitignored `secrets.h`
- [ ] Confirm `Backend/.env` isn't tracked

---

## Debugging history for the journal

Every one of these is a real wrong assumption, a fix that didn't work, and the
eventual cause. That's what MYP asks you to evidence.

- **CO5300 even-pixel bug** — black lines tearing through the eyes
- **A copied virtual environment** — cascading, confusing failures
- **"Next Friday" → tomorrow** — genuine ambiguity in English, not a model failure
- **Deduplication that silently discarded corrections**
- **A 3D face that rendered black three times running** — the texture was fine;
  a decorative bezel had its depth offset backwards and sat in front of it
- **A board modelled as a square instead of a circle** — corners punched through
  the head and into both ears
- **Rays fired through a speaker grille**, mistaken for a rear access hatch
- **SD card that mounted, read, and reported free space perfectly — but couldn't
  be written to.** Every obvious signal said the card was fine. The error message
  said "check the SD card" and the card was never the problem. What isolated it
  was running the *same* test twice with only the display init in between.
- **An extractor that doesn't hallucinate but does over-extract.** The TEDx test
  proved it won't invent assignments from nothing; only real teaching speech
  exposed the subtler failure.
