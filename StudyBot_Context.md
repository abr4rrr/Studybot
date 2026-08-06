# StudyBot — Project Context

*Rewritten 1 August 2026. Attach this to a new chat and say "here's my project context."*
*This replaces the earlier version, which described the Poko shell and listed Phase 3 as blocked. Both are now out of date.*

---

## What this is

**StudyBot** is Abrar's IB MYP Personal Project: a 3D-printed desk robot with an
animated face that reflects academic workload, plus a companion web application.

The robot records lectures to a microSD card. Later, over WiFi, a laptop app
fetches the file, transcribes it locally with Whisper, and asks a language model
to extract only assignments that were explicitly stated, each attached to a
verbatim quote from the transcript. Those go into a planner. The robot's
expression changes with how many tasks remain unfinished.

**Origin, stated honestly:** the idea came from a viral (almost certainly
fabricated) story about a robot that did its owner's homework. That version was
explicitly rejected as cheating. The real version drafts a list of what was
assigned; the student still does and submits the work. Abrar is open about using
AI assistance to build this, and documents it in the process journal rather than
hiding it.

---

## Current status (1 Aug 2026)

**The full pipeline ran end to end on real hardware on 31 July 2026.**
Microphone → SD card → WiFi → Whisper → Groq → database → web UI.

| Phase | Status |
|---|---|
| 1–2 Eyes, touch, WiFi, HTTP API | Working on hardware |
| 3 Recording to SD, fetch over WiFi | Working on hardware, 31 Jul |
| 4 Whisper + Groq extraction | Working on real data |
| 5 Web app (8 pages) | Built; only Planner and Lecture Sync seen by Abrar |
| 6 Focus timer on the robot | Built; fixes applied but **not retested** |
| 7 Physical build | Printing 4–6 Aug (school workshop) |
| Documentation | Draft 1 complete |

---

## Hardware

- **Board:** Waveshare ESP32-S3-Touch-AMOLED-1.75. Round 45 mm blue PCB, 466×466
  round AMOLED (CO5300, QSPI), dual MEMS mics (ES7210 codec), speaker connector,
  USB-C, onboard LiPo charging.
- **Shell:** Deskimon **"Neo"** (switched from Poko). Six printed parts: head
  front, head back, body, hood, headphones, button. Cream head, red body and
  hood, black headphones. STL files obtained directly from the Deskimon creator,
  so licensing is settled.
- **Card:** 8 GB microSD, already FAT32, mounts without formatting.
- **Network:** robot at `192.168.68.106`, `studybot.local`, RSSI about −70 dBm.
- **Budget:** under BDT 4,000.

### Print estimate (computed from the STL volumes)

124 cm³ solid, about 54 cm³ extruded at 20% infill, roughly 67 g of PLA.
Three colour batches: cream 3–4 h, red 4.5–6 h, black 1–1.5 h on an Ender-class
printer. Total 8–11 h. Print the red body first, it is the longest single part.

---

## The two bugs that mattered most

**SD writes failed after the display initialised.** The card mounted, reported
7664 MB free, read fine, and passed every write test at boot, then the first
recording failed. Running identical test writes either side of `canvas->begin()`
showed 3/3 before and 0/3 after. Cause: the ESP32-S3 has two SPI peripherals and
both the display and the SD card claimed the same one. The display initialises
second and won. It also degraded the display itself, visibly slowing the eye
animation. **Fixed by moving the card to HSPI** (`SPIClass sdSPI(HSPI)`), which
needs no rewiring because the GPIO matrix routes the same four pins to a
different controller.

**The extractor over-extracted.** From *"today we are going to finish Physics
exam 2 and please do the homework of Physics section 3 by third august"* it
created **two** tasks. The exam sentence describes a lesson activity, not
homework, and it was marked HIGH confidence. This matters because the robot's
expression reads the pending-task count, so a phantom task makes it look more
stressed than reality. Fixed with prompt rules 7 and 8, using that exact sentence
as the worked example. **Not yet retested.**

---

## Software layout

```
Personal Project/
  Backend/                 Flask app
    app.py                 page routes + REST API
    db.py                  SQLite: tasks, focus_sessions, journal_entries, exams
    robot.py               HTTP wrapper for the device (never raises)
    extract_tasks.py       Groq extraction + the prompt
    config.py              reads Backend/.env
    templates/             base + 8 pages (index.html is orphaned, safe to delete)
    static/css/studybot.css
    static/js/             app.js, eye-screen.js, robot-3d.js, exploded.js
    static/models/neo/     6 Neo STL parts, centred in a shared frame
  Whisper/transcribe.py    local transcription + device fetch
  studybot_code/           the Arduino firmware
  Tools/check_recording.py checks a WAV is real audio, not silence
  Documentation/           IB guide, framework, 3 samples, Draft 1
```

Run it:
```bash
cd Backend && source ../Whisper/.venv/bin/activate && python app.py
# then http://localhost:5000
```

### Web app

Eight pages sharing one design system: warm cream paper, Fraunces display serif,
Inter body, scrolling marquee bands, scroll-reveal, sticky nav.

Dashboard · Focus (Pomodoro, logs real elapsed time, mirrors to robot) ·
Planner (tasks + exams) · Journal · Progress · Lecture Sync · Inside StudyBot
(scroll-driven exploded view) · About.

**Writing convention: no em dashes anywhere.** All 34 were removed and replaced
with commas, colons, full stops or brackets depending on the sentence. Keep it
that way in the site and in the documents.

### 3D viewer

Neo parts load separately so each carries its own colour. The face screen is a
`CanvasTexture` fed by the same canvas the eye animation draws to.

Gotchas, all learned the hard way:
- The eye canvas is 466×466 (not power-of-two) and updates every frame. With
  three.js's default mipmapped filtering that renders as **solid black**. Set
  `generateMipmaps = false` and `LinearFilter`.
- Forward is **negative Y** in this coordinate frame. Getting that backwards once
  put the decorative bezel in front of the screen, hiding the eyes entirely.
- Internal component positions are **collision-tested** against the real shell
  geometry with a ray-parity point-in-mesh test, not guessed. That test caught a
  board modelled as a 46 mm square whose corners punched through the head and
  into both ears.
- Measured: head cavity 50 mm across at display height, about 22 mm of depth
  behind the board. The body is **not** an open cavity, only a 12–17 mm channel,
  which is why every component lives in the head.
- The head back has a perforated **speaker grille**, a diamond of holes about
  29 × 20 mm centred at display height. An earlier pass fired single rays through
  it and mistook it for a rear access hatch. There is no hatch.
- Exploded view rule: the **shell** opens and travels; the **internals** barely
  move. Otherwise components read as living outside the robot.

---

## Firmware notes

- Full-frame canvas rendering into PSRAM. The CO5300 requires partial updates to
  begin on even pixel boundaries, and getting that wrong tore black lines through
  the eyes. Full frames make the problem structurally impossible.
- Four eye modes: relaxed, sleepy, angry, urgent.
- Endpoints: `GET /status`, `GET/POST /mode`, `POST /record/start|stop`,
  `GET /files`, `GET /files/<name>`, `DELETE /files/<name>`, `POST /timer`,
  `POST /timer/stop`. Writes are key-gated, reads are open, CORS on everything.
- **Timer:** the robot counts down locally between pushes; the browser re-syncs
  only every 15 s. Pushing every second would be 1500 requests per session and
  would stutter on any dropped packet. The browser leads the value by half the
  measured round trip, because time spent in transit is time the robot never
  counts.
- The timer arc uses fractional seconds and repaints per whole degree, so the
  frame rate scales with timer length. Previously it repainted only when the
  digits changed, moving 0.24° at a time on a 25-minute timer, which looked
  frozen.
- **GPIO 0 is the BOOT strapping pin.** Holding it during power-up drops the chip
  into download mode and the robot looks dead. Relevant to the shell button.
- Two temporary flags to switch off once testing is done:
  `SD_WRITE_DIAGNOSTIC` and `SD_FORMAT_IF_UNMOUNTABLE`. The second is dangerous
  long-term: while on, any failed mount wipes the card, and a failed mount can
  just mean a dirty contact.

---

## Documentation

**Draft 1 is complete** (`Documentation/StudyBot_Draft1.docx`, 7 pages).
Contains: learning goal with personal connection, SMART product goal, 10 success
criteria with justification and banded levels, Global Context, and a dated action
plan where every task names the success criteria it serves.

- **Global Context: Scientific and Technical Innovation**, strands "the impact of
  scientific and technological advances on communities and environments" and
  "products, processes and solutions". Chosen over Identities and Relationships,
  and the document explains why, since showing a rejected alternative scores
  better than asserting a choice.
- Criterion A's top band needs *explain* (reasons and causes), *multiple
  appropriate detailed* success criteria, and a plan covering **all** of them.
  SC10 measures impact on the user, which the guide requires and students often
  miss.
- Report due end of MYP5. The build was front-loaded into the break so
  construction would not collide with exams.

---

## What's left

**Immediate**
- Retest the timer after the arc and lag fixes
- Re-run the sync and confirm only one task comes back; delete the stale
  "Finish Physics exam 2" row
- **Record 5+ minutes.** Everything is proven on 21 seconds. A real lecture is
  about 92 MB: sustained SD writing, a long transfer on a −70 dBm link, Whisper
  taking minutes. The most likely place something new breaks.
- Turn off both firmware diagnostic flags

**Never actually looked at**
- Dashboard, Journal, Progress, About, and the whole Inside StudyBot exploded
  view with Neo colours. Verified to load, not verified to look right.
- Any of it on a phone

**Physical (4–6 Aug)**
- Print, assemble, run untethered on battery (never tested)
- microSD clearance is only about 2.1 mm between board edge and head wall. Fit
  the card once and leave it.
- The microSD slot position is inferred, not measured. It is on the reverse of
  the PCB and not visible in any photo.

**Product gaps**
- Recording and the timer both want the screen; behaviour is undefined. The timer
  currently wins by accident, not design.
- Eye mode ignores deadlines, using a flat count. Deliberately deferred until
  there is real usage to tune against.
- Streaks use UTC, so a late-night session can land on the next day.
- `/api/sync` blocks for the whole transcription.

**Before publishing**
- Rotate the Groq API key (pasted into chat during testing)
- Move the WiFi password and `API_KEY` into a gitignored `secrets.h`

---

## Debugging history (the most valuable journal material)

Each is a real wrong assumption, a fix that failed, and the eventual cause.

- CO5300 even-pixel bug tearing black lines through the eyes
- A virtual environment copied instead of recreated, causing cascading failures
- "Next Friday" resolving to tomorrow: genuine ambiguity in English, not a model
  failure
- Deduplication that silently discarded corrections instead of applying them
- A 3D face that rendered black three times running. The texture was fine; a
  decorative bezel had its depth offset backwards and sat in front of it.
- A board modelled as a square instead of a circle, its corners punching through
  the head and into both ears
- Rays fired through a speaker grille and mistaken for a rear access hatch
- **An SD card that mounted, read and reported free space perfectly but could not
  be written to.** Every obvious signal said the card was fine. The error message
  said "check the SD card" and the card was never the problem. What isolated it
  was running the *same* test twice with only the display init in between.
- **An extractor that does not hallucinate but does over-extract.** The TEDx test
  proved it will not invent assignments from nothing; only real teaching speech
  exposed the subtler failure.

---

## Working preferences

- Be critical, not agreeable. Flag flaws and propose better alternatives.
- Distinguish clearly between verified, inferred and guessed, and say which.
- Simplest working version first, then explain how it could evolve.
- No em dashes in any output.
- Concise. Cut words that do not change the meaning.
