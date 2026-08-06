#!/usr/bin/env python3
"""
Prove the Turso database actually works before trusting it with real data.

    cd Backend
    source ../Whisper/.venv/bin/activate
    python verify_turso.py

WHY THIS EXISTS. The Turso connection layer in db.py was written and tested
against a local stand-in that mimics the libSQL client, because a hosted
database can't be reached from where that code was written. Everything that
could be checked without a network was checked -- all 31 db functions, and the
row shim against sqlite3.Row -- but three things genuinely could not be:

  1. whether the real client's execute() takes the same arguments,
  2. whether Turso supports pragma_table_info (used by the schema migration),
  3. whether the single-statement job claim really is atomic over the wire.

This script exercises exactly those, plus a full pass over every function, and
reports what it finds. If it prints ALL CHECKS PASSED, the layer is sound. If
it doesn't, nothing has been switched over and your local database is
untouched -- which is the point of running it first.

SAFE TO RUN REPEATEDLY. Everything it creates is removed at the end, and it
refuses to run against a database that already has real rows in it.
"""
import os
import sys
import time
import traceback
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import config  # noqa: E402

PASS, FAIL = [], []


def check(label, fn):
    try:
        value = fn()
        PASS.append(label)
        print(f"  [ok]   {label:<44} {str(value)[:34]}")
        return value
    except Exception as e:  # noqa: BLE001
        FAIL.append((label, e))
        print(f"  [FAIL] {label:<44} {type(e).__name__}: {str(e)[:60]}")
        return None


def main() -> int:
    print("Turso verification\n" + "=" * 66)

    if not config.using_turso():
        print("\nTURSO_DATABASE_URL / TURSO_AUTH_TOKEN aren't both set in .env.")
        print("Nothing to verify. (That's not a failure -- the app is still")
        print("using local SQLite, which is the default.)")
        return 1

    # Never print the token. The URL is safe enough to show and confirms you
    # are pointed at the database you think you are.
    print(f"\nDatabase: {config.TURSO_DATABASE_URL}")
    print(f"Token:    {'*' * 12} ({len(config.TURSO_AUTH_TOKEN)} chars)\n")

    import db

    # ---- connectivity ---------------------------------------------------
    print("Connection")
    t0 = time.time()
    conn = check("connect + create schema", lambda: db.get_connection())
    if conn is None:
        print("\nCouldn't connect. Nothing else can be checked.")
        return 1
    latency = (time.time() - t0) * 1000
    print(f"  [--]   first connection took {latency:.0f} ms")

    check("round trip (SELECT 1)", lambda: conn.execute("SELECT 1").fetchone()[0])

    tables = check(
        "tables exist",
        lambda: sorted(
            r[0] for r in conn.execute(
                "SELECT name FROM sqlite_master WHERE type='table' "
                "AND name NOT LIKE 'sqlite_%'"
            ).fetchall()
        ),
    )
    expected = {"tasks", "focus_sessions", "journal_entries", "exams",
                "device_state", "transcription_jobs"}
    if tables and not expected.issubset(set(tables)):
        FAIL.append(("all 6 tables present", RuntimeError(f"got {tables}")))
        print(f"  [FAIL] missing tables: {expected - set(tables)}")

    # ---- refuse to run over real data -----------------------------------
    existing = conn.execute("SELECT COUNT(*) FROM tasks").fetchone()[0]
    conn.close()
    if existing:
        print(f"\nThis database already has {existing} task(s) in it.")
        print("Refusing to run write tests over real data. If this is a")
        print("scratch database, clear the tasks table and run again.")
        return 1

    # ---- the two features that specifically might not exist -------------
    print("\nFeatures the code depends on")
    c = db.get_connection()
    check(
        "pragma_table_info (schema migrations)",
        lambda: c.execute(
            "SELECT COUNT(*) FROM pragma_table_info(?) WHERE name = ?",
            ("transcription_jobs", "transcript"),
        ).fetchone()[0],
    )
    c.close()

    def atomic_claim():
        """Two threads, one job. Exactly one of them must get it.

        The job queue no longer uses BEGIN IMMEDIATE -- explicit transactions
        don't hold across separate HTTP requests -- and relies instead on a
        single UPDATE ... WHERE id = (SELECT ... LIMIT 1) being atomic. That
        assumption is the one thing worth proving against the real server
        rather than a local stand-in.
        """
        import threading

        jid = db.enqueue_transcription("verify-race.wav", "2026-12-31")
        got = []
        lock = threading.Lock()

        def grab():
            j = db.claim_next_job()
            if j and j["filename"] == "verify-race.wav":
                with lock:
                    got.append(j["id"])

        threads = [threading.Thread(target=grab) for _ in range(4)]
        for t in threads:
            t.start()
        for t in threads:
            t.join()

        c4 = db.get_connection()
        c4.execute("DELETE FROM transcription_jobs WHERE id = ?", (jid,))
        c4.commit()
        c4.close()

        if len(got) != 1:
            raise RuntimeError(f"{len(got)} threads claimed the same job")
        return "exactly one claim"

    check("atomic job claim (4 threads, 1 job)", atomic_claim)

    # ---- every db function ----------------------------------------------
    print("\nDatabase functions")
    tid = check("insert_manual_task", lambda: db.insert_manual_task(
        "VerifyTest", "delete me", "2026-12-31"))
    check("list_tasks", lambda: len(db.list_tasks()))
    check("pending_count", lambda: db.pending_count())
    check("get_task (column by name)", lambda: db.get_task(tid)["subject"])
    check("mark_done", lambda: db.mark_done(tid, True))
    check("update_task", lambda: db.update_task(tid, title="renamed"))

    row = {"subject": "VerifyTest", "title": "extracted", "due_date": "2026-12-31",
           "due_date_raw": "someday", "submission_format": None,
           "source_quote": "verify-script-quote", "confidence": "high"}
    check("insert_tasks (ON CONFLICT insert)",
          lambda: db.insert_tasks([row], "verify.wav", "2026-12-31"))
    check("insert_tasks (ON CONFLICT dedupe)",
          lambda: db.insert_tasks([row], "verify.wav", "2026-12-31"))

    sid = check("insert_focus_session", lambda: db.insert_focus_session(
        "2026-12-31T10:00", "2026-12-31T10:25", 25, 1500, "VerifyTest"))
    check("list_focus_sessions", lambda: len(db.list_focus_sessions()))
    jid_e = check("insert_journal_entry",
                  lambda: db.insert_journal_entry("VerifyTest", "x", "y"))
    check("list_journal_entries", lambda: len(db.list_journal_entries()))
    eid = check("insert_exam",
                lambda: db.insert_exam("VerifyTest", "paper", "2026-12-31"))
    check("list_exams", lambda: len(db.list_exams()))
    check("progress_stats", lambda: len(db.progress_stats()))
    check("study_streaks", lambda: len(db.study_streaks()))

    check("get_device_state", lambda: db.get_device_state()["rev"])
    check("set_device_timer", lambda: db.set_device_timer(1500, 1500, "FOCUS"))
    check("bump_device_rev", lambda: db.bump_device_rev())
    check("stop_device_timer", lambda: db.stop_device_timer())

    jid = check("enqueue_transcription",
                lambda: db.enqueue_transcription("verify.wav", "2026-12-31"))
    check("claim_next_job (atomic)", lambda: db.claim_next_job()["filename"])
    check("set_job_stage", lambda: db.set_job_stage(jid, "transcribing"))
    check("save_transcript", lambda: db.save_transcript(jid, "verification"))
    check("finish_job", lambda: db.finish_job(jid, transcript_chars=12,
                                              found=0, inserted=0, updated=0))
    check("get_job", lambda: db.get_job(jid)["status"])
    check("list_jobs", lambda: len(db.list_jobs()))
    check("requeue_stale_jobs", lambda: db.requeue_stale_jobs())

    # ---- how slow is it really ------------------------------------------
    print("\nLatency (this is what the robot's polling will cost)")
    t0 = time.time()
    for _ in range(10):
        db.pending_count()
    per = (time.time() - t0) * 100
    print(f"  [--]   pending_count x10: {per:.0f} ms each")
    if per > 400:
        print("  [!!]   That's slow. Check the Turso region is near the server.")

    # ---- clean up --------------------------------------------------------
    print("\nCleanup")
    def cleanup():
        c3 = db.get_connection()
        for sql in (
            "DELETE FROM tasks WHERE subject = 'VerifyTest'",
            "DELETE FROM focus_sessions WHERE subject = 'VerifyTest'",
            "DELETE FROM journal_entries WHERE subject = 'VerifyTest'",
            "DELETE FROM exams WHERE subject = 'VerifyTest'",
            "DELETE FROM transcription_jobs WHERE filename = 'verify.wav'",
        ):
            c3.execute(sql)
        c3.commit()
        c3.close()
        return "removed"

    check("remove test rows", cleanup)

    # ---- verdict ---------------------------------------------------------
    print("\n" + "=" * 66)
    if FAIL:
        print(f"{len(FAIL)} CHECK(S) FAILED -- do NOT switch over yet:\n")
        for label, err in FAIL:
            print(f"  {label}\n    {type(err).__name__}: {err}\n")
        print("Your local SQLite database is untouched. Send this output on.")
        return 1

    print(f"ALL {len(PASS)} CHECKS PASSED.")
    print("\nTurso is working. The app will use it automatically now that")
    print("TURSO_DATABASE_URL and TURSO_AUTH_TOKEN are set -- restart the")
    print("server. To go back to local SQLite, comment those two out.")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except KeyboardInterrupt:
        raise SystemExit(130)
    except Exception:
        traceback.print_exc()
        print("\nVerification crashed. Nothing was switched over.")
        raise SystemExit(1)
