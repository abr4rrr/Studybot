# StudyBot — Hardware Test Runbook

*For the bare board, before printing. Nothing here needs the shell.*

Work through these in order. Each stage isolates one thing, so when
something fails you know which. Skipping ahead means a failure at stage 6
could have five possible causes instead of one.

Write down what happens at each stage — this is process journal material,
and the failures are worth more than the passes.

---

## Before you start

- microSD card formatted **FAT32** (not exFAT — the Arduino SD library
  won't mount exFAT). Small cards are safer here; 32 GB or under.
- Card inserted into the board.
- Board on USB, serial monitor open at **115200 baud**.
- Backend running: `cd Backend && source ../Whisper/.venv/bin/activate && python app.py`

Set these once in your terminal so the commands below just work:

```bash
export BOT=studybot.local
export KEY=studybot-secret-2026        # must match API_KEY in the .ino
```

---

## Stage 1 — Flash, and check nothing broke

The firmware changed since it last ran on this board: the focus-timer
screen was added, which touched `refreshFace()` and the main loop. So the
first thing to verify is not the new feature — it's that the old ones
still work.

1. Compile and upload. **Tools → PSRAM must be "OPI PSRAM"**, or the
   display fails to initialise.
2. Watch the serial log during boot.

**Expect to see:**

- `Touch controller found: ...`
- Something about audio hardware initialising
- WiFi connecting, then `mDNS ready -- try http://studybot.local/`
- `HTTP server ready`

**Then check by eye:**

- [ ] Eyes appear and blink on their own
- [ ] A single tap gets a reaction
- [ ] Double-tap or a 5-second hold opens the control centre

If the eyes don't come back, stop here — that's a regression from the timer
changes, and everything downstream will be confusing until it's fixed.

```bash
curl -s http://$BOT/status | python3 -m json.tool
```

- [ ] Responds
- [ ] `"audio_hardware_ready": true` ← **if this is false, the mic will record silence**
- [ ] `"timer_active": false`

---

## Stage 2 — Does the card mount?

If `audio_hardware_ready` was false, the problem is here or in the codec.

```bash
curl -s "http://$BOT/files?key=$KEY" | python3 -m json.tool
```

- [ ] Returns a list (empty is correct — nothing recorded yet)
- [ ] Not an error about the SD card

**If it fails:** check the card is FAT32, reseat it, try a different card.
A card that works in your laptop can still fail on the board — SD on
microcontrollers is fussier about formatting than desktop OSes are.

---

## Stage 3 — Record something

Talk continuously while recording. Say something with a fake deadline in
it, so this same file is useful again at stage 6:

> "For homework, finish the chapter four problem set. It's due next Friday,
> and submit it as a PDF on ManageBac."

Then read anything else aloud for 20–30 seconds so there's enough audio.

**Start and stop with the BOOT button** (press once to start, once to stop),
or over WiFi:

```bash
curl -s -X POST http://$BOT/record/start -H 'Content-Type: application/json' -d "{\"key\":\"$KEY\"}"
# ... talk ...
curl -s -X POST http://$BOT/record/stop  -H 'Content-Type: application/json' -d "{\"key\":\"$KEY\"}"
```

- [ ] Serial log shows bytes being written, and the number grows
- [ ] Stopping reports a sensible total

```bash
curl -s "http://$BOT/files?key=$KEY" | python3 -m json.tool
```

- [ ] `lecture_1.wav` (or similar) is listed
- [ ] **Size is not zero, and not tiny.** 16 kHz × 16-bit mono ≈ **32 KB per
      second**, so 30 seconds ≈ 1 MB. A file far smaller than that means
      recording stopped early or never really started.

---

## Stage 4 — Get it onto the laptop, and check it isn't silence

**This is the stage that catches the most dangerous failure.** A
misconfigured codec writes a valid WAV full of zeros. Nothing errors.
Whisper returns an empty transcript. The extractor honestly reports no
assignments. Everything "works" and produces nothing.

```bash
curl -s -o lecture_1.wav "http://$BOT/files/lecture_1.wav?key=$KEY"
ls -la lecture_1.wav
python3 Tools/check_recording.py lecture_1.wav
```

- [ ] Downloads, size matches what the device reported
- [ ] `check_recording.py` says **PASS**

**If it says SILENT or EFFECTIVELY SILENT** — the transfer and file format
are fine, the microphone isn't. Do not move on; nothing downstream can
work. Check in this order:

1. `audio_hardware_ready` in `/status`
2. The ES7210 register init actually running at boot (serial log)
3. The I2S pin assignment against the board's documentation
4. Whether the mic is muted or gain is at zero in the codec config

**Also listen to it.** Open the file and play it. Your ears will catch
problems no amplitude check will — wrong sample rate sounds
chipmunked or slowed, and a mono/stereo mix-up sounds obviously wrong.

---

## Stage 5 — Transcribe it locally

Still one step at a time: this tests Whisper alone, with a file already
proven good.

```bash
cd Whisper
source .venv/bin/activate
python transcribe.py --file ../lecture_1.wav
```

- [ ] Produces text
- [ ] The text roughly matches what you said

Whisper mishearing subject names or numbers is normal and expected — the
`source_quote` shown in the Planner exists precisely so you can catch that.
Note any mishearings; they're good journal material.

---

## Stage 6 — The full pipeline

**This is the moment the project becomes real.** Everything before this
proves the parts; this proves the chain.

In the web app → **Lecture Sync**:

1. Click **Refresh** under "On the robot" — your file should be listed.
   (If the list works, the device API and the backend are talking.)
2. Click **Use**, set the lecture date to today, press **Sync now**.
3. Wait. Whisper on CPU is slow — minutes for a real lecture.

- [ ] Reports how many assignments it found
- [ ] The task appears in **Planner**
- [ ] Clicking the task title reveals the `source_quote` — and it's a real
      sentence you actually said
- [ ] The due date resolved sensibly from "next Friday"
- [ ] The robot's eyes changed mode as the pending count rose

**If it finds nothing** but the transcript at stage 5 was good, that's the
extractor being cautious, not broken. Check the transcript contains a clear
assignment statement. The model is deliberately instructed not to invent
things — that's the behaviour you tested for and wanted.

---

## Stage 7 — Focus timer on the screen

This firmware has never run on hardware. The logic is verified; the pixels
aren't.

In the web app → **Focus**, set 1 minute of work, press **Start**.

- [ ] The robot switches from eyes to the countdown ring
- [ ] The amber arc shrinks clockwise as time passes
- [ ] The digits count down smoothly and match the browser
- [ ] "FOCUS" appears under the time
- [ ] Under the timer in the browser it says "Mirrored on the robot"

**Things worth judging by eye, since I couldn't:**

- Is the text the right size, or too big / too small for the circle?
- Is the ring too thick or thin?
- Is anything clipped at the edge of the round display?

Then:

- [ ] Let it run out — the break should start automatically and the label
      change to **BREAK**
- [ ] Press **Stop** mid-session — the robot should return to eyes
- [ ] Turn WiFi off mid-session — the robot should **keep counting on its
      own**. That's the local-tick design; if it freezes, the resync logic
      is doing more than it should.

---

## Stage 8 — Leave it running

Not a test, but the thing MYP actually wants evidence of.

- [ ] Use it for real for a few days: real tasks, real focus sessions
- [ ] Confirm the eye mode matches how buried you actually feel
- [ ] Check the Progress page once there's genuine data in it
- [ ] Note anything that annoys you — that list is your evaluation section

---

## Known things to watch for

**The eye mode ignores deadlines.** It counts unfinished tasks, so
something due in three weeks weighs the same as something due tomorrow.
Once you've used it a while you'll have a real opinion on whether that's
wrong — that opinion is what to tune it against.

**`/api/sync` blocks the tab** for the whole transcription. Expected, not a
bug. Leave the tab open.

**Recording and the timer both want the screen.** Nothing defines what
happens if you start recording mid-focus-session. Try it and see what it
does — then decide what it *should* do.

---

## Before printing (4–6 August)

Ideally stages 1–7 pass first, so you're printing around electronics you
know work rather than discovering a firmware problem after assembly.

With the board in hand, also check:

- [ ] **microSD clearance.** Only ~2.1 mm between the board edge and the
      head's inner wall. Confirm the card and its socket don't foul the
      shell. Accept that it won't be swappable without opening the head.
- [ ] **Where the microSD slot actually is** on the PCB — it's on the
      reverse and its position in the 3D diagram is inferred, not measured.
- [ ] **Speaker fit.** The grille in the head back measures ~29 × 20 mm.
      Check your speaker fits behind it.
- [ ] **Nothing wide directly behind the PCB** — the cavity narrows to
      21.9 mm half-width, less than the board's own 22.5 mm radius.
- [ ] Neo is **6 parts** and multi-coloured: cream head front and back, red
      body and hood, black headphones and button. Plan filament changes.
