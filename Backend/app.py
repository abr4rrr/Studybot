#!/usr/bin/env python3
"""
StudyBot Backend -- Flask web app (Phase 5)
------------------------------------------------
Ties together db.py (storage), extract_tasks.py (Groq extraction),
transcribe.py (Whisper, imported from ../Whisper), and robot.py (ESP32
HTTP control) behind a small REST API + one HTML page. This is what
finally makes "open the task list from any device on the same WiFi"
real, and closes the loop from the original plan: tick a task done here
-> the robot's eyes actually update.

RUN:
    cd Backend
    pip install -r requirements.txt
    cp .env.example .env        # then edit .env with your real GROQ_API_KEY
    python app.py

Then open http://localhost:5000 on this laptop, or
http://<this-laptop's-LAN-IP>:5000 from your phone (same WiFi).

API:
    GET  /api/tasks?all=1          list tasks (all=1 includes done ones)
    POST /api/tasks                 manual add: {"subject","title","due_date"?,"submission_format"?}
    POST /api/tasks/<id>/done       {"done": true|false} -- also re-syncs robot eyes
    POST /api/sync                  queue a recording with filename, lecture_date and consent
    GET  /api/sync/status/<id>      poll the background job
    GET  /api/robot/status          read device connection and display status
"""
import hmac
import os
import sys
from datetime import timedelta
from pathlib import Path

from flask import (Flask, abort, jsonify, redirect, render_template, request,
                   session, url_for)
from werkzeug.utils import secure_filename

import auth
import config
import db
import jobs
import robot
from extract_tasks import extract_from_transcript

# transcribe.py lives in ../Whisper rather than being duplicated here, so
# Phase 3 (CLI) and Phase 5 (this web app) share the exact same
# transcription + device-fetch code instead of two copies drifting apart.
#
# OPTIONAL, because a deployment doesn't necessarily have it. On the hosted
# backend only Backend/ is deployed, TRANSCRIBER=groq means Whisper is never
# run locally, and the device-fetch helpers are useless anyway -- a server on
# the internet cannot reach a robot on a home network. Importing it
# unconditionally would mean the whole app refusing to boot over a module it
# has no use for.
#
# Everything that needs it checks for None and says so plainly, rather than
# failing with an AttributeError somewhere confusing.
sys.path.insert(0, str(Path(__file__).parent.parent / "Whisper"))
try:
    import transcribe as whisper_transcribe  # noqa: E402
except ImportError:
    whisper_transcribe = None
    print("StudyBot: ../Whisper not available -- device fetch and local "
          "transcription are disabled (fine when TRANSCRIBER=groq)", flush=True)

# Say which database this process is talking to, at import time so it appears
# under gunicorn as well as `python app.py`.
#
# Worth a line of output because the two are indistinguishable from the
# outside: the app behaves identically either way, so "am I writing to my
# laptop or to Turso?" is otherwise only answerable by experiment. Getting
# that wrong means adding tasks to a database nobody is reading.
if config.using_turso():
    print(f"StudyBot: database = Turso ({config.TURSO_DATABASE_URL})", flush=True)
else:
    print(f"StudyBot: database = local SQLite ({db.DB_PATH})", flush=True)
print(f"StudyBot: transcription = {config.TRANSCRIBER}", flush=True)

app = Flask(__name__)

# ---------------------------------------------------------------------
# Session / cookie hardening
# ---------------------------------------------------------------------
app.secret_key = config.SECRET_KEY or "dev-only-insecure-key-change-me"

# SameSite=Lax is doing real work here, not box-ticking. This app authenticates
# with a cookie and has plenty of state-changing POST endpoints (delete a task,
# add a journal entry), and it has no CSRF tokens. Without SameSite, any page
# on the internet could POST to those endpoints and the browser would helpfully
# attach your session cookie. Lax stops cookies riding along on cross-site
# POSTs, which closes that off for the cost of one line.
app.config.update(
    SESSION_COOKIE_HTTPONLY=True,    # JS can't read it, so an XSS can't steal it
    SESSION_COOKIE_SAMESITE="Lax",
    SESSION_COOKIE_SECURE=config.COOKIE_SECURE,
    PERMANENT_SESSION_LIFETIME=timedelta(days=30),
)

# Caps the size of any request body. The firmware records 16kHz 16-bit mono,
# which is exactly 1.92 MB per minute -- so a 20-minute lecture is ~38MB and a
# 60-minute one would be ~115MB. 128MB therefore covers an hour with a little
# room, while still stopping a bug (or anything that got hold of the device
# secret) from filling the disk with a single request. Werkzeug returns 413
# past this rather than reading it.
#
# If this ever needs to go much higher, the honest answer is not a bigger
# number here -- it is compressing the audio on the device. IMA ADPCM is
# cheap enough for an ESP32 to encode in real time and would cut every figure
# above by 4x, at some cost in transcription accuracy worth measuring first.
app.config["MAX_CONTENT_LENGTH"] = 128 * 1024 * 1024


@app.before_request
def require_login():
    """Gate every request in one place.

    A single hook rather than a @login_required decorator on each route, for
    one reason: a decorator you forget to add fails open and says nothing.
    There are already ~25 routes here and more will be added in a hurry at
    some point; with this, a new route is protected the moment it exists, and
    exposing one has to be a deliberate edit to PUBLIC_PREFIXES.

    Order matters below. Public paths are checked first (the login page must
    be reachable while logged out, or there is no way in), then the
    no-password-set case, then the actual session check.
    """
    if auth.is_public_path(request.path):
        return None

    if not auth.password_is_set():
        # No password configured yet. Rather than choosing between "wide open"
        # and "locked out", allow the local network only. Your laptop and your
        # phone at home keep working exactly as before; a public deployment
        # that forgot to set a password serves nothing.
        if auth.request_is_local():
            return None
        return jsonify({
            "error": "This StudyBot has no password set, so it only answers "
                     "requests from its own network. Run set_password.py on "
                     "the machine hosting it."
        }), 403

    if auth.is_logged_in():
        return None

    # JSON for API callers, a redirect for humans. Returning a login PAGE to
    # fetch() would show up in the UI as a confusing parse error rather than
    # "you are logged out".
    if request.path.startswith("/api/"):
        return jsonify({"error": "not logged in"}), 401
    return redirect(url_for("page_login", next=request.path))


@app.route("/login", methods=["GET", "POST"])
def page_login():
    if auth.is_logged_in():
        return redirect(url_for("page_home"))

    error = None
    if request.method == "POST":
        if not auth.password_is_set():
            error = "No password has been set on this server yet."
        elif auth.check_password(request.form.get("password", "")):
            auth.log_in()
            # Only ever redirect to a path on this site. Taking the raw
            # ?next= value would let a crafted link bounce you to another
            # domain immediately after login -- a convincing way to phish the
            # very password just typed.
            nxt = request.args.get("next", "")
            if not nxt.startswith("/") or nxt.startswith("//"):
                nxt = url_for("page_home")
            return redirect(nxt)
        else:
            error = "Incorrect password."

    return render_template("login.html", error=error,
                           no_password=not auth.password_is_set())


@app.route("/logout")
def page_logout():
    auth.log_out()
    return redirect(url_for("page_login"))


@app.route("/healthz")
def healthz():
    """Unauthenticated liveness check, so a host's health monitor doesn't have
    to log in. Returns nothing about the contents of the app on purpose."""
    return jsonify({"ok": True})


@app.context_processor
def inject_demo_mode():
    """Makes {{ demo_mode }} available in every template without passing it
    explicitly from every route. False on your own laptop, always -- only
    true when DEMO_MODE=1 is set on a public deployment (see config.py)."""
    return {"demo_mode": config.DEMO_MODE, "logged_in": auth.is_logged_in()}


# ---------------------------------------------------------------------
# Pages
#
# Each template gets a `page` value purely so base.html can mark the
# right nav link active -- cheaper and less brittle than having the
# client compare window.location on every load.
# ---------------------------------------------------------------------

@app.route("/")
def page_home():
    return render_template("home.html", page="home")


@app.route("/focus")
def page_focus():
    return render_template("focus.html", page="focus")


@app.route("/robot-preview")
def page_robot_preview():
    if not config.DEMO_MODE:
        abort(404)
    return render_template("robot_preview.html", page="preview")


@app.route("/planner")
def page_planner():
    return render_template("planner.html", page="planner")


@app.route("/journal")
def page_journal():
    return render_template("journal.html", page="journal")


@app.route("/progress")
def page_progress():
    return render_template("progress.html", page="progress")


@app.route("/lecture-sync")
def page_lecture_sync():
    return render_template("lecture_sync.html", page="lecture",
                           hosted_whisper=config.TRANSCRIBER == "groq")


@app.route("/notes")
def page_notes():
    return render_template("notes.html", page="notes")


@app.route("/inside")
def page_inside():
    return render_template("inside.html", page="inside")


@app.route("/api/tasks", methods=["GET"])
def api_list_tasks():
    include_done = request.args.get("all") == "1"
    return jsonify(db.list_tasks(include_done=include_done))


@app.route("/api/tasks", methods=["POST"])
def api_add_task():
    body = request.get_json(force=True, silent=True) or {}
    subject = (body.get("subject") or "").strip()
    title = (body.get("title") or "").strip()
    if not subject or not title:
        return jsonify({"error": "subject and title are required"}), 400

    task_id = db.insert_manual_task(
        subject=subject,
        title=title,
        due_date=(body.get("due_date") or None),
        submission_format=(body.get("submission_format") or None),
    )
    return jsonify({"id": task_id}), 201


@app.route("/api/tasks/<int:task_id>/done", methods=["POST"])
def api_mark_done(task_id):
    if db.get_task(task_id) is None:
        return jsonify({"error": "task not found"}), 404

    body = request.get_json(force=True, silent=True) or {}
    done = bool(body.get("done", True))
    db.mark_done(task_id, done)

    pending = db.pending_count()
    # Push (works on the LAN today) and bump the pulled state (works from
    # anywhere, once the firmware polls). Both run because the migration is
    # incremental -- see the PULL MODEL note in robot.py.
    robot_result = robot.sync_eyes_to_pending_count(pending)
    db.bump_device_rev()
    return jsonify({"id": task_id, "done": done, "pending_count": pending, "robot": robot_result})


@app.route("/api/tasks/<int:task_id>", methods=["PATCH"])
def api_update_task(task_id):
    if db.get_task(task_id) is None:
        return jsonify({"error": "task not found"}), 404

    body = request.get_json(force=True, silent=True) or {}
    if not db.update_task(task_id, **body):
        return jsonify({"error": "no valid fields to update -- allowed: subject, title, due_date, due_date_raw, submission_format"}), 400
    return jsonify(db.get_task(task_id))


@app.route("/api/tasks/<int:task_id>", methods=["DELETE"])
def api_delete_task(task_id):
    if db.get_task(task_id) is None:
        return jsonify({"error": "task not found"}), 404

    db.delete_task(task_id)
    pending = db.pending_count()
    # Push (works on the LAN today) and bump the pulled state (works from
    # anywhere, once the firmware polls). Both run because the migration is
    # incremental -- see the PULL MODEL note in robot.py.
    robot_result = robot.sync_eyes_to_pending_count(pending)
    db.bump_device_rev()
    return jsonify({"deleted": task_id, "pending_count": pending, "robot": robot_result})


@app.route("/api/workload", methods=["GET"])
def api_workload():
    """Pure computation, no device call -- lets the UI show what eye mode
    the current task count maps to even when the robot's offline."""
    pending = db.pending_count()
    return jsonify({"pending": pending, "mode": robot.pending_count_to_mode(pending)})


@app.route("/api/sync", methods=["POST"])
def api_sync():
    """Queues a recording for transcription and returns immediately.

    This used to run the whole fetch -> transcribe -> extract -> store
    pipeline inline. That was fine for one short test recording and stopped
    being fine at 15-20 minute lectures: Whisper needs minutes of CPU per
    lecture, the browser abandons the request long before it finishes, and a
    user who presses the button again starts the same work a second time in
    parallel on a machine already at full load.

    Now it records the request and hands back a job id. Poll
    /api/sync/status/<id> for progress. Closing the tab no longer cancels the
    work, and the result is still there when you come back.

    Returns 202 Accepted, not 200: the work has been accepted but explicitly
    has not been carried out yet, which is exactly what 202 is for.
    """
    body = request.get_json(silent=True)
    if not isinstance(body, dict):
        return jsonify(error="Choose a recording and its lecture date."), 400
    filename = body.get("filename")
    lecture_date = body.get("lecture_date")
    if not jobs.valid_recording_name(filename) or not isinstance(lecture_date, str) or not lecture_date:
        return jsonify(error="Choose a WAV filename and its lecture date."), 400

    if body.get("consent") is not True:
        return jsonify(error="Confirm permission before you sync."), 400

    job_id = db.enqueue_transcription(filename, lecture_date)
    jobs.ensure_worker_running()
    return jsonify({"job_id": job_id, "status": "queued"}), 202


# Human-readable text for each stage, kept server-side so the UI reports what
# is genuinely happening rather than the timed guesses the Lecture Sync page
# used to show ("probably transcribing by now...").
_STAGE_TEXT = {
    "fetching": "Locating the recording",
    "transcribing": "Transcribing with Whisper",
    "extracting": "Reading the transcript for assignments",
    "storing": "Saving what it found",
    # Runs after the assignments are already committed, so a job that reaches
    # this stage has already done the part that matters. See _generate_notes.
    "summarising": "Writing up the key points",
}


@app.route("/api/sync/status/<int:job_id>", methods=["GET"])
def api_sync_status(job_id):
    """Progress for one queued transcription. Safe to poll every couple of
    seconds -- it is a single indexed row read and touches nothing else."""
    job = db.get_job(job_id)
    if job is None:
        return jsonify({"error": "no such job"}), 404

    job["stage_text"] = _STAGE_TEXT.get(job.get("stage") or "", None)
    if job["status"] == "queued":
        job["stage_text"] = "Waiting to process your recording"
    elif job["status"] == "done":
        notes = db.get_lecture_notes(job_id)
        if notes and notes.get("error"):
            job["notes_message"] = "Lesson notes could not be generated for this recording."
        elif notes and notes.get("insufficient_content"):
            job["notes_message"] = "No teaching points were found in this recording."
    return jsonify(job)


@app.route("/api/sync/jobs", methods=["GET"])
def api_sync_jobs():
    """Recent transcription history -- what ran, what failed, and why."""
    return jsonify(db.list_jobs())


@app.route("/api/robot/status", methods=["GET"])
def api_robot_status():
    """Is the robot there?

    Answered from how recently the device polled us, NOT by calling out to it.
    The outbound version (robot.get_status()) only ever worked when this app
    ran on a laptop on the same LAN as the device. Hosted, the robot sits
    behind a home router with a private address that nothing on the internet
    can reach, so that check reported "offline" permanently -- while sync was
    working fine. An indicator that is always wrong is worse than none.

    robot.get_status() is kept for the local-development case, where it can
    still report the richer detail (RSSI, IP, heap) that the device only
    exposes on its own web server. When it answers, its fields are merged in;
    when it doesn't, presence still comes from the poll timestamp.
    """
    seen = db.device_seen()
    payload = {
        "ok": seen["online"],
        "source": "device-poll",
        "last_seen": seen["last_seen"],
        "seconds_ago": (round(seen["seconds_ago"], 1)
                        if seen["seconds_ago"] is not None else None),
    }

    # Only worth attempting on the LAN. On a hosted instance this is a
    # guaranteed timeout on every dashboard load, which would make the page
    # feel broken for information we already have.
    if config.ROBOT_DIRECT_STATUS:
        direct = robot.get_status()
        if direct.get("ok"):
            direct.update(payload)   # presence stays authoritative
            direct["source"] = "device-poll+direct"
            return jsonify(direct)

    return jsonify(payload)


@app.route("/api/robot/timer", methods=["GET", "POST"])
def api_robot_timer():
    """Stores or reads the deadline shared by the browser and robot.

    Success acknowledges durable server state. The robot consumes it on
    its next outbound poll, without requiring a direct LAN connection.
    """
    if request.method == "GET":
        state = robot.desired_state()
        return jsonify(ok=True, timer=state["timer"],
                       server_time=state["server_time"], device=db.device_seen())
    body = request.get_json(force=True, silent=True) or {}
    try:
        remaining = int(body.get("remaining"))
        total = int(body.get("total"))
    except (TypeError, ValueError):
        return jsonify({"error": "remaining and total (seconds) are required numbers"}), 400

    if remaining < 0 or total <= 0 or remaining > total or total > 180 * 60:
        return jsonify({"error": "use 0 <= remaining <= total, up to 180 minutes"}), 400

    label = str(body.get("label") or "FOCUS").strip()[:10] or "FOCUS"
    session_id = body.get("session_id")
    if session_id is not None and (not isinstance(session_id, str) or not 1 <= len(session_id) <= 64):
        return jsonify(error="invalid session_id"), 400
    is_start = body.get("action", "start") == "start"
    if not is_start and not session_id:
        return jsonify(error="session_id is required for a correction"), 400
    db.set_device_timer(remaining, total, label, session_id=session_id, is_start=is_start)
    # Saving the cloud state is success even when direct LAN access is
    # unavailable. The robot reads this state through its authenticated poll.
    state = robot.desired_state()
    return jsonify(ok=True, timer=state["timer"], server_time=state["server_time"])


@app.route("/api/robot/timer/stop", methods=["POST"])
def api_robot_timer_stop():
    """Ends the on-robot countdown and restores the eyes at whatever mode
    the current workload implies."""
    body = request.get_json(silent=True) or {}
    session_id = body.get("session_id")
    if session_id is not None and (not isinstance(session_id, str) or not 1 <= len(session_id) <= 64):
        return jsonify(error="invalid session_id"), 400
    db.stop_device_timer(session_id=session_id)
    state = robot.desired_state()
    return jsonify(ok=True, timer=state["timer"], server_time=state["server_time"])


# ---------------------------------------------------------------------
# Device pull endpoint -- the robot asks us, we never dial the robot
# ---------------------------------------------------------------------

def _device_authorised() -> bool:
    """Checks the device's bearer token.

    hmac.compare_digest rather than `==` because a plain string comparison
    returns as soon as it finds a differing byte, so how long it takes leaks
    how much of the secret the caller guessed correctly. That's a real attack
    against a public endpoint, and the fix costs one import.

    An unset DEVICE_SECRET returns False for everyone -- see config.py for
    why the safe default is 'closed' rather than 'open'."""
    if not config.DEVICE_SECRET:
        return False
    header = request.headers.get("Authorization", "")
    presented = header[7:] if header.startswith("Bearer ") else ""
    return hmac.compare_digest(presented, config.DEVICE_SECRET)


@app.route("/api/device/timer/stop", methods=["POST"])
def api_device_timer_stop():
    if not _device_authorised():
        return jsonify(error="unauthorised"), 401
    body = request.get_json(silent=True) or {}
    session_id = body.get("session_id")
    if not isinstance(session_id, str) or not 1 <= len(session_id) <= 64:
        return jsonify(error="session_id is required"), 400
    db.stop_device_timer(session_id=session_id)
    return jsonify(ok=True)


@app.route("/api/device/timer/pause", methods=["POST"], defaults={"from_device": True})
@app.route("/api/robot/timer/pause", methods=["POST"])
def api_timer_pause(from_device=False):
    if from_device and not _device_authorised():
        return jsonify(error="unauthorised"), 401
    body = request.get_json(silent=True)
    if not isinstance(body, dict):
        return jsonify(error="session_id and paused are required"), 400
    session_id = body.get("session_id")
    paused = body.get("paused")
    if not isinstance(session_id, str) or not 1 <= len(session_id) <= 64 or type(paused) is not bool:
        return jsonify(error="session_id and paused are required"), 400
    db.set_device_timer_pause(session_id, paused)
    return jsonify(ok=True)


@app.route("/api/device/planner", methods=["GET"])
def api_device_planner():
    if not _device_authorised():
        return jsonify(error="unauthorised"), 401
    items = [
        {"id": t["id"], "kind": "reminder", "subject": t["subject"],
         "title": t["title"], "date": t["due_date"],
         "notes": t.get("submission_format") or ""}
        for t in db.list_tasks(include_done=False)
    ]
    items.extend(
        {"id": e["id"], "kind": "exam", "subject": e["subject"],
         "title": e["title"], "date": e["exam_date"], "notes": e.get("notes") or ""}
        for e in db.list_exams()
    )
    items.sort(key=lambda item: (item["date"] or "9999-12-31", item["kind"], item["id"]))
    return jsonify(items=items)


@app.route("/api/device/state", methods=["GET"])
def api_device_state():
    """What the robot should be displaying right now.

    This is the whole pull model in one endpoint. The device polls it on its
    own schedule; we never initiate contact. That's what lets the robot work
    from school WiFi, a phone hotspot, or anywhere else it has no routable
    address -- outbound HTTPS is allowed essentially everywhere, inbound
    connections to a device behind NAT are possible essentially nowhere.

    Supports conditional polling: pass ?since=<rev> and get 304 Not Modified
    when nothing has changed. The common case by far is 'nothing changed',
    and a 304 with no body is dramatically cheaper than a full JSON response
    for a battery-powered device polling all day -- less radio time awake,
    less TLS payload, no redraw.
    """
    if not _device_authorised():
        # 401 with no detail. Telling an unauthenticated caller whether the
        # secret is merely wrong or not configured at all is free
        # reconnaissance.
        return jsonify({"error": "unauthorised"}), 401

    # The poll itself is the presence signal -- see db.touch_device_seen().
    # Recorded before the 304 short-circuit below, because a 304 is the most
    # common outcome by far; only counting polls that changed something would
    # mean the robot appeared offline precisely when it was working normally.
    db.touch_device_seen()

    state = robot.desired_state()

    since = request.args.get("since", type=int)
    if since is not None and since == state["rev"]:
        return "", 304

    return jsonify(state)


@app.route("/api/lectures/<path:filename>", methods=["DELETE"])
def api_delete_lecture(filename):
    """Removes a recording from this server.

    Needed because recordings accumulate faster than anything else here --
    failed transcriptions, test clips, and duplicates saved by the
    never-overwrite rule all leave WAVs behind, at roughly 2MB per recorded
    minute. Without this the only way to clear them is a terminal, which is
    not a reasonable thing to require for routine tidying.

    The transcript, if one exists, is deliberately NOT deleted. It lives in
    the jobs table, it is a few kilobytes, and it is the part actually worth
    keeping -- extraction can be re-run from it long after the audio is gone.
    """
    safe = secure_filename(filename)
    if not safe or not safe.lower().endswith(".wav"):
        return jsonify({"error": "invalid filename"}), 400

    p = Path(__file__).parent / "downloaded_lectures" / safe
    # resolve() then compare parents: belt and braces alongside
    # secure_filename, since this one deletes rather than writes and the cost
    # of being wrong is somebody's lecture.
    base = (Path(__file__).parent / "downloaded_lectures").resolve()
    try:
        if p.resolve().parent != base:
            return jsonify({"error": "invalid path"}), 400
    except OSError:
        return jsonify({"error": "invalid path"}), 400

    if not p.is_file():
        return jsonify({"error": "not found"}), 404

    size = p.stat().st_size
    p.unlink()
    return jsonify({"ok": True, "deleted": safe, "bytes": size})


@app.route("/api/device/upload", methods=["POST"])
def api_device_upload():
    """Receives a recording pushed UP from the robot.

    This is the mirror image of /api/sync's fetch_from_device(): that one has
    the server reach into the device and pull a file off it, which only works
    while both are on the same network. The robot spends its school day on a
    network where that is impossible, so the recording has to travel in the
    other direction, on the device's initiative, whenever it next has a
    usable connection.

    RAW BODY, NOT MULTIPART. The entire request body is the WAV file, with
    the name in a header. multipart/form-data would mean the firmware has to
    generate boundary markers and MIME parts by hand around a file it is
    streaming off an SD card -- a lot of fiddly string work on a device with
    290KB of heap, to satisfy a format whose only advantage here (several
    fields in one request) we do not need.

    DOES NOT TRANSCRIBE. Whisper on a lecture-length file takes minutes, and
    running it here would hold the HTTP connection open that whole time while
    an ESP32 with a 4-second timeout gave up and retried -- uploading the
    same file over and over, each attempt spawning another transcription.
    Storing and transcribing are deliberately separate steps.
    """
    if not _device_authorised():
        return jsonify({"error": "unauthorised"}), 401

    raw_name = request.headers.get("X-Filename", "").strip()
    if not raw_name:
        return jsonify({"error": "X-Filename header is required"}), 400

    # secure_filename strips directory components and anything else that
    # could escape the target folder. Without it, a filename of
    # "../../../../etc/crontab" would be written exactly where it says --
    # and this endpoint is reachable by anything holding the device secret,
    # which will eventually be a public URL.
    filename = secure_filename(raw_name)
    if not filename or not filename.lower().endswith(".wav"):
        return jsonify({"error": "filename must be a .wav"}), 400

    dest_dir = Path(__file__).parent / "downloaded_lectures"
    dest_dir.mkdir(exist_ok=True)
    dest = dest_dir / filename

    # Write to a temp file first, then rename. A dropped connection halfway
    # through would otherwise leave a truncated .wav sitting in the folder
    # looking exactly like a complete one, and the failure would surface much
    # later as a mysteriously short transcript. rename() within one
    # filesystem is atomic, so the real filename only ever appears once the
    # bytes are all there.
    tmp = dest.with_suffix(".wav.part")
    written = 0
    try:
        with open(tmp, "wb") as f:
            while True:
                chunk = request.stream.read(64 * 1024)
                if not chunk:
                    break
                f.write(chunk)
                written += len(chunk)
    except Exception as e:
        # Deliberately broad. Two quite different failures land here and both
        # need the same cleanup:
        #   - OSError: the disk is full or unwritable.
        #   - werkzeug ClientDisconnected: the body stopped short of the
        #     declared Content-Length. That is NOT an exotic case -- it is
        #     exactly what happens every time the firmware abandons an upload
        #     because the user pressed record, so it is expected traffic.
        # Catching only OSError (as this did at first) let ClientDisconnected
        # escape before the cleanup line, stranding a partial .part file on
        # disk for every aborted upload. At ~38MB per lecture that fills a
        # disk quickly, and nothing would ever have removed them.
        tmp.unlink(missing_ok=True)
        return jsonify({"error": f"upload did not complete: {e}"}), 400

    if written == 0:
        tmp.unlink(missing_ok=True)
        return jsonify({"error": "empty body"}), 400

    # VERIFY THE WHOLE FILE ARRIVED. Without this check a connection that
    # died at 90% would be indistinguishable from a complete upload, and the
    # device -- having received a 200 -- would mark the recording as sent and
    # move on. The last two minutes of a lecture would be gone with nothing
    # anywhere reporting a problem.
    #
    # This is also what makes it safe for the firmware to deliberately abort
    # an upload mid-stream when the user presses record (see the SD card
    # note in the .ino): a short body is rejected, so the device simply
    # retries the whole file later rather than losing part of it.
    expected = request.content_length
    if expected is not None and written != expected:
        tmp.unlink(missing_ok=True)
        return jsonify({
            "error": "incomplete upload",
            "expected_bytes": expected,
            "received_bytes": written,
        }), 400

    if dest.exists():
        if dest.stat().st_size == written:
            # Idempotency: the device retries when it doesn't get a clean 200,
            # and an ACK lost on the way back is indistinguishable to it from
            # an upload that failed. The same file arriving twice is normal
            # traffic, not an error -- report success so it stops retrying.
            tmp.unlink(missing_ok=True)
            return jsonify({"ok": True, "filename": filename, "bytes": written,
                            "duplicate": True})

        # SAME NAME, DIFFERENT CONTENT -- NEVER OVERWRITE.
        #
        # This used to call tmp.replace(dest) unconditionally, which meant a
        # second lecture that happened to share a filename would destroy the
        # first one, silently, with a 200 reported to the device. A firmware
        # bug that recycled recording numbers made that a live risk rather
        # than a theoretical one.
        #
        # The firmware no longer reuses names, but this stays regardless:
        # audio is the one thing here that cannot be regenerated, and the
        # cost of keeping an extra file is a few megabytes against the cost
        # of losing a lecture entirely.
        existing_size = dest.stat().st_size   # capture before dest is rebound
        stem = dest.stem
        n = 2
        while dest.with_name(f"{stem}__{n}.wav").exists():
            n += 1
        dest = dest.with_name(f"{stem}__{n}.wav")
        app.logger.warning(
            "upload: %s already exists with different content (%d vs %d bytes)"
            " -- saved as %s instead",
            filename, existing_size, written, dest.name,
        )

    tmp.replace(dest)
    return jsonify({"ok": True, "filename": dest.name, "bytes": written})


@app.route("/api/lectures", methods=["GET"])
def api_lectures():
    """Recordings sitting on THIS SERVER, waiting to be transcribed.

    This endpoint exists because the upload path broke an assumption the
    Lecture Sync page was built on. That page listed files on the robot's SD
    card, which was the only place recordings ever lived -- but uploaded files
    are moved into /sent on the device, so they disappear from that listing
    the instant they arrive here. The page ended up reporting "no recordings"
    while holding the file the whole time.

    Files already transcribed are excluded: their audio is deleted after a
    successful job (see KEEP_AUDIO), so anything still on disk here is by
    definition unprocessed -- but a job may also have been run with
    KEEP_AUDIO=1, so the job table is checked rather than assumed.
    """
    d = Path(__file__).parent / "downloaded_lectures"
    if not d.is_dir():
        return jsonify({"ok": True, "files": []})

    done = {j["filename"] for j in db.list_jobs(limit=500)
            if j["status"] == "done"}

    files = []
    for p in sorted(d.glob("*.wav")):
        st = p.stat()
        # 1.92 MB per recorded minute at 16kHz mono 16-bit. Duration is shown
        # rather than size because "38 MB" tells you nothing about which
        # lecture this is, while "20 min" is immediately recognisable.
        seconds = (st.st_size - 44) / (16000 * 2)   # minus the WAV header
        files.append({
            "name": p.name,
            "size": st.st_size,
            "minutes": round(seconds / 60, 1),
            # Rounding a 19-second test clip to "0 min" made it look like an
            # empty file. Below a minute, seconds are the useful unit.
            "duration_text": (f"{seconds:.0f} sec" if seconds < 60
                              else f"{seconds / 60:.0f} min"),
            "transcribed": p.name in done,
        })
    return jsonify({"ok": True, "files": files})


@app.route("/api/device/files", methods=["GET"])
def api_device_files():
    """Lists recordings currently on the robot's SD card, so the Lecture
    Sync page can offer them instead of making you remember filenames.

    Returns 200 with {"ok": false, "error": ...} rather than an error
    status when the robot is simply unreachable -- that's an expected
    everyday condition (robot off, not on WiFi), not a server fault, and
    the page renders it as an empty list with an explanation."""
    if whisper_transcribe is None:
        # Hosted deployment. Not an error to report loudly: the robot uploads
        # its recordings here by itself, so this listing is a convenience for
        # the local setup, not something the hosted app needs.
        return jsonify({"ok": False, "files": [],
                        "error": "the robot's SD card can't be read from the "
                                 "hosted server -- recordings appear here once "
                                 "the robot uploads them"})
    try:
        files = whisper_transcribe.list_device_files(config.STUDYBOT_HOST, config.STUDYBOT_API_KEY)
    except whisper_transcribe.DeviceRequestError as e:
        return jsonify({"ok": False, "error": str(e), "files": []})
    except AttributeError:
        return jsonify({"ok": False, "error": "device file listing isn't available in transcribe.py", "files": []})
    return jsonify({"ok": True, "files": files})


# ---------------------------------------------------------------------
# Focus sessions
# ---------------------------------------------------------------------

@app.route("/api/focus-sessions", methods=["GET"])
def api_list_focus_sessions():
    return jsonify(db.list_focus_sessions())


@app.route("/api/focus-sessions", methods=["POST"])
def api_add_focus_session():
    body = request.get_json(force=True, silent=True) or {}
    required = ("started_at", "ended_at", "planned_minutes", "actual_seconds")
    missing = [k for k in required if body.get(k) in (None, "")]
    if missing:
        return jsonify({"error": f"missing required field(s): {', '.join(missing)}"}), 400

    try:
        planned = int(body["planned_minutes"])
        actual = int(body["actual_seconds"])
    except (TypeError, ValueError):
        return jsonify({"error": "planned_minutes and actual_seconds must be numbers"}), 400

    if actual < 0 or planned <= 0:
        return jsonify({"error": "durations must be positive"}), 400

    timer_session_id = body.get("timer_session_id")
    if timer_session_id is not None and (not isinstance(timer_session_id, str) or not 1 <= len(timer_session_id) <= 64):
        return jsonify(error="invalid timer_session_id"), 400

    session_id = db.insert_focus_session(
        started_at=body["started_at"],
        ended_at=body["ended_at"],
        planned_minutes=planned,
        timer_session_id=timer_session_id,
        actual_seconds=actual,
        subject=(body.get("subject") or None),
        task_id=body.get("task_id"),
        completed=bool(body.get("completed", True)),
    )
    return jsonify({"id": session_id}), 201


# ---------------------------------------------------------------------
# Journal
# ---------------------------------------------------------------------

@app.route("/api/journal", methods=["GET"])
def api_list_journal():
    return jsonify(db.list_journal_entries())


@app.route("/api/journal", methods=["POST"])
def api_add_journal():
    body = request.get_json(force=True, silent=True) or {}
    difficult = (body.get("difficult") or "").strip()
    learned = (body.get("learned") or "").strip()
    note = (body.get("note") or "").strip()

    # An entry with every field blank is a misclick, not a reflection.
    if not (difficult or learned or note):
        return jsonify({"error": "write something in at least one field"}), 400

    entry_id = db.insert_journal_entry(
        subject=(body.get("subject") or None),
        difficult=difficult or None,
        learned=learned or None,
        note=note or None,
        session_id=body.get("session_id"),
    )
    return jsonify({"id": entry_id}), 201


@app.route("/api/journal/<int:entry_id>", methods=["DELETE"])
def api_delete_journal(entry_id):
    if not db.delete_journal_entry(entry_id):
        return jsonify({"error": "entry not found"}), 404
    return jsonify({"deleted": entry_id})


# ---------------------------------------------------------------------
# Exams
# ---------------------------------------------------------------------

@app.route("/api/exams", methods=["GET"])
def api_list_exams():
    return jsonify(db.list_exams(upcoming_only=request.args.get("upcoming") == "1"))


@app.route("/api/exams", methods=["POST"])
def api_add_exam():
    body = request.get_json(force=True, silent=True) or {}
    subject = (body.get("subject") or "").strip()
    title = (body.get("title") or "").strip()
    exam_date = (body.get("exam_date") or "").strip()
    if not subject or not title or not exam_date:
        return jsonify({"error": "subject, title and exam_date are required"}), 400

    exam_id = db.insert_exam(subject, title, exam_date, (body.get("notes") or None))
    return jsonify({"id": exam_id}), 201


@app.route("/api/exams/<int:exam_id>", methods=["DELETE"])
def api_delete_exam(exam_id):
    if not db.delete_exam(exam_id):
        return jsonify({"error": "exam not found"}), 404
    return jsonify({"deleted": exam_id})


# ---------------------------------------------------------------------
# Progress
# ---------------------------------------------------------------------

@app.route("/api/progress", methods=["GET"])
def api_progress():
    return jsonify(db.progress_stats())


# ---------------------------------------------------------------------
# Lecture notes
#
# Keyed on job id rather than filename. A filename is what the robot happened
# to call the recording and can repeat across days if the firmware's counter
# resets; the job id is the thing that actually identifies one run of one
# lecture, and it is already what the Lecture Sync page polls with.
# ---------------------------------------------------------------------

@app.route("/api/lectures/notes", methods=["GET"])
def api_list_notes():
    """Every lecture that has notes, newest first."""
    return jsonify(db.list_lecture_notes(with_content=request.args.get("content") == "1"))


@app.route("/api/lectures/<int:job_id>/notes", methods=["GET"])
def api_get_notes(job_id):
    """404 here is a normal state, not a bug: lectures synced before this
    feature existed have no row, and neither does one whose sync is still
    running. The UI treats it as 'no notes yet' rather than an error."""
    notes = db.get_lecture_notes(job_id)
    if notes is None:
        return jsonify({"error": "no notes for this lecture"}), 404
    return jsonify(notes)


@app.route("/api/lectures/<int:job_id>/notes", methods=["PATCH"])
def api_update_notes(job_id):
    """Saves the student's edits. Marks the row edited, which also protects it
    from being overwritten if the lecture is ever re-synced (see
    db.save_lecture_notes)."""
    if db.get_lecture_notes(job_id) is None:
        return jsonify({"error": "no notes for this lecture"}), 404

    body = request.get_json(force=True, silent=True) or {}
    summary = body.get("summary")
    key_points = body.get("key_points")

    # Validated rather than trusted, because this writes a JSON blob straight
    # into a column the UI later renders. The shape check is cheap and the
    # alternative is a malformed row that breaks the page for every lecture,
    # not just this one.
    if key_points is not None:
        if not isinstance(key_points, list) or not all(
                isinstance(k, dict) and isinstance(k.get("point"), str)
                for k in key_points):
            return jsonify({"error": "key_points must be a list of objects, each with a 'point' string"}), 400

    if summary is not None and not isinstance(summary, str):
        return jsonify({"error": "summary must be a string"}), 400

    if not db.update_lecture_notes(job_id, summary=summary, key_points=key_points):
        return jsonify({"error": "nothing to update -- send summary and/or key_points"}), 400
    return jsonify(db.get_lecture_notes(job_id))


if __name__ == "__main__":
    if not config.GROQ_API_KEY:
        print("WARNING: GROQ_API_KEY isn't set (Backend/.env) -- /api/sync will fail until it is.")
    print(f"StudyBot backend starting on http://0.0.0.0:{config.FLASK_PORT}")
    # debug=True by default -- unchanged from before, still what you want on
    # your own laptop (auto-reload, full tracebacks). The Werkzeug debugger
    # is a real remote-code-execution risk if it's ever reachable from the
    # public internet, though, so the Render deployment sets FLASK_DEBUG=0
    # to turn it off there specifically.
    debug_mode = os.environ.get("FLASK_DEBUG", "1") == "1"
    app.run(host="0.0.0.0", port=config.FLASK_PORT, debug=debug_mode)
