# StudyBot — first end-to-end test against the live backend

**Backend:** https://studybot-ylkn.onrender.com
**Date:** 6 August 2026

This is the first time the robot talks to a server that isn't on your desk.
Work through it in order. Each step says what you should see and what it
means if you see something else — the point is that a failure tells you
*which* thing broke, instead of just "it doesn't work".

Keep the Serial Monitor open at **115200 baud** for all of it.

---

## Step 1 — Compile

Arduino IDE → open `studybot_code.ino` → **Verify** (tick icon), not Upload yet.

Board settings, unchanged from before:

```
Board            ESP32S3 Dev Module
USB CDC On Boot  Enabled
Flash Size       16MB
PSRAM            enabled (OPI)
```

**Expected:** compiles, with the sketch a bit larger than last time (the CA
bundle adds roughly 64KB).

**If `secrets.h: No such file or directory`** — the file didn't come across.
Run `cp secrets.h.example secrets.h` in `studybot_code/` and fill it in. This
error is deliberate; it's what stops the firmware silently building with
someone else's credentials.

**If `setCACertBundle` errors** — your ESP32 core version has the other
signature. Find `#define TLS_VERIFY_CERTIFICATE 1` in the TLS section and set
it to `0`. That falls back to encrypted-but-unverified, which will work.
Report the exact error afterwards so it can be fixed properly rather than
left on the fallback.

---

## Step 2 — Flash and watch it boot

Upload. Then in Serial Monitor:

**Expected:**

```
WiFi connected
IP address: 192.168.68.xxx
```

**If it never connects** — `secrets.h` has the wrong SSID/password, *or* the
device is using credentials saved in NVS from the setup portal, which take
priority over the compiled-in ones.

---

## Step 3 — Does the robot reach the live backend?

Watch the serial log for about 90 seconds without touching anything.

**Expected:** near silence. A successful poll returns `304 Not Modified` and
prints nothing — that's the design, since the common case is "nothing
changed" and logging it every 5 seconds would drown everything else.

**Expected on the first minute only:** a burst of failures, then quiet. Render's
free instance spins down after 15 minutes idle and takes up to a minute to
wake. The robot's own request is what wakes it, and that request is the one
that goes unanswered. **A handful of failed polls followed by silence is
correct behaviour, not a fault.**

**If `sync: HTTP -1 from https://...` never stops** — the TLS handshake is
failing. Most likely the certificate bundle. Try `TLS_VERIFY_CERTIFICATE 0`;
if that fixes it, the problem is the bundle, not the network.

**If `sync: 200 but payload isn't device state`** — something answered that
isn't your backend. On home WiFi this most likely means a wrong URL in
`secrets.h`.

---

## Step 4 — Control: website → robot

On https://studybot-ylkn.onrender.com, log in, and change something that
affects the eyes — tick a task, or start a Focus session.

**Expected:** the robot's eyes change within about 5 seconds.

This is the whole architecture proving itself: your browser talked to
Singapore, the robot polled Singapore, and neither device ever addressed the
other. Nothing here depends on them being on the same network — which is why
it will work from school too.

**If nothing happens** — check the Render **Logs** tab. If you see the
`/api/device/state` requests arriving, the problem is on the device. If you
don't, the device isn't reaching Render at all, so go back to Step 3.

---

## Step 5 — Record

Press the **BOOT** button to start. Say something you'll recognise later —
a fake homework instruction with a date is ideal, since it tests extraction
as well as transcription. Let it run **2–3 minutes**, then press BOOT again.

Keep it short for this first test. Prove the path works before spending
15 minutes of audio on it.

**Expected:**

```
Recording started: /lecture_N.wav
Recording stopped: N bytes
```

---

## Step 6 — Upload, and the two numbers that matter

The upload starts on its own within a few seconds.

**Expected:**

```
upload: sending lecture_N.wav (NNNNNN bytes, rssi -XX)...
  upload progress: NNNN / NNNNNN bytes (heap NNNNNN)
upload: lecture_N.wav sent NNNNNN bytes in NNs (NN KB/s)
upload: lecture_N.wav done, moved to /sent
```

**Write down two things. Both are new and neither has ever been measured:**

**Heap.** It held 202–210KB across a 29MB plaintext transfer. TLS holds a
context of 40KB+ for the whole upload. If free heap trends toward zero rather
than sitting flat, that's the cause and the upload will eventually fail.

**KB/s.** Your LAN baseline was 145 KB/s. This is now encrypted and crossing
to Singapore. Anything above ~50 KB/s is fine for real use — a 15-minute
lecture in under 10 minutes, unattended, in the evening. Below ~20 KB/s needs
a rethink.

**If it fails partway** — the line prints bytes sent and a percentage. Note
both. "Fails at the same byte every time" and "fails at a random point" have
completely different causes.

---

## Step 7 — Transcription on the server

Open **Lecture Sync** on the site.

**Expected:** the job appears, moves through its stages, and finishes with a
transcript. Groq is fast — a 3-minute recording should be well under a
minute.

**If the job sits in `queued` and never starts** — `WORKER_ENABLED` isn't set
to `1` on Render. Environment tab. This is the one setting whose absence looks
exactly like "transcription is broken".

**If the job goes to `error`** — Render **Logs** tab will have the traceback.

---

## Step 8 — Did it understand you?

Read the transcript, and check any extracted task against what you actually
said.

This is the step that's easy to skip and is the one that decides whether the
project is useful. "The pipeline ran" and "the deadline is correct" are
different claims, and only the second one matters to a user.

---

## Step 9 — Confirm nothing was kept that shouldn't be

The `.wav` should be deleted after transcription, with the transcript
retained. Check Lecture Sync shows the transcript and no audio.

That behaviour is your answer to the consent question, so it's worth
confirming it actually happens rather than assuming.

---

## Report back with

1. Compiled clean, or the exact error
2. Whether the eyes responded from the website (Step 4)
3. The upload line: **KB/s and heap**
4. Whether the transcript was accurate (Step 8)

Those four say whether this is a working product or a demo.
