# StudyBot — Session Summary, 3 August 2026

*Attach this to a new chat along with `StudyBot_Context.md` and say "here's
where I got to." It covers everything done in this session and, more
usefully, everything still unproven.*

**Session theme:** turning StudyBot from a home-network-only prototype into
something that works when you carry it to school — and making the backend
safe to put on the public internet.

---

## The architectural problem this session solved

Every version of StudyBot before today had the backend open a connection **to**
the robot at `studybot.local`. That works only while both sit on the same
network. The moment either moves — the backend to a cloud host, or the robot
into your school bag — it breaks completely. Not slowly, not intermittently:
a device behind a NAT router or a school firewall has no address the outside
world can dial, and no choice of hosting provider changes that.

So the direction was inverted:

```
BEFORE:  backend  →  robot     (push — requires same LAN)
AFTER:   robot    →  backend   (pull — works from anywhere)
```

The robot now makes **outbound** requests, which essentially every network
permits. From your side nothing looks different: tick a task in the browser,
the eyes change. The only visible cost is up to ~5 seconds of latency instead
of near-instant, which for a mood display is unnoticeable.

**What this buys:** robot at home + you at school works. Laptop closed works.
Phone on mobile data works. None of those were possible before.

---

## What changed in this session

### 1. Backend — device pull endpoint

`Backend/robot.py`, `Backend/db.py`, `Backend/app.py`

`GET /api/device/state` returns what the robot should display right now:

```json
{"mode":"urgent","timer":{"active":true,"remaining":1420,"total":1500,"label":"FOCUS"},"rev":42}
```

Four decisions worth remembering:

- **Timer stored as an absolute deadline, not a countdown.** `remaining` is
  recomputed on every request, so it is correct whether the robot polls one
  second or ten minutes later — including after the device reboots mid-session.
- **`set_device_timer` takes *remaining*, not duration.** The browser re-sends
  timer state to correct drift; computing the deadline from `total` would have
  silently restarted the countdown on every correction and a 25-minute
  Pomodoro would never have ended. This nearly shipped.
- **Drift corrections don't bump `rev`.** A sub-second correction shouldn't
  wake the radio and redraw a 466×466 canvas.
- **`?since=<rev>` returns 304.** The common poll result is "nothing changed",
  and a bodyless 304 is far cheaper for a battery-powered device polling all day.

Auth is a bearer token compared with `hmac.compare_digest`. An unset
`DEVICE_SECRET` returns 401 to everyone — the failure mode of forgetting to
set it is "the robot doesn't sync", never "anyone can read my workload".

### 2. Firmware — offline-first

`studybot_code/studybot_code.ino`

- **NVS persistence.** Last eye mode saved to flash, restored at boot. A reset
  in a lecture hall comes back showing your real workload rather than a
  default that may stay wrong for hours. Written only on actual change —
  flash has a finite erase budget, and polling all day would otherwise burn
  ~17,000 pointless writes daily.
- **Shared apply helpers.** `applyEyeMode` / `applyTimerState` /
  `applyTimerStop` extracted from the HTTP handlers, so the push path and the
  pull path run identical code instead of two copies that drift apart.
- **`syncTask` on core 0** polls every 5s, parses, and **never draws**. All
  drawing stays in `syncApplyTick()` on core 1, because two cores writing the
  same framebuffer corrupts it. `HTTPClient` blocks, so polling inside `loop()`
  would stutter the countdown.

**Bug caught before it shipped:** a captive portal — the thing on most school
WiFi — answers *every* request with HTTP 200 and an HTML login page. The
parser found no timer fields, which `syncApplyTick` would have read as "no
session running" and **stopped a Pomodoro mid-session**, at school, which is
exactly where it would have happened. Responses are now validated as genuinely
ours (parseable `rev` plus a recognised mode) before any of it is applied.

### 3. Recording upload — device pushes, server receives

`Backend/app.py` (`/api/device/upload`), firmware `uploadTick()`

Recordings stay in the SD root until uploaded, then move to `/sent/`. Which
directory a file is in *is* the record of whether it was uploaded — no
manifest to fall out of sync, and nothing is deleted before confirmation.

**Recording always wins.** `RecordingAwareFile` wraps the SD file and checks
`isRecording` inside `read()` — the only place a check can sit, since
`HTTPClient` streams the whole file internally. Press record mid-upload and
the transfer abandons itself instantly. Corrupting a lecture is
unrecoverable; a cancelled upload just retries.

Server side: streamed writes (a 38MB lecture never sits in RAM),
`secure_filename` against path traversal, atomic `.part`-then-rename,
Content-Length verification so a truncated upload can't masquerade as
complete, and dedupe so a lost ACK doesn't accumulate copies.

**Verified on hardware**, including the abort path:

```
upload: sending lecture_1.wav (359468 bytes)...
Recording started: /lecture_3.wav
upload: lecture_1.wav abandoned -- recording started (will retry)
upload: sending lecture_1.wav (359468 bytes)...
upload: lecture_1.wav done, moved to /sent
```

### 4. Two bugs found by running it

**Filename reuse → infinite loop, and silent data loss.**
`nextRecordingFilename()` scanned only the SD root for a free index. Once a
file moved to `/sent/`, its number was free again — so a later recording
reused it, the move collided, and the upload retried forever. The worse half
was invisible: a second `lecture_2.wav` **overwrote the first one on the
server** and returned 200 while doing it. A lecture would have vanished with
nothing reporting a problem.

Fixed on both sides. Recording numbers now come from a monotonic counter in
NVS — flash, not the SD card, so it survives the card being wiped. And the
server refuses to overwrite a same-named file with different content, saving
as `lecture_2__2.wav` instead. That check stays even though the firmware no
longer reuses names: audio is the one thing here you cannot regenerate.

Also added a **skip list**, so a file that can't be moved gets stepped over
instead of blocking every recording behind it forever.

### 5. Transcription moved to a background job queue

`Backend/jobs.py` (new), `Backend/db.py`, `templates/lecture_sync.html`

`/api/sync` used to run the whole pipeline inline. At 15–20 minute lectures,
6–7 a day, that means a browser request hanging for tens of minutes and timing
out — and a user who presses the button again starts the same expensive work a
second time in parallel. `app.py`'s own docstring predicted this:

> *"If this ever needs to not freeze the tab while running, the honest fix is
> a background job queue, not just cranking up timeouts."*

Now `/api/sync` returns `202` with a job id; the page polls
`/api/sync/status/<id>` and shows the stage the server is genuinely in,
replacing the timed guesses the page used to display. Closing the tab no
longer cancels anything.

Two properties tested explicitly:

- **Atomic claiming** — 8 threads racing for 20 jobs, every job claimed exactly
  once. `BEGIN IMMEDIATE` rather than SELECT-then-UPDATE, because two gunicorn
  workers would otherwise both start transcribing the same lecture.
- **Failure isolation** — a job that crashes mid-transcribe is recorded as
  `error`, the worker survives, and jobs queued afterwards still complete.
  Without the broad `except`, the first crash would kill the thread and
  silently strand every lecture behind it.

Plus stale-job recovery: a process killed mid-transcription requeues its job
on next start instead of showing a spinner that never resolves.

### 6. Login

`Backend/auth.py` (new), `set_password.py` (new), `templates/login.html` (new)

Single user, password hash in `.env`, signed session cookie. A single
`before_request` gate rather than a decorator per route — a decorator you
forget to add fails open and says nothing.

`SameSite=Lax` is doing real work: this app authenticates with a cookie, has
state-changing POST endpoints, and has no CSRF tokens. Without it, any page on
the internet could POST to `/api/journal` and the browser would attach your
session cookie.

**Two real bugs found while testing it:**

- `ipaddress.is_private` means "not globally routable" — which includes
  `100.64.0.0/10`, carrier-grade NAT. Real mobile carriers put real internet
  clients there, so **a phone on mobile data counted as "local"** and would
  have walked through the no-password exemption. Replaced with an explicit
  list of actual RFC1918 ranges. 13 IP cases now tested.
- A tidy-looking `/api/device/` prefix in the allowlist also exempted
  `/api/device/files` — which, despite the name, is called by the *browser*
  and carries no bearer token. It was **completely unauthenticated**, on what
  is about to become a public URL.

### 7. Audio retention — and why Postgres was dropped

`Backend/config.py` (`KEEP_AUDIO`), `Backend/jobs.py`, `Backend/db.py`

The plan said "migrate SQLite to Postgres before deploying". On inspection
that was the wrong fix. The rows are tiny — a few hundred. The **audio** is
~200MB/day (16kHz mono is 1.92 MB per recorded minute). Rewriting every
`db.py` function would have been a substantial risk that solved roughly 1% of
the storage problem and left the WAVs just as broken on an ephemeral disk.

Instead: **keep the transcript, delete the audio.** The transcript is a few KB
and is what everything downstream actually uses — extraction reads text, not
audio, so a better prompt can be re-run against old lectures for free.

The transcript is saved *before* extraction runs, so a Groq outage costs one
cheap API retry instead of throwing away twenty minutes of CPU. Audio is
preserved on failure. `KEEP_AUDIO=1` overrides while testing transcription
quality.

This also happens to be the privacy-correct design. "I keep the text of what
was said until I've extracted my homework from it" is a far easier thing to
justify to a teacher than "I have a permanent archive of every lesson this
year."

---

## Current state

| Area | State |
|---|---|
| Device pull endpoint | Working, verified on hardware |
| Firmware polling + NVS | Working, verified on hardware |
| Recording upload + abort guard | Working, verified on hardware |
| Filename collision fixes | Working, verified on hardware |
| Job queue | Working, verified against real Whisper |
| Login | Working, password set |
| Audio retention | Working, verified |
| **Full pipeline at real scale** | **Verified end to end — see below** |
| Deployment | Not started — blocked on choosing a host |
| WiFi setup portal | Not started |
| TLS on device | Not started — needs the final hostname |
| Recording consent | **Not started — needs a conversation, not code** |

---

## The full-scale test (this is the important part)

A real 15-minute lecture, recorded on the device, carried through every stage:

| Stage | Result |
|---|---|
| Recording | 29,546,540 bytes (~15 min at 16kHz mono) |
| Upload | 198 s at 145 KB/s |
| Transcription | **under 1 minute** (~15× realtime, Whisper `base`) |
| Extraction | Deadlines correctly identified |
| Audio cleanup | WAV deleted, transcript retained |

Extrapolated to a full school day — 7 lectures, ~200MB, 105 minutes of audio:
roughly **23 minutes of uploading and 7 minutes of transcription**. Half an
hour of background work in the evening, unattended. The concern that
transcription would be too slow to be usable turned out to be unfounded.

### The bug that nearly sank it

The first attempt at the 15-minute upload ran at **2.5 KB/s** and died at
0.2%, repeatedly. At that rate the file would have taken over three hours.

Diagnosis, in order:

1. Instrumented the firmware to report bytes sent, not just success/failure.
   `failed after 58400/29546540 bytes (0.2%) in 23s` immediately ruled out
   "large files break" and pointed at "the transfer is slow from byte one".
2. Uploaded 29MB from the laptop with curl: **0.156 s, HTTP 200**. Server
   exonerated.
3. Checked the device: `wifi_rssi: -79` — a weak link with heavy
   retransmission.
4. The compounding factor: the ESP32 defaults to **WiFi modem sleep**, parking
   the radio between router beacons. Invisible on short requests, ruinous on a
   sustained transfer, and multiplicative with a weak signal.

Fix: disable modem sleep for the duration of an upload only, and restore it
afterwards on every exit path — the radio staying awake is a real battery cost
and the device spends almost all its life polling a few hundred bytes.

**2.5 KB/s → 145 KB/s. A 58× improvement from one setting.**

Heap held steady at 202–210KB across the entire 29MB transfer, confirming the
streaming path leaks nothing.

---

## What is still unproven

1. **Battery life while polling.** A 5s poll keeps the radio waking
   constantly. Worth measuring with the new battery before deciding whether to
   back the interval off or move to MQTT.
2. **Behaviour on a network that isn't yours.** Everything so far has been on
   home WiFi. Captive portals and client isolation are handled in code but
   have never been met in the wild.
3. **Transcription accuracy on a real classroom recording**, as opposed to
   whether it runs. Worth checking the source quote on each extracted task
   against what was actually said.

---

## Running it

```bash
cd Backend
./run.sh          # gunicorn -- use this normally
./run.sh dev      # Flask dev server, auto-reloads; too slow for uploads
```

`run.sh` activates the venv, installs gunicorn if missing, and sets the flags
that matter: `--threads 4` so polls aren't queued behind a multi-minute
upload, and `--timeout 600` so a slow upload isn't mistaken for a hung worker.

---

## Next steps, in order

1. **Pick a host.** This is the real blocker and it's a decision, not a task.
   You want a small persistent volume so SQLite survives redeploys. Render's
   free tier has no persistent disk; Fly.io's free allowance includes volumes.
   TLS on the device needs the right root CA, so the host has to be chosen
   before that firmware gets written.
5. **Have the consent conversation.** You now have a device that genuinely
   records classrooms. Ask a teacher, check school policy, and design for the
   answer — a visible recording indicator, and the transcribe-then-delete
   behaviour that already exists. Documenting *why* is exactly the kind of
   thing that lifts an IB Personal Project from "I built a gadget" to "I
   engineered a product."

---

## Things deliberately not done, and why

- **Postgres migration** — wrong fix for the actual constraint. See §7.
- **More firmware** — uncompiled changes were already outstanding. Adding TLS
  and the WiFi portal on top would make a compile failure hard to attribute.
- **Rate limiting on login** — for a single user on a URL nobody knows, a slow
  brute force isn't the realistic threat, and a lockout would more likely lock
  out the only legitimate user. Worth revisiting if this is ever shared.
- **Real transcription progress %** — Whisper's `transcribe()` is one blocking
  call with no progress callback. Getting a percentage means chunking the
  audio, which is a genuine improvement but a bigger change.
