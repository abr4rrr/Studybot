"""
StudyBot Backend -- background transcription worker
---------------------------------------------------
Runs the fetch -> transcribe -> extract -> store pipeline off the HTTP
request, so /api/sync can answer immediately instead of holding a connection
open for the many minutes Whisper needs.

WHY THIS EXISTS AT ALL. The original /api/sync did the whole pipeline inline.
That was the right first version -- one user, one button, one wait -- and
app.py said as much in its own docstring:

    "It's a synchronous, blocking request on purpose for this MVP [...] If
    this ever needs to not freeze the tab while running, the honest fix is a
    background job queue, not just cranking up timeouts."

Six or seven 15-20 minute lectures a day is the point where that stops being
hypothetical. At 1.92 MB per recorded minute the audio itself is fine; it is
the CPU time that breaks the model. A blocking request that runs for twenty
minutes will be abandoned by the browser, and a user who presses the button
again then starts the same expensive work a second time in parallel.

DESIGN, AND ITS LIMITS. One worker thread per process, pulling one job at a
time from the transcription_jobs table. Deliberately not a thread per job:
Whisper saturates the CPU, so two at once finish later than two in sequence
and make everything else on the machine sluggish meanwhile.

Threads rather than processes because the expensive work happens inside
Whisper's native code, which releases the GIL -- so the Python-level
concurrency penalty that would normally argue for multiprocessing does not
apply here, and threads share the SQLite connection handling and imports
without any of the pickling awkwardness.

This is NOT a general job runner and should not grow into one. If it ever
needs retries, scheduling, priorities, or work spread across machines, the
honest answer is a real queue (RQ, Celery, or just Postgres with SKIP LOCKED)
rather than gradually reinventing one badly here.
"""
import functools
import sys
import threading
import time

from werkzeug.utils import secure_filename

import config
import db

# Unbuffered printing.
#
# This worker's output is the only window into a process that can run for
# tens of minutes with no other feedback. Python buffers stdout whenever it
# isn't a terminal -- which is exactly the case under gunicorn, a log file, or
# a systemd unit -- so "jobs: starting #3" can sit invisible in a buffer while
# you sit watching an apparently dead terminal wondering if anything is
# happening. flush=True costs nothing at this volume (a handful of lines per
# lecture) and makes the log trustworthy.
print = functools.partial(print, flush=True)  # noqa: A001 -- deliberate shadow

# How long the worker sleeps when it finds nothing to do. Short enough that
# pressing Sync feels immediate, long enough that an idle laptop isn't
# hammering SQLite thousands of times a minute for no reason.
IDLE_POLL_SECONDS = 2.0

_worker_thread = None
_worker_lock = threading.Lock()


def _maybe_delete_audio(local_path: str) -> bool:
    """Removes the WAV once its transcript is safely stored. Returns whether
    it actually deleted anything.

    Never raises: failing to delete a file is untidy, but reporting the whole
    job as failed because of it would be worse -- the transcription succeeded
    and the assignments are stored, which is what the user actually wanted.
    """
    import config
    from pathlib import Path

    if config.KEEP_AUDIO:
        return False
    try:
        p = Path(local_path)
        if p.is_file():
            size = p.stat().st_size
            p.unlink()
            print(f"jobs: deleted {p.name} ({size / 1e6:.1f} MB) -- transcript kept")
            return True
    except OSError as e:
        print(f"jobs: could not delete {local_path}: {e}")
    return False


def valid_recording_name(name) -> bool:
    return isinstance(name, str) and name.lower().endswith(".wav") and secure_filename(name) == name


def _generate_notes(job_id: int, filename: str, lecture_date: str,
                    transcript_text: str) -> None:
    """Writes revision notes for a lecture whose tasks are already stored.

    NEVER RAISES, AND IS CALLED LAST ON PURPOSE. Assignments are what a
    lecture sync is for; notes are a bonus built from a transcript that is
    already safely in the database. If this ran inside the main try block, a
    Groq rate limit here would mark the whole job 'error' after the tasks had
    already been inserted, so the user would see a failed sync, press the
    button again, and pay for a second transcription of a lecture that
    actually worked. Failing quietly into the notes row instead means the
    damage is confined to the thing that broke.

    Ordering note: this runs after the robot sync rather than before it, so a
    slow summarisation call cannot delay the eyes updating to the new task
    count. The eyes are the visible part of the product; notes can be a few
    seconds late and nobody notices."""
    from summarise_lecture import MODEL, summarise_transcript

    try:
        db.set_job_stage(job_id, "summarising")
        notes = summarise_transcript(transcript_text, lecture_date)
        db.save_lecture_notes(
            job_id, filename=filename, lecture_date=lecture_date,
            summary=notes.get("summary") or "",
            key_points=notes.get("key_points") or [],
            insufficient_content=bool(notes.get("insufficient_content")),
            model=MODEL,
        )
        n = len(notes.get("key_points") or [])
        print(f"jobs: notes for #{job_id}: {n} key point(s)"
              + (" (no teaching content found)" if notes.get("insufficient_content") else ""))
    except Exception as e:  # noqa: BLE001 -- see docstring
        message = f"{type(e).__name__}: {e}"
        print(f"jobs: notes for #{job_id} failed: {message}")
        # Recorded rather than swallowed. A row saying why is something the
        # page can show and the user can act on; no row at all looks identical
        # to a lecture synced before this feature existed.
        try:
            db.save_lecture_notes(job_id, filename=filename,
                                  lecture_date=lecture_date, error=message)
        except Exception as inner:  # noqa: BLE001
            print(f"jobs: could not even record the notes failure: {inner}")


def _run_job(job: dict) -> None:
    """Executes one claimed job. Never raises -- a job that fails must be
    recorded as failed, because an exception escaping here would kill the
    worker thread and silently strand every job queued behind it."""
    job_id = job["id"]
    filename = job["filename"]
    lecture_date = job["lecture_date"]
    if not valid_recording_name(filename):
        db.finish_job(job_id, error="Choose a WAV filename from your recordings.")
        return

    # Imported here rather than at module scope on purpose: transcribe.py
    # pulls in Whisper, which is slow to import and needs sys.path set up by
    # app.py first. Deferring it keeps this module importable on its own
    # (handy for tests) and keeps server startup fast.
    import config
    import robot
    import transcription
    from pathlib import Path
    from extract_tasks import extract_from_transcript

    try:
        db.set_job_stage(job_id, "fetching")
        local = Path(__file__).parent / "downloaded_lectures" / filename
        if local.is_file() and local.stat().st_size > 0:
            local_path = str(local)
        else:
            # Not here yet -- fall back to pulling it off the device, which
            # only works on the same network. Imported here rather than at the
            # top because ../Whisper isn't deployed to the hosted backend, and
            # a missing module should mean "this one route is unavailable"
            # rather than "the worker cannot start".
            try:
                import transcribe as whisper_transcribe
            except ImportError:
                db.finish_job(job_id, error=(
                    f"{filename} isn't on the server. The robot uploads "
                    "recordings automatically once it's back on WiFi -- wait "
                    "for it to appear, then sync again."))
                return
            local_path = whisper_transcribe.fetch_from_device(
                config.STUDYBOT_HOST, filename, config.STUDYBOT_API_KEY)

        db.set_job_stage(job_id, "transcribing")
        print(f"jobs: transcribing with {transcription.describe_backend()}")
        transcript_text = transcription.transcribe(local_path)
        if not transcript_text:
            db.finish_job(job_id, error="transcription returned empty text -- "
                                        "check the audio has speech in it")
            return

        # Saved immediately, before anything else can fail. See save_transcript.
        db.save_transcript(job_id, transcript_text)

        db.set_job_stage(job_id, "extracting")
        result = extract_from_transcript(transcript_text, lecture_date)
        assignments = result["assignments"]

        db.set_job_stage(job_id, "storing")
        stats = {"inserted": 0, "updated": 0}
        if assignments:
            stats = db.insert_tasks(assignments, lecture_source=filename,
                                    lecture_date=lecture_date)

        # Same dual update as the interactive routes: push for the LAN path,
        # bump the revision for the polling path.
        robot.sync_eyes_to_pending_count(db.pending_count())
        db.bump_device_rev()

        _generate_notes(job_id, filename, lecture_date, transcript_text)

        # Only now is deleting the audio safe: the transcript is committed,
        # the assignments are stored, and nothing downstream reads the WAV
        # again. Doing this any earlier would risk losing a lecture to a
        # crash in between.
        deleted = _maybe_delete_audio(local_path)

        db.finish_job(job_id,
                      transcript_chars=len(transcript_text),
                      found=len(assignments),
                      inserted=stats["inserted"],
                      updated=stats["updated"],
                      transcript=transcript_text,
                      audio_deleted=deleted)
    except Exception as e:  # noqa: BLE001 -- see docstring above
        db.finish_job(job_id, error=f"{type(e).__name__}: {e}")


def _worker_loop() -> None:
    # One sweep at startup catches jobs left 'running' by a process that died
    # (Ctrl-C, a crash, the laptop sleeping mid-transcription). Without this
    # they would sit there forever and the UI would poll a spinner that never
    # resolves.
    try:
        recovered = db.requeue_stale_jobs()
        if recovered:
            print(f"jobs: requeued {recovered} stale job(s) from a previous run")
    except Exception as e:  # noqa: BLE001
        print(f"jobs: could not check for stale jobs: {e}")

    while True:
        try:
            job = db.claim_next_job()
        except Exception as e:  # noqa: BLE001
            print(f"jobs: could not claim a job: {e}")
            job = None

        if job is None:
            time.sleep(IDLE_POLL_SECONDS)
            continue

        print(f"jobs: starting #{job['id']} ({job['filename']})")
        started = time.time()
        _run_job(job)
        print(f"jobs: finished #{job['id']} in {time.time() - started:.0f}s")


def ensure_worker_running() -> None:
    """Starts the worker thread if it isn't already going.

    Called lazily from the enqueue path rather than at import time so that
    merely importing this module (in a test, or a management script) doesn't
    spawn a thread that starts transcribing things.

    daemon=True so Ctrl-C actually stops the server. A job interrupted this
    way is picked up again by requeue_stale_jobs() on the next start -- and
    since transcription is pure computation with no side effects until the
    'storing' stage, redoing one costs time but corrupts nothing.
    """
    # WORKER_ENABLED exists because the database is now shared. Turso is
    # reachable from anywhere, so a laptop running ./run.sh for development
    # and the deployed instance on Render are two servers on ONE job queue.
    #
    # Claiming is atomic, so they never both transcribe the same job -- that
    # part is safe. The failure is subtler: the .wav lives on the disk of
    # whichever machine received the upload. If the laptop wins the claim for
    # a recording the robot uploaded to Render, it looks for a file that was
    # never on this machine, fails, and marks the job `error`. A lecture that
    # uploaded perfectly reads as broken, and nothing points at the cause.
    #
    # Default off, so the safe configuration is the one you get by doing
    # nothing. Render sets WORKER_ENABLED=1 in render.yaml; a laptop that
    # genuinely needs to transcribe locally sets it in Backend/.env.
    if not config.WORKER_ENABLED:
        print("jobs: worker disabled (WORKER_ENABLED is not set) -- "
              "jobs will queue but nothing here will process them")
        return

    global _worker_thread
    with _worker_lock:
        if _worker_thread is not None and _worker_thread.is_alive():
            return
        _worker_thread = threading.Thread(
            target=_worker_loop, name="studybot-transcriber", daemon=True)
        _worker_thread.start()
        print("jobs: transcription worker started")
