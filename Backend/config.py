"""
StudyBot Backend -- shared configuration
-------------------------------------------
Centralizes every setting that used to be typed into `export` commands,
so there's exactly one place to change something (device host/key, Groq
key, Flask port) and everything downstream picks it up.

Reads a `.env` file in this folder if one exists (simple KEY=VALUE per
line -- no extra dependency needed for something this small), then falls
back to real environment variables, then to the defaults below.

.env is where your real GROQ_API_KEY should live from now on. Copy
.env.example to .env and fill it in -- and then never type or paste that
key anywhere else again (not in a terminal command you might copy from
somewhere, not in a chat message). This file is intentionally NOT the
".gitignore it before going public" step you're deferring -- that's still
coming later, this is just what stops you from having to retype a secret
by hand every single time you run something.
"""
import os
from pathlib import Path


def _load_dotenv(path: Path) -> None:
    if not path.exists():
        return
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, _, value = line.partition("=")
        key = key.strip()
        value = value.strip().strip('"').strip("'")
        # setdefault, not direct assignment -- lets `export FOO=bar` in the
        # shell before running still take priority over .env if you ever
        # want to override something just for one run.
        os.environ.setdefault(key, value)


_load_dotenv(Path(__file__).parent / ".env")

GROQ_API_KEY = os.environ.get("GROQ_API_KEY", "")

# Must match MDNS_HOSTNAME / API_KEY in the .ino firmware. These are still
# the original Phase 2/3 placeholder values by design -- see the note in
# Studybot code.ino about deferring device secrets until the whole product
# is finalized. Change both here (or in .env) and in the firmware together
# when that day comes.
STUDYBOT_HOST = os.environ.get("STUDYBOT_HOST", "studybot.local")
STUDYBOT_API_KEY = os.environ.get("STUDYBOT_API_KEY", "studybot-secret-2026")

# DEVICE_SECRET authenticates the robot TO this backend, which is the exact
# opposite direction from STUDYBOT_API_KEY above (that one authenticates this
# backend to the robot). They are deliberately two different secrets rather
# than one shared value, because they protect against different things and
# will eventually live in different places: STUDYBOT_API_KEY only ever
# matters on your LAN, while DEVICE_SECRET is what stops a stranger on the
# internet from polling your public server and reading your workload.
#
# Reusing one value for both would also mean the firmware's built-in test
# page -- which currently prints API_KEY straight into its HTML, see the
# note near checkApiKey() in the .ino -- would be handing out the credential
# to your cloud account to anyone who loads the device's web page.
#
# Empty by default ON PURPOSE. An unset secret disables the pull endpoint
# entirely (see app.py) rather than leaving it open, because the failure
# mode of "forgot to set it" must be 'the robot doesn't sync' and never
# 'anyone can read my data'. Generate one with:
#     python3 -c "import secrets; print(secrets.token_urlsafe(32))"
# and put it in Backend/.env as DEVICE_SECRET=...
DEVICE_SECRET = os.environ.get("DEVICE_SECRET", "")

# ---------------------------------------------------------------------
# Login
# ---------------------------------------------------------------------

# Signs the session cookie. If this changes, every existing login is
# invalidated -- which is why it must NOT be randomly generated at startup:
# doing that would silently log you out on every server restart, and on a
# multi-worker deployment each worker would sign cookies the others reject,
# so logins would appear to fail at random.
#
# Generate once with:
#     python3 -c "import secrets; print(secrets.token_urlsafe(32))"
SECRET_KEY = os.environ.get("SECRET_KEY", "")

# A werkzeug password HASH -- never the password itself. Set it with:
#     python3 set_password.py
#
# Stored as a hash so that anyone who reads .env (a backup, a screenshot, a
# repo you forgot to gitignore) still cannot log in, and so that a password
# reused elsewhere isn't exposed by this project.
AUTH_PASSWORD_HASH = os.environ.get("AUTH_PASSWORD_HASH", "")

# Set to "1" behind HTTPS so the session cookie is never sent over plain
# HTTP. Left off for local development, where there is no certificate and
# switching it on would stop login working at all with no visible reason.
COOKIE_SECURE = os.environ.get("COOKIE_SECURE") == "1"

# ---------------------------------------------------------------------
# Audio retention
# ---------------------------------------------------------------------

# Delete the WAV once it has been transcribed AND the transcript is saved.
#
# Two independent reasons point the same way:
#
#   Storage. 16kHz mono is 1.92 MB per recorded minute -- a normal school day
#   is around 200MB. Keeping everything means roughly a gigabyte a week, which
#   outgrows any small hosted volume within a month. The transcript of the
#   same lecture is a few kilobytes.
#
#   Privacy. These recordings contain a teacher's voice and classmates'
#   voices, captured in a classroom. "I keep the text of what was said until I
#   have extracted my homework from it" is a far easier thing to justify to a
#   teacher than "I have a permanent archive of every lesson this year". The
#   less audio that exists, the smaller the consequence of anything going
#   wrong with it.
#
# Nothing is lost that the app actually uses: extraction reads the transcript,
# not the audio, so a better prompt can be re-run against old lectures for
# free. Set KEEP_AUDIO=1 to keep the WAVs anyway -- useful while testing
# transcription quality, where you do want to listen back and compare.
KEEP_AUDIO = os.environ.get("KEEP_AUDIO") == "1"

# ---------------------------------------------------------------------
# Background worker
# ---------------------------------------------------------------------
# Whether THIS process should run the transcription worker.
#
# Since the database moved to Turso it is reachable from anywhere, which means
# a laptop running ./run.sh and the deployed instance on Render share one job
# queue. Claiming is atomic so they never duplicate work -- but the uploaded
# .wav only exists on whichever machine received it. A laptop that wins the
# claim for a file sitting on Render's disk fails to find it and marks the job
# `error`, so a lecture that uploaded perfectly appears broken for no visible
# reason.
#
# Default off, deliberately: the safe configuration is the one you get by
# doing nothing, and the failure mode of forgetting to set it is "jobs queue
# up and wait", which is obvious and harmless, rather than "lectures silently
# fail", which is neither. Render sets WORKER_ENABLED=1 in render.yaml.
WORKER_ENABLED = os.environ.get("WORKER_ENABLED") == "1"

# ---------------------------------------------------------------------
# Direct-to-robot requests
# ---------------------------------------------------------------------
# Whether this instance should try to contact the device directly on the LAN
# (robot.py's push endpoints and /status).
#
# This only makes sense when the backend and the robot are on the same
# network. Hosted, the device is behind a home router with a private address,
# so every such call is a guaranteed timeout -- slow page loads in exchange
# for information the poll timestamp already gives us.
#
# Default ON so local development is unchanged; render.yaml turns it off.
ROBOT_DIRECT_STATUS = os.environ.get("ROBOT_DIRECT_STATUS", "1") == "1"

# ---------------------------------------------------------------------
# Transcription backend
# ---------------------------------------------------------------------

# "local" runs Whisper on this machine. "groq" sends the audio to Groq's
# hosted Whisper.
#
# This is a switch rather than a decision baked into the code because the two
# options trade off along an axis that isn't purely technical:
#
#   local  -- the audio never leaves this machine. Slower (measured at ~15x
#             realtime on Apple Silicon, far worse on a small cloud CPU) and
#             needs torch, ffmpeg and ~1GB of RAM available. This is the
#             defensible position if anyone asks where the recording of their
#             lesson went: nowhere.
#
#   groq   -- roughly 228x realtime, needs no local CPU or RAM, and makes it
#             possible to host the backend on a very small instance. But the
#             recording -- a classroom, a teacher's voice, classmates' voices
#             -- is uploaded to a third party. That is a genuinely harder
#             thing to justify, and it belongs in the consent conversation
#             rather than being decided quietly in a config file.
#
# Defaults to local: the more private option should be what happens when
# nobody has made an explicit choice.
TRANSCRIBER = os.environ.get("TRANSCRIBER", "local").lower()

GROQ_WHISPER_MODEL = os.environ.get("GROQ_WHISPER_MODEL", "whisper-large-v3-turbo")

# Above this, audio is re-encoded to FLAC before being sent to Groq.
# 16kHz mono WAV is 1.92 MB per minute, so a 15-minute lecture is ~29MB --
# over the API's limit. FLAC is lossless, so this costs nothing in accuracy
# while roughly halving the size.
GROQ_MAX_UPLOAD_BYTES = int(os.environ.get("GROQ_MAX_UPLOAD_BYTES", 24 * 1024 * 1024))

# ---------------------------------------------------------------------
# Database
# ---------------------------------------------------------------------

# Turso (hosted libSQL). Set BOTH to use it; leave either unset and the app
# falls back to the local SQLite file, which stays the default on purpose --
# nothing switches to a remote database until you deliberately point it there
# and the verification script passes.
#
# Turso rather than Postgres because libSQL speaks SQLite's dialect. The 82
# `?` placeholders, AUTOINCREMENT, ON CONFLICT and lastrowid semantics in
# db.py all keep working, which turns "rewrite every query" into "change how
# the connection is made". Fewer changes means fewer places for a subtle bug
# to quietly corrupt task data.
#
# Variable names match what Turso's own dashboard hands you, so the values can
# be pasted straight across without renaming anything.
TURSO_DATABASE_URL = os.environ.get("TURSO_DATABASE_URL", "")
TURSO_AUTH_TOKEN = os.environ.get("TURSO_AUTH_TOKEN", "")


def using_turso() -> bool:
    return bool(TURSO_DATABASE_URL and TURSO_AUTH_TOKEN)


# Render (and most hosts that aren't your own laptop) assign a port at
# runtime via $PORT rather than letting you pick one -- FLASK_PORT still
# wins if it's set (so nothing changes for local development), PORT is
# only a fallback for when you're running somewhere that sets it instead.
FLASK_PORT = int(os.environ.get("FLASK_PORT") or os.environ.get("PORT") or 5000)

# Set to "1" only on a public deployment. Turns on the demo banner in the
# UI so nobody mistakes seeded sample data for real usage evidence -- see
# seed_demo_data.py. Left unset, this is always False, which is the
# correct default for your own laptop.
DEMO_MODE = os.environ.get("DEMO_MODE") == "1"
