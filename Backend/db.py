"""
StudyBot Phase 4 -- SQLite task storage
-----------------------------------------
Shared persistence layer for extracted assignments/deadlines. Kept
separate from extract_tasks.py so Phase 5's Flask app can import this
module directly (to list/update tasks for the web UI) without dragging
in the Groq extraction logic -- single responsibility, one file per job.

Schema (table: tasks):
    id                 INTEGER PRIMARY KEY
    subject            TEXT    -- e.g. "Physics" -- as stated by the model, not validated against a fixed subject list
    title              TEXT    -- short description of the assignment
    due_date           TEXT    -- ISO YYYY-MM-DD, or NULL if it couldn't be confidently resolved
    due_date_raw       TEXT    -- the exact phrase the teacher used, e.g. "next Friday" -- sanity-check due_date against this
    submission_format  TEXT    -- e.g. "PDF upload to ManageBac", or NULL if not mentioned
    source_quote       TEXT    -- the transcript sentence this was extracted from -- your evidence trail
    confidence         TEXT    -- "high" | "medium" | "low", the model's own estimate
    lecture_source     TEXT    -- originating filename, e.g. "lecture_1.wav"
    lecture_date       TEXT    -- ISO date you told the extractor the lecture happened on
    done               INTEGER -- 0/1, ticked off in the web app (Phase 5) -- this is what the robot's eyes will read
    created_at         TEXT    -- UTC timestamp this row was inserted

A UNIQUE constraint on (lecture_source, source_quote) makes inserts
idempotent -- re-running extraction on the same lecture (e.g. after
tweaking the prompt) won't duplicate rows, it just skips ones that
already exist.
"""

import atexit
import json
import sqlite3
import threading
import uuid
from datetime import datetime, timedelta, timezone
from pathlib import Path

DB_PATH = Path(__file__).parent / "studybot.db"

SCHEMA = """
CREATE TABLE IF NOT EXISTS tasks (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    subject TEXT NOT NULL,
    title TEXT NOT NULL,
    due_date TEXT,
    due_date_raw TEXT,
    submission_format TEXT,
    source_quote TEXT NOT NULL,
    confidence TEXT NOT NULL,
    lecture_source TEXT NOT NULL,
    lecture_date TEXT NOT NULL,
    done INTEGER NOT NULL DEFAULT 0,
    created_at TEXT NOT NULL,
    UNIQUE(lecture_source, source_quote)
);

-- One row per completed (or abandoned) Pomodoro work block.
--
-- Deliberately only logs WORK blocks, not breaks: a break isn't study
-- time, and counting it would inflate every stat on the Progress page.
--
-- `actual_seconds` is stored separately from `planned_minutes` because
-- they genuinely differ -- you can stop a 25-minute timer at 9 minutes.
-- Progress stats must use actual_seconds, or a habit of bailing early
-- would still look like full sessions. `completed` records whether the
-- timer was allowed to run out (1) or stopped early (0), so an honest
-- "how often do I actually finish a session" metric is possible later.
--
-- task_id is a soft link, NOT a foreign key with cascade: deleting a
-- task shouldn't erase the historical fact that you studied for it.
CREATE TABLE IF NOT EXISTS focus_sessions (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    started_at TEXT NOT NULL,
    ended_at TEXT NOT NULL,
    planned_minutes INTEGER NOT NULL,
    actual_seconds INTEGER NOT NULL,
    subject TEXT,
    task_id INTEGER,
    completed INTEGER NOT NULL DEFAULT 1,
    created_at TEXT NOT NULL
);

-- Post-session reflection. The three prompts are stored as separate
-- columns rather than one blob of text so the Progress page can later
-- surface patterns (e.g. "Chemistry shows up in `difficult` most often")
-- without having to parse free text.
CREATE TABLE IF NOT EXISTS journal_entries (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    session_id INTEGER,
    subject TEXT,
    difficult TEXT,
    learned TEXT,
    note TEXT,
    created_at TEXT NOT NULL
);

-- Exams are kept in their own table rather than as a `type` column on
-- tasks. They behave differently: an exam isn't something you tick off
-- as "submitted", it has no submission_format, it's never extracted
-- from a lecture with a source_quote, and it shouldn't feed the robot's
-- pending-task count the same way an assignment does. Forcing both into
-- one table would mean half the columns are NULL for every row.
CREATE TABLE IF NOT EXISTS exams (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    subject TEXT NOT NULL,
    title TEXT NOT NULL,
    exam_date TEXT NOT NULL,
    notes TEXT,
    created_at TEXT NOT NULL
);

-- Desired state for the physical robot, as a SINGLE row (id is pinned to 1
-- by the CHECK constraint -- there is exactly one robot).
--
-- WHY THIS IS IN THE DATABASE AND NOT A MODULE-LEVEL DICT: the robot is
-- moving from being pushed to (backend opens an HTTP connection to the
-- device) to pulling (device polls us). That means the browser writes this
-- state in one request and the robot reads it in a completely different
-- one, possibly seconds later. A Python dict would work on a single-process
-- `python app.py`, and then silently break the moment this runs under
-- `gunicorn -w 2`, because the worker that handled the browser's request
-- and the worker that answers the robot's poll are different processes with
-- different memory. That class of bug only shows up in production, which is
-- the worst possible time to find it.
--
-- TIMER IS STORED AS AN ABSOLUTE END TIME, NOT A COUNTDOWN. Storing
-- "remaining seconds" would mean the value is only correct at the instant
-- it was written, and every poll afterwards would need to guess how much
-- time had passed. `timer_ends_at` is true regardless of when it's read,
-- so the robot gets an accurate number whether it polls 1 second or 90
-- seconds after the session started -- including after the device reboots
-- mid-session.
--
-- `rev` increments on every meaningful change. The device sends back the
-- last rev it saw; if nothing has changed we can tell it so cheaply and it
-- can skip redrawing the screen. Redrawing a 466x466 canvas is not free.

CREATE TABLE IF NOT EXISTS device_state (
    id INTEGER PRIMARY KEY CHECK (id = 1),
    timer_ends_at REAL,          -- epoch seconds (UTC); NULL when no timer is running
    timer_total INTEGER,         -- original length in seconds, for drawing the progress ring
    timer_label TEXT,
    rev INTEGER NOT NULL DEFAULT 0,
    updated_at TEXT
);

-- One row per "transcribe this recording" request.
--
-- WHY A TABLE AND NOT JUST A THREAD. Transcribing a 20-minute lecture takes
-- minutes of CPU, and a school day produces six or seven of them. Running
-- that inside the HTTP request (as /api/sync did originally) means the
-- browser sits on an open connection for the whole time and eventually gives
-- up -- and a user who then presses the button again starts the same work a
-- second time, in parallel, on a machine that could barely do it once.
--
-- Recording the request as a row decouples "I asked for this" from "this has
-- finished". The request returns immediately with an id, the browser polls
-- that id, and closing the tab or losing WiFi no longer cancels the work or
-- loses the result.
--
-- `stage` exists so the UI can report what is actually happening instead of
-- the timed guesses the Lecture Sync page used to display. `heartbeat` is
-- how a job orphaned by a crashed process is eventually noticed, since
-- nothing else would ever move it out of 'running'.
CREATE TABLE IF NOT EXISTS transcription_jobs (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    filename TEXT NOT NULL,
    lecture_date TEXT NOT NULL,
    status TEXT NOT NULL,          -- queued | running | done | error
    stage TEXT,                    -- fetching | transcribing | extracting | storing | summarising
    error TEXT,
    transcript_chars INTEGER,
    found INTEGER,
    inserted INTEGER,
    updated INTEGER,
    created_at TEXT NOT NULL,
    started_at TEXT,
    finished_at TEXT,
    heartbeat TEXT,
    -- The transcript is kept, the audio is not (see AUDIO_RETENTION in
    -- config.py). A 20-minute lecture is ~38MB of WAV and a few KB of text,
    -- and everything downstream -- assignment extraction, re-running it with
    -- a better prompt later, searching what was said -- needs the text, not
    -- the audio. Storing the transcript is what makes deleting the recording
    -- a safe thing to do rather than a lossy one.
    transcript TEXT,
    audio_deleted INTEGER NOT NULL DEFAULT 0,
    claim_token TEXT
);

-- Revision notes generated from a transcript: a short summary and a handful
-- of key points, each carrying the verbatim sentence it came from.
--
-- WHY A SEPARATE TABLE RATHER THAN MORE COLUMNS ON transcription_jobs.
-- That table is a log of work attempted: it records what ran, how long it
-- took and why it failed, and requeue_stale_jobs() will happily re-run a row
-- in it. Notes are content the student owns and edits. Putting editable
-- content in a table that gets re-run is how edits get silently overwritten.
-- Keeping them apart makes the rule enforceable in one place (see
-- save_lecture_notes: a regenerated set never replaces an edited one).
--
-- job_id is the primary key rather than an autoincrement id because a lecture
-- has exactly one set of generated notes, and making that a constraint the
-- database enforces is cheaper than remembering to check for duplicates.
--
-- key_points is JSON, not a child table. It is only ever read and written
-- whole, never queried across lectures or joined against, so a child table
-- would buy nothing and cost a join plus ordering columns. If key points ever
-- need to be searched or linked to the Science Knowledge Base, that is the
-- point to normalise this, and not before.
CREATE TABLE IF NOT EXISTS lecture_notes (
    job_id       INTEGER PRIMARY KEY,
    filename     TEXT,
    lecture_date TEXT,
    summary      TEXT,
    key_points   TEXT NOT NULL DEFAULT '[]',  -- JSON array, see NOTES_SCHEMA
    insufficient_content INTEGER NOT NULL DEFAULT 0,
    model        TEXT,           -- which model wrote these, for comparing prompts
    error        TEXT,           -- set when generation failed; the job itself still succeeded
    -- Whether the student has changed anything. Two jobs: it protects the row
    -- from being overwritten by a regeneration, and it is the honest measure
    -- of whether these notes were useful. Notes nobody touches are notes
    -- nobody read.
    edited       INTEGER NOT NULL DEFAULT 0,
    generated_at TEXT NOT NULL,
    edited_at    TEXT
);
"""


# Columns added to tables that already exist in the wild.
#
# CREATE TABLE IF NOT EXISTS does nothing when the table is already there, so
# adding a column to SCHEMA alone has no effect on any database that has been
# run before -- the code would then query a column that exists on a fresh
# install and not on yours, which is a confusing way to find out. Each entry
# here is applied once, if missing.
_MIGRATIONS = (
    ("transcription_jobs", "transcript", "TEXT"),
    ("transcription_jobs", "audio_deleted", "INTEGER NOT NULL DEFAULT 0"),
    ("transcription_jobs", "claim_token", "TEXT"),
    # When the device last polled /api/device/state. See device_seen() below
    # for why this replaced dialling the robot to ask if it was there.
    ("device_state", "device_last_seen", "REAL"),
    ("device_state", "timer_session_id", "TEXT"),
    ("device_state", "timer_frozen_remaining", "REAL"),
    ("focus_sessions", "timer_session_id", "TEXT"),
)


def _apply_migrations(conn: sqlite3.Connection) -> None:
    for table, column, decl in _MIGRATIONS:
        exists = conn.execute(
            "SELECT COUNT(*) FROM pragma_table_info(?) WHERE name = ?",
            (table, column),
        ).fetchone()[0]
        if not exists:
            conn.execute(f"ALTER TABLE {table} ADD COLUMN {column} {decl}")
    conn.execute("CREATE UNIQUE INDEX IF NOT EXISTS focus_timer_session "
                 "ON focus_sessions(timer_session_id)")
    # One-off cleanup of the old October 10 practice note. Scope the
    # deletion to the exact recording and leave its job and tasks intact.
    conn.execute("CREATE TABLE IF NOT EXISTS data_migrations (name TEXT PRIMARY KEY)")
    migration_name = "remove_october_10_practice_note"
    conn.execute(
        "DELETE FROM lecture_notes WHERE lecture_date = ? AND filename = ? "
        "AND NOT EXISTS (SELECT 1 FROM data_migrations WHERE name = ?)",
        ("2026-10-10", "lecture_01.wav", migration_name),
    )
    conn.execute("INSERT OR IGNORE INTO data_migrations (name) VALUES (?)", (migration_name,))
    conn.commit()


# Databases whose schema has already been created in THIS process.
#
# Schema setup used to run on every get_connection() call -- seven CREATE
# TABLE IF NOT EXISTS statements plus two migration probes, every time any
# function touched the database. Against a local file that is microseconds and
# genuinely not worth optimising. Against a database over a network it is
# roughly twenty round trips per call, and since the robot polls twice every
# five seconds it would be around 350,000 needless round trips a day -- enough
# to make a remote database feel broken and to burn through a free tier's
# quota on nothing.
#
# Keyed by target rather than a plain boolean because the test suite points at
# temporary databases; a single flag would mark those "ready" without ever
# having created their tables.
_schema_ready = set()
_schema_lock = threading.Lock()


def _ensure_schema(conn, key: str) -> None:
    if key in _schema_ready:
        return
    with _schema_lock:
        # Re-check inside the lock: two threads can both pass the check above
        # before either takes it, and running the schema twice concurrently is
        # wasteful even though CREATE TABLE IF NOT EXISTS makes it harmless.
        if key in _schema_ready:
            return
        # executescript, not execute: SCHEMA holds several CREATE TABLE
        # statements and sqlite3.execute() only ever runs the first one --
        # which would silently leave focus_sessions/journal_entries/exams
        # missing until something tried to query them.
        conn.executescript(SCHEMA)
        _apply_migrations(conn)
        _schema_ready.add(key)


# ---------------------------------------------------------------------
# libSQL / Turso support
#
# The whole point of choosing Turso over Postgres was that the SQL doesn't
# change. What DOES change is the shape of what comes back: sqlite3 hands out
# sqlite3.Row objects (indexable by both column name and position), while the
# libSQL client returns plain tuples. db.py relies on both forms --
# `dict(row)` and `row["subject"]` in most places, `row[0]` for COUNT(*)
# queries -- so the shims below reproduce sqlite3.Row's behaviour exactly.
#
# Doing it here means not a single query or function elsewhere has to change.
# ---------------------------------------------------------------------

class _Row:
    """Behaves like sqlite3.Row: row[0], row["col"], and dict(row) all work."""

    __slots__ = ("_cols", "_vals")

    def __init__(self, cols, vals):
        self._cols = cols
        self._vals = tuple(vals)

    def __getitem__(self, key):
        if isinstance(key, int):
            return self._vals[key]
        try:
            return self._vals[self._cols.index(key)]
        except ValueError:
            raise KeyError(key)

    # keys() plus __getitem__ is what makes dict(row) work.
    def keys(self):
        return list(self._cols)

    def __iter__(self):
        return iter(self._vals)

    def __len__(self):
        return len(self._vals)

    def __repr__(self):
        return f"_Row({dict(zip(self._cols, self._vals))!r})"


class _Cursor:
    """Presents a libsql_client ResultSet as if it were a sqlite3 cursor.

    The shapes differ in a way that matters: sqlite3 streams rows from a
    cursor, while libsql_client runs the statement and hands back the entire
    ResultSet at once (it speaks HTTP, so there is nothing to stream from).
    Everything is therefore materialised here, and fetchone() walks an index
    rather than pulling from the server.
    """

    def __init__(self, result):
        self._cols = list(getattr(result, "columns", []) or [])
        self._rows = list(getattr(result, "rows", []) or [])
        self._i = 0
        # Names differ from DB-API: rows_affected, not rowcount;
        # last_insert_rowid, not lastrowid.
        self.rowcount = getattr(result, "rows_affected", 0) or 0
        self.lastrowid = getattr(result, "last_insert_rowid", None)

    def fetchone(self):
        if self._i >= len(self._rows):
            return None
        row = self._rows[self._i]
        self._i += 1
        return _Row(self._cols, row)

    def fetchall(self):
        rows = [_Row(self._cols, r) for r in self._rows[self._i:]]
        self._i = len(self._rows)
        return rows

    def __iter__(self):
        return iter(self.fetchall())


class _TursoConnection:
    """Presents the small slice of the sqlite3.Connection API that db.py uses."""

    def __init__(self, conn):
        self._conn = conn

    def execute(self, sql, params=()):
        # libsql_client wants a list of args, and objects it to a bare tuple
        # on some versions. Normalising here keeps every call site unchanged.
        args = list(params) if params else []
        try:
            return _Cursor(self._conn.execute(sql, args))
        except Exception:
            # The pooled client may have died under us (network dropped, node
            # restarted). Throw it away so the next call builds a fresh one,
            # then re-raise -- retrying here would hide a real SQL error as a
            # mysterious double execution.
            _drop_turso_client()
            raise

    def executescript(self, script):
        """Runs a multi-statement script one statement at a time.

        libSQL clients don't reliably expose executescript, so the script has
        to be split here. COMMENTS MUST BE STRIPPED BEFORE SPLITTING, which is
        not obvious and cost a debugging round: SCHEMA contains the comment

            -- last rev it saw; if nothing has changed we can tell it so...

        and splitting on ';' first cuts it in half, leaving " if nothing has
        changed..." as the start of the next chunk. SQLite then reports
        `near "if": syntax error` from somewhere with no apparent connection
        to the real cause.

        Stripping '--' to end-of-line is safe for this schema because none of
        its string literals contain a double dash. That is worth knowing if
        SCHEMA ever grows one.
        """
        cleaned = "\n".join(
            line.split("--", 1)[0] for line in script.splitlines()
        )
        for statement in cleaned.split(";"):
            if statement.strip():
                self._conn.execute(statement)
        self.commit()

    def commit(self):
        # The HTTP client commits each statement as it runs and exposes no
        # commit() at all, so this is a no-op there. Tolerated rather than
        # removed because db.py calls conn.commit() everywhere and those
        # calls are correct and necessary on the sqlite3 path.
        commit = getattr(self._conn, "commit", None)
        if callable(commit):
            commit()

    def close(self):
        # DELIBERATELY DOES NOTHING. The underlying client is pooled and
        # shared (see _turso_client), because creating one costs a TCP and TLS
        # handshake -- measured at ~206ms per call against Mumbai, versus
        # ~60ms once the connection is warm. db.py calls conn.close() after
        # every operation, which is right for a local file and would throw
        # away the expensive part of a remote connection every single time.
        #
        # The client is closed only when it errors and is being replaced, or
        # when the process exits.
        pass


# One live client per thread, reused across calls.
#
# Thread-local rather than a single shared client: libsql_client's sync
# wrapper drives an asyncio loop on a background thread, and sharing one
# across gunicorn's worker threads is not something its documentation
# promises. One per thread is a handful of connections at most (gunicorn runs
# 4 threads here) and sidesteps the question entirely.
_turso_local = threading.local()

# Every client ever handed out, so they can be shut down at exit.
#
# Thread-local storage has no "thread is ending" hook, so a client created on
# a short-lived thread would otherwise just be abandoned -- and aiohttp
# notices, printing "Unclosed client session" and "Unclosed connector" for
# each one. Harmless in itself (the sockets go when the process does) but it
# buries real messages in noise, which is exactly what you don't want in a
# log you're reading to debug something else.
_turso_clients = []
_turso_clients_lock = threading.Lock()


def _turso_client():
    client = getattr(_turso_local, "client", None)
    if client is None:
        client = _new_turso_client()
        with _turso_clients_lock:
            _turso_clients.append(client)
        _turso_local.client = client
    return client


def _close_all_turso_clients():
    with _turso_clients_lock:
        clients, _turso_clients[:] = list(_turso_clients), []
    for client in clients:
        try:
            client.close()
        except Exception:  # noqa: BLE001
            pass


atexit.register(_close_all_turso_clients)


def _drop_turso_client():
    """Discards the cached client after an error so the next call reconnects.

    Without this, one dropped connection -- a laptop sleeping, WiFi changing,
    Turso restarting a node -- would poison the thread's client permanently
    and every later query would fail against a socket that is never coming
    back."""
    client = getattr(_turso_local, "client", None)
    _turso_local.client = None
    if client is not None:
        with _turso_clients_lock:
            if client in _turso_clients:
                _turso_clients.remove(client)
        try:
            client.close()
        except Exception:  # noqa: BLE001
            pass


def _new_turso_client():
    """Opens a Turso connection using the pure-Python HTTP client.

    Deliberately libsql_client and NOT libsql_experimental. The latter is the
    native client and has to compile libSQL from Rust source; on macOS its
    build script calls GNU-style `cp --` flags that BSD cp rejects, so it
    simply cannot be installed there. libsql_client speaks Turso's HTTP API
    from pure Python, installs as a plain wheel everywhere, and needs no
    build toolchain -- which also matters on a slim deployment container.
    """
    import config

    try:
        import libsql_client
    except ImportError:
        raise RuntimeError(
            "TURSO_DATABASE_URL is set but libsql_client isn't installed. "
            "Run: pip install libsql-client"
        )

    # THE URL SCHEME PICKS THE TRANSPORT, and the one Turso hands you in its
    # dashboard picks the wrong one. A libsql:// URL makes this client open a
    # WebSocket (wss://), which Turso's current API refuses with
    # "400 Invalid response status" -- an error that says nothing about
    # WebSockets and sends you looking at credentials instead.
    #
    # Rewriting to https:// selects the plain HTTP transport, which is what
    # the service actually speaks. ws:// and wss:// are normalised too, in
    # case a URL is ever copied from older documentation.
    url = config.TURSO_DATABASE_URL
    for prefix, replacement in (("libsql://", "https://"),
                                ("wss://", "https://"),
                                ("ws://", "http://")):
        if url.startswith(prefix):
            url = replacement + url[len(prefix):]
            break

    return libsql_client.create_client_sync(
        url=url,
        auth_token=config.TURSO_AUTH_TOKEN,
    )


def _connect_turso():
    return _TursoConnection(_turso_client())


def get_connection(db_path: Path = DB_PATH):
    import config

    if config.using_turso():
        conn = _connect_turso()
        _ensure_schema(conn, config.TURSO_DATABASE_URL)
        return conn

    conn = sqlite3.connect(db_path)
    conn.row_factory = sqlite3.Row
    _ensure_schema(conn, str(db_path))
    return conn


def reset_schema_cache() -> None:
    """Forces the next connection to re-create the schema.

    Only for tests, which create and destroy temporary databases within one
    process and would otherwise inherit a 'already done' marker for a file
    that no longer exists."""
    _schema_ready.clear()


def insert_tasks(tasks: list, lecture_source: str, lecture_date: str, db_path: Path = DB_PATH) -> dict:
    """
    Inserts extracted tasks, or UPDATES the existing row if one already
    exists for the same (lecture_source, source_quote) pair.

    This used to skip on conflict instead of updating -- which sounds like
    harmless dedup, but actually means re-running extraction on the same
    lecture (e.g. after a prompt fix, or Groq just answering differently
    on a retry) silently discarded the new, possibly-corrected result and
    kept whatever was stored first, forever. That's a real bug, not a
    feature: it means a wrong due_date from an early test can survive
    indefinitely even after the extraction logic that produced it is
    fixed. UPSERT-ing instead makes the stored data always reflect the
    most recent extraction for a given quote.

    `done` and `created_at` are deliberately NOT touched on update: if
    you'd already ticked something off, re-running extraction shouldn't
    silently un-tick it or reset when you first saw it.

    Returns {"inserted": n, "updated": n}.
    """
    conn = get_connection(db_path)
    inserted = 0
    updated = 0
    now = datetime.now(timezone.utc).isoformat()
    for t in tasks:
        existing = conn.execute(
            "SELECT id FROM tasks WHERE lecture_source = ? AND source_quote = ?",
            (lecture_source, t["source_quote"]),
        ).fetchone()

        conn.execute(
            """INSERT INTO tasks
               (subject, title, due_date, due_date_raw, submission_format,
                source_quote, confidence, lecture_source, lecture_date, done, created_at)
               VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, 0, ?)
               ON CONFLICT(lecture_source, source_quote) DO UPDATE SET
                   subject = excluded.subject,
                   title = excluded.title,
                   due_date = excluded.due_date,
                   due_date_raw = excluded.due_date_raw,
                   submission_format = excluded.submission_format,
                   confidence = excluded.confidence,
                   lecture_date = excluded.lecture_date""",
            (
                t["subject"], t["title"], t["due_date"], t["due_date_raw"],
                t["submission_format"], t["source_quote"], t["confidence"],
                lecture_source, lecture_date, now,
            ),
        )
        if existing:
            updated += 1
        else:
            inserted += 1
    conn.commit()
    conn.close()
    return {"inserted": inserted, "updated": updated}


def update_task(task_id: int, db_path: Path = DB_PATH, **fields) -> bool:
    """
    Partial update -- pass only the fields you want to change, e.g.
    update_task(3, due_date="2026-08-10"). This is what lets a wrong
    extraction actually get fixed from the web app (a bad due_date from
    an ambiguous "next Friday", a Whisper mishearing in the title) instead
    of needing to delete and re-add the task, or edit the database by
    hand.

    Only whitelisted columns can be updated -- this is called with a raw
    JSON body from the web app, so the whitelist is what stops an
    unexpected key in that body from touching a column it shouldn't (e.g.
    `done`, which has its own dedicated mark_done() with robot-sync logic
    that a generic field update would bypass).

    Returns True if a row was actually updated (False if task_id doesn't
    exist, or if no whitelisted fields were passed).
    """
    allowed = {"subject", "title", "due_date", "due_date_raw", "submission_format"}
    fields = {k: v for k, v in fields.items() if k in allowed}
    if not fields:
        return False
    conn = get_connection(db_path)
    set_clause = ", ".join(f"{k} = ?" for k in fields)
    values = list(fields.values()) + [task_id]
    cur = conn.execute(f"UPDATE tasks SET {set_clause} WHERE id = ?", values)
    conn.commit()
    conn.close()
    return cur.rowcount > 0


def delete_task(task_id: int, db_path: Path = DB_PATH) -> bool:
    """Removes a task entirely -- for a bad manual entry, or an extraction
    that was flat-out wrong rather than just mis-dated. Returns True if a
    row was actually removed."""
    conn = get_connection(db_path)
    cur = conn.execute("DELETE FROM tasks WHERE id = ?", (task_id,))
    conn.commit()
    conn.close()
    return cur.rowcount > 0


def list_tasks(include_done: bool = True, db_path: Path = DB_PATH) -> list:
    """Returns all stored tasks as plain dicts, undated tasks last, then by
    due date, most-recently-added first within ties. Used by Phase 5's web
    app and by view_tasks.py here in Phase 4."""
    conn = get_connection(db_path)
    query = "SELECT * FROM tasks"
    if not include_done:
        query += " WHERE done = 0"
    query += " ORDER BY due_date IS NULL, due_date ASC, created_at DESC"
    rows = conn.execute(query).fetchall()
    conn.close()
    return [dict(r) for r in rows]


def mark_done(task_id: int, done: bool = True, db_path: Path = DB_PATH) -> bool:
    """Flips a task's done flag -- the checkbox action from the original
    plan ('tick a task done -> robot eyes relax'). Returns True if a row
    was actually updated (False if that id doesn't exist)."""
    conn = get_connection(db_path)
    cur = conn.execute("UPDATE tasks SET done = ? WHERE id = ?", (1 if done else 0, task_id))
    conn.commit()
    conn.close()
    return cur.rowcount > 0


def pending_count(db_path: Path = DB_PATH) -> int:
    """How many not-done tasks exist. Phase 5 will map this number to which
    of the robot's four eye modes (relaxed/sleepy/angry/urgent) to show."""
    conn = get_connection(db_path)
    n = conn.execute("SELECT COUNT(*) FROM tasks WHERE done = 0").fetchone()[0]
    conn.close()
    return n


def get_task(task_id: int, db_path: Path = DB_PATH) -> dict:
    """Single-row lookup, used by the web app to confirm a task exists
    before acting on it (e.g. before marking it done)."""
    conn = get_connection(db_path)
    row = conn.execute("SELECT * FROM tasks WHERE id = ?", (task_id,)).fetchone()
    conn.close()
    return dict(row) if row else None


def insert_manual_task(subject: str, title: str, due_date: str = None,
                        submission_format: str = None, db_path: Path = DB_PATH) -> int:
    """Adds a task typed directly into the web app -- the 'I can also just
    add tasks manually' option from the original plan, for anything that
    wasn't caught (or couldn't be caught) from a lecture. Returns the new
    row's id.

    source_quote/confidence are NOT NULL in the schema because every
    extracted row is supposed to have real evidence behind it -- a manual
    entry has none, by definition, so these get fixed sentinel values
    instead ("manual" / a note saying so) rather than relaxing the schema
    for everyone. lecture_source is made unique per call (a timestamp) so
    two manually-added tasks with identical text don't collide with the
    (lecture_source, source_quote) UNIQUE constraint that exists to dedupe
    real extractions -- that constraint should never block a human typing
    the same thing twice on purpose.
    """
    conn = get_connection(db_path)
    now = datetime.now(timezone.utc).isoformat()
    lecture_source = f"manual-{now}"
    cur = conn.execute(
        """INSERT INTO tasks
           (subject, title, due_date, due_date_raw, submission_format,
            source_quote, confidence, lecture_source, lecture_date, done, created_at)
           VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, 0, ?)""",
        (
            subject, title, due_date, due_date, submission_format,
            "(manually added, not from a transcript)", "manual",
            lecture_source, now[:10], now,
        ),
    )
    conn.commit()
    task_id = cur.lastrowid
    conn.close()
    return task_id


# ---------------------------------------------------------------------
# Transcription jobs
#
# A job moves queued -> running -> (done | error). Only one runs at a time:
# Whisper is CPU-bound and running several at once on a laptop makes all of
# them slower than running them one after another would have been.
# ---------------------------------------------------------------------

# How long a job may sit in 'running' without its heartbeat moving before we
# assume the process working on it died.
#
# Generous on purpose. The worker cannot update its heartbeat DURING a
# transcribe() call -- that's a single blocking call into Whisper with no
# progress callback -- so this threshold has to comfortably exceed the
# longest plausible transcription. Reclaiming a job that is merely slow would
# mean running it twice at once, which is worse than noticing a dead one late.
STALE_JOB_MINUTES = 90


def enqueue_transcription(filename: str, lecture_date: str, db_path: Path = DB_PATH) -> int:
    """Records a request to transcribe a recording. Returns the job id.

    Deliberately does NOT deduplicate against an existing queued job for the
    same file: re-running a lecture after fixing the extraction prompt is a
    real thing to want, and insert_tasks() is already idempotent on
    (lecture_source, source_quote), so a repeat costs CPU but cannot create
    duplicate tasks.
    """
    conn = get_connection(db_path)
    now = datetime.now(timezone.utc).isoformat()
    cur = conn.execute(
        """INSERT INTO transcription_jobs
           (filename, lecture_date, status, stage, created_at)
           VALUES (?, ?, 'queued', NULL, ?)""",
        (filename, lecture_date, now),
    )
    conn.commit()
    job_id = cur.lastrowid
    conn.close()
    return job_id


def claim_next_job(db_path: Path = DB_PATH) -> dict:
    """Atomically takes the oldest queued job and marks it running.

    ONE STATEMENT, NO EXPLICIT TRANSACTION. The first version wrapped a
    SELECT and an UPDATE in BEGIN IMMEDIATE, which is correct against a local
    SQLite file and impossible against a database over HTTP -- every
    statement there is its own request, so BEGIN and COMMIT don't enclose
    anything and two workers could both claim the same job.

    Instead the row is selected and updated in a single UPDATE whose subquery
    picks the oldest queued job. A single statement is atomic on both
    backends, so a second caller arriving at the same moment simply finds no
    queued row left to match.

    The random claim_token is how we identify which row we just took: without
    it there is no way to ask "which one did I get?" that isn't itself a race
    (started_at can collide, and 'the most recently started' can belong to
    someone else). Written and read back, it names our row unambiguously.

    Returns the claimed job as a dict, or None if the queue is empty.
    """
    conn = get_connection(db_path)
    now = datetime.now(timezone.utc).isoformat()
    token = uuid.uuid4().hex
    try:
        cur = conn.execute(
            "UPDATE transcription_jobs "
            "SET status = 'running', stage = 'fetching', "
            "    started_at = ?, heartbeat = ?, claim_token = ? "
            "WHERE id = (SELECT id FROM transcription_jobs "
            "            WHERE status = 'queued' ORDER BY id LIMIT 1)",
            (now, now, token),
        )
        conn.commit()
        if not cur.rowcount:
            return None

        row = conn.execute(
            "SELECT * FROM transcription_jobs WHERE claim_token = ?", (token,)
        ).fetchone()
        return dict(row) if row else None
    finally:
        conn.close()


def set_job_stage(job_id: int, stage: str, db_path: Path = DB_PATH) -> None:
    """Advances the reported stage and refreshes the heartbeat together --
    they always change at the same moments, and splitting them would let the
    heartbeat go stale while real progress was being made."""
    conn = get_connection(db_path)
    conn.execute(
        "UPDATE transcription_jobs SET stage = ?, heartbeat = ? WHERE id = ?",
        (stage, datetime.now(timezone.utc).isoformat(), job_id),
    )
    conn.commit()
    conn.close()


def finish_job(job_id: int, error: str = None, transcript_chars: int = None,
               found: int = None, inserted: int = None, updated: int = None,
               transcript: str = None, audio_deleted: bool = False,
               db_path: Path = DB_PATH) -> None:
    """Terminal state for a job -- 'error' if a message is given, else 'done'."""
    conn = get_connection(db_path)
    conn.execute(
        """UPDATE transcription_jobs
           SET status = ?, stage = NULL, error = ?, transcript_chars = ?,
               found = ?, inserted = ?, updated = ?, finished_at = ?,
               transcript = COALESCE(?, transcript),
               audio_deleted = ?
           WHERE id = ?""",
        ("error" if error else "done", error, transcript_chars, found,
         inserted, updated, datetime.now(timezone.utc).isoformat(),
         transcript, 1 if audio_deleted else 0, job_id),
    )
    conn.commit()
    conn.close()


def save_transcript(job_id: int, transcript: str, db_path: Path = DB_PATH) -> None:
    """Persists the transcript as soon as it exists, BEFORE extraction runs.

    Ordering matters here. Extraction calls Groq over the network and can
    fail; if the transcript were only written at the end, a Groq outage would
    throw away twenty minutes of CPU and force the whole lecture to be
    transcribed again. Saving it first means a failed extraction costs one
    cheap API retry instead."""
    conn = get_connection(db_path)
    conn.execute(
        "UPDATE transcription_jobs SET transcript = ?, transcript_chars = ? WHERE id = ?",
        (transcript, len(transcript), job_id),
    )
    conn.commit()
    conn.close()


def get_job(job_id: int, db_path: Path = DB_PATH) -> dict:
    conn = get_connection(db_path)
    row = conn.execute("SELECT * FROM transcription_jobs WHERE id = ?", (job_id,)).fetchone()
    conn.close()
    return dict(row) if row else None


def list_jobs(limit: int = 20, db_path: Path = DB_PATH) -> list:
    conn = get_connection(db_path)
    rows = conn.execute(
        "SELECT * FROM transcription_jobs ORDER BY id DESC LIMIT ?", (limit,)
    ).fetchall()
    conn.close()
    return [dict(r) for r in rows]


def requeue_stale_jobs(db_path: Path = DB_PATH) -> int:
    """Puts jobs whose worker evidently died back on the queue.

    Without this a process killed mid-transcription (Ctrl-C, laptop asleep,
    a crash) leaves its job stuck in 'running' forever -- the UI would poll a
    job that nothing is working on, showing a spinner that never resolves and
    never errors. Returns how many were reset."""
    conn = get_connection(db_path)
    cutoff = (datetime.now(timezone.utc) - timedelta(minutes=STALE_JOB_MINUTES)).isoformat()
    cur = conn.execute(
        "UPDATE transcription_jobs SET status = 'queued', stage = NULL, "
        "started_at = NULL, heartbeat = NULL "
        "WHERE status = 'running' AND (heartbeat IS NULL OR heartbeat < ?)",
        (cutoff,),
    )
    conn.commit()
    n = cur.rowcount
    conn.close()
    return n


# ---------------------------------------------------------------------
# Lecture notes (summary + key points derived from a transcript)
#
# See the lecture_notes table comment in SCHEMA for why this is its own table.
# The rule these functions exist to enforce is that generation never destroys
# an edit.
# ---------------------------------------------------------------------

def _notes_row_to_dict(row) -> dict:
    """Turns a stored row into what the API and UI want, with key_points
    parsed back from JSON.

    Defensive about the parse for one specific reason: this column is the only
    place in the schema holding a structured blob, and a row written by an
    older or newer version of NOTES_SCHEMA still has to be readable. A note
    that renders with an empty point list is recoverable; one that raises on
    every page load takes the whole Lecture Sync page down with it."""
    notes = dict(row)
    try:
        notes["key_points"] = json.loads(notes.get("key_points") or "[]")
    except (TypeError, ValueError):
        notes["key_points"] = []
    notes["insufficient_content"] = bool(notes.get("insufficient_content"))
    notes["edited"] = bool(notes.get("edited"))
    return notes


def save_lecture_notes(job_id: int, filename: str = None, lecture_date: str = None,
                       summary: str = None, key_points: list = None,
                       insufficient_content: bool = False, model: str = None,
                       error: str = None, db_path: Path = DB_PATH) -> bool:
    """Stores a generated set of notes. Returns False if it declined to write.

    DECLINES WHEN THE ROW HAS BEEN EDITED. A job can be re-run: the worker
    requeues anything left 'running' by a crashed process, and re-syncing a
    lecture is a reasonable thing for a user to do when an extraction looked
    wrong. If regeneration overwrote the row, a student who had spent ten
    minutes correcting a misheard term would lose that work to a button that
    says nothing about notes. The generated version is cheap to reproduce; the
    student's corrections are not, so the student's version wins.

    An `error` writes a row too, rather than leaving no row at all. "Notes
    could not be generated, here is why" is something the UI can show and the
    user can act on. A missing row is indistinguishable from a lecture that
    was synced before this feature existed."""
    conn = get_connection(db_path)
    existing = conn.execute(
        "SELECT edited FROM lecture_notes WHERE job_id = ?", (job_id,)
    ).fetchone()
    if existing is not None and existing["edited"]:
        conn.close()
        return False

    conn.execute(
        """INSERT INTO lecture_notes
               (job_id, filename, lecture_date, summary, key_points,
                insufficient_content, model, error, generated_at)
           VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
           ON CONFLICT(job_id) DO UPDATE SET
               filename = excluded.filename,
               lecture_date = excluded.lecture_date,
               summary = excluded.summary,
               key_points = excluded.key_points,
               insufficient_content = excluded.insufficient_content,
               model = excluded.model,
               error = excluded.error,
               generated_at = excluded.generated_at""",
        (job_id, filename, lecture_date, summary,
         json.dumps(key_points or []), 1 if insufficient_content else 0,
         model, error, datetime.now(timezone.utc).isoformat()),
    )
    conn.commit()
    conn.close()
    return True


def get_lecture_notes(job_id: int, db_path: Path = DB_PATH) -> dict:
    conn = get_connection(db_path)
    row = conn.execute(
        "SELECT * FROM lecture_notes WHERE job_id = ?", (job_id,)).fetchone()
    conn.close()
    return _notes_row_to_dict(row) if row else None


def list_lecture_notes(limit: int = 50, db_path: Path = DB_PATH, *, with_content: bool = False) -> list:
    conn = get_connection(db_path)
    where = ""
    if with_content:
        where = (" WHERE insufficient_content = 0 AND COALESCE(error, '') = '' "
                 "AND (TRIM(COALESCE(summary, '')) <> '' OR COALESCE(key_points, '[]') <> '[]')")
    rows = conn.execute(
        "SELECT * FROM lecture_notes" + where + " ORDER BY job_id DESC LIMIT ?", (limit,)
    ).fetchall()
    conn.close()
    return [_notes_row_to_dict(r) for r in rows]


def update_lecture_notes(job_id: int, summary: str = None,
                         key_points: list = None, db_path: Path = DB_PATH) -> bool:
    """Applies a student's edit and marks the row as theirs from then on.

    Only summary and key_points are writable. source_quote travels inside
    key_points and so can technically be edited too, which is deliberate: a
    quote Whisper got wrong is exactly the thing worth fixing, and locking it
    would make the evidence trail read as more authoritative than it is. What
    is NOT writable is generated_at, model or error, because those describe
    what the machine did and rewriting them would make the record dishonest.

    Returns False when there is nothing to update, matching update_task."""
    if summary is None and key_points is None:
        return False

    fields, values = [], []
    if summary is not None:
        fields.append("summary = ?")
        values.append(summary)
    if key_points is not None:
        fields.append("key_points = ?")
        values.append(json.dumps(key_points))
    fields += ["edited = 1", "edited_at = ?"]
    values += [datetime.now(timezone.utc).isoformat(), job_id]

    conn = get_connection(db_path)
    cur = conn.execute(
        f"UPDATE lecture_notes SET {', '.join(fields)} WHERE job_id = ?", values)
    conn.commit()
    changed = cur.rowcount > 0
    conn.close()
    return changed


# ---------------------------------------------------------------------
# Device state (what the robot should be showing right now)
#
# These back the pull-model sync: the browser and API write desired state
# here, and the robot reads it on its own schedule via GET /api/device/state.
# Nothing in here ever opens a connection TO the robot -- that's the whole
# point, since a device behind a school firewall or a home router's NAT
# cannot be connected to from outside.
# ---------------------------------------------------------------------

def _device_row(conn) -> sqlite3.Row:
    """Fetches the singleton row, creating it on first use. Every function
    below goes through this so no caller has to care whether the row exists
    yet -- there's no separate 'initialise the device' step to forget."""
    row = conn.execute("SELECT * FROM device_state WHERE id = 1").fetchone()
    if row is None:
        conn.execute(
            "INSERT INTO device_state (id, rev, updated_at) VALUES (1, 0, ?)",
            (datetime.now(timezone.utc).isoformat(),),
        )
        conn.commit()
        row = conn.execute("SELECT * FROM device_state WHERE id = 1").fetchone()
    return row


def get_device_state(db_path: Path = DB_PATH) -> dict:
    """Raw stored state. Callers that want the state the robot should
    actually render (eye mode resolved, timer counted down to *now*) want
    robot.desired_state() instead -- this is the storage layer only."""
    conn = get_connection(db_path)
    row = dict(_device_row(conn))
    conn.close()
    return row


def touch_device_seen(db_path: Path = DB_PATH) -> None:
    """Records that the device just polled.

    WHY THIS EXISTS. "Is the robot online?" used to be answered by the server
    making an outbound request to the device on the LAN. That worked while the
    backend ran on a laptop in the same house. Hosted, it cannot work at all
    and never will: the robot has a private address behind a home router,
    which is unreachable from anywhere else on the internet by design. The
    indicator would read "offline" permanently while sync was working
    perfectly -- worse than no indicator, because it actively misleads.

    Presence is now inferred from the thing we already observe: the device
    polls every few seconds, so a recent poll IS the evidence it's there. No
    extra request, no extra endpoint, and it works from any network.

    Deliberately NOT wrapped in _bump(): this writes a timestamp only and must
    never touch `rev`. Bumping rev here would tell the device its state had
    changed every time it asked whether its state had changed, so it would
    redraw a 466x466 screen on every poll, forever.
    """
    conn = get_connection(db_path)
    try:
        _device_row(conn)   # make sure row 1 exists before updating it
        conn.execute(
            "UPDATE device_state SET device_last_seen = ? WHERE id = 1",
            (datetime.now(timezone.utc).timestamp(),),
        )
        conn.commit()
    finally:
        conn.close()


# How recently the device must have polled to count as present. Three missed
# polls at the 5s interval, which tolerates one slow request or a brief WiFi
# blip without flickering, while still going dark quickly when it's genuinely
# switched off or out of range.
DEVICE_ONLINE_WINDOW_SECONDS = 20.0


def device_seen(db_path: Path = DB_PATH) -> dict:
    """{"online": bool, "last_seen": epoch|None, "seconds_ago": float|None}."""
    row = _device_row(get_connection(db_path))
    last = row["device_last_seen"] if "device_last_seen" in row.keys() else None
    if last is None:
        return {"online": False, "last_seen": None, "seconds_ago": None}
    ago = datetime.now(timezone.utc).timestamp() - float(last)
    return {
        "online": ago <= DEVICE_ONLINE_WINDOW_SECONDS,
        "last_seen": float(last),
        "seconds_ago": ago,
    }


def _bump(conn, **fields) -> int:
    """Applies field updates and increments rev in one transaction.

    rev must move whenever anything the device cares about changes -- if a
    write ever forgets to bump it, the device will keep believing its cached
    copy is current and the change will appear to have silently done nothing.
    Funnelling every write through here is what stops that from being
    possible, rather than trusting each call site to remember."""
    _device_row(conn)  # ensure the row exists before UPDATE
    sets = ", ".join(f"{k} = ?" for k in fields)
    params = list(fields.values())
    conn.execute(
        f"UPDATE device_state SET {sets}{', ' if sets else ''}"
        "rev = rev + 1, updated_at = ? WHERE id = 1",
        params + [datetime.now(timezone.utc).isoformat()],
    )
    conn.commit()
    return conn.execute("SELECT rev FROM device_state WHERE id = 1").fetchone()[0]


# How far the stored deadline may drift from what the browser reports before
# we treat it as a real change worth telling the device about. The browser
# re-sends the timer periodically to correct drift, and those corrections are
# sub-second; bumping rev for each one would wake the robot's radio and
# redraw a 466x466 canvas to move a countdown by nothing a human can see.
TIMER_DRIFT_TOLERANCE_SECONDS = 2.0


def set_device_timer(remaining_seconds: int, total_seconds: int,
                     label: str = "FOCUS", db_path: Path = DB_PATH,
                     session_id: str = None, is_start: bool = True) -> int:
    """Points the robot's countdown at a deadline `remaining_seconds` away.

    TAKES REMAINING, NOT DURATION. The browser owns the real timer and
    re-sends its state periodically to keep the robot honest; if this
    computed the deadline from `total` it would silently restart the
    countdown on every one of those correction calls, and a 25-minute
    Pomodoro would never end. `total` is stored only so the device can draw
    the progress ring at the right fraction.

    Returns the current rev -- unchanged when the update was within
    TIMER_DRIFT_TOLERANCE_SECONDS of what we already had.
    """
    conn = get_connection(db_path)
    row = _device_row(conn)
    new_ends_at = datetime.now(timezone.utc).timestamp() + int(remaining_seconds)
    label = (label or "FOCUS")[:10]

    existing = row["timer_ends_at"]
    if not is_start:
        # A delayed correction must never resurrect a stopped session or
        # overwrite a newer one. Match and update in the same SQL statement.
        conn.execute(
            "UPDATE device_state SET timer_ends_at = ? WHERE id = 1 "
            "AND timer_session_id = ? AND timer_ends_at IS NOT NULL",
            (new_ends_at, session_id),
        )
        conn.commit()
        rev = _device_row(conn)["rev"]
        conn.close()
        return rev

    session_id = session_id or str(uuid.uuid4())
    unchanged = (
        existing is not None
        and row["timer_session_id"] == session_id
        and abs(existing - new_ends_at) <= TIMER_DRIFT_TOLERANCE_SECONDS
        and row["timer_total"] == int(total_seconds)
        and (row["timer_label"] or "FOCUS") == label
    )
    if unchanged:
        # Still write the corrected deadline (it IS very slightly better
        # information) but leave rev alone so the device doesn't redraw.
        conn.execute("UPDATE device_state SET timer_ends_at = ? WHERE id = 1",
                     (new_ends_at,))
        conn.commit()
        rev = row["rev"]
    else:
        rev = _bump(conn, timer_ends_at=new_ends_at,
                    timer_total=int(total_seconds), timer_label=label,
                    timer_session_id=session_id, timer_frozen_remaining=None)
    conn.close()
    return rev


def set_device_timer_pause(session_id: str, paused: bool, db_path: Path = DB_PATH) -> None:
    """Freeze or resume the matching timer with a single database update."""
    conn = get_connection(db_path)
    now = datetime.now(timezone.utc)
    try:
        _device_row(conn)
        if paused:
            conn.execute(
                "UPDATE device_state SET timer_frozen_remaining = timer_ends_at - ?, "
                "timer_ends_at = NULL, rev = rev + 1, updated_at = ? "
                "WHERE id = 1 AND timer_session_id = ? AND timer_ends_at > ?",
                (now.timestamp(), now.isoformat(), session_id, now.timestamp()),
            )
        else:
            conn.execute(
                "UPDATE device_state SET timer_ends_at = ? + timer_frozen_remaining, "
                "timer_frozen_remaining = NULL, rev = rev + 1, updated_at = ? "
                "WHERE id = 1 AND timer_session_id = ? AND timer_ends_at IS NULL "
                "AND timer_total IS NOT NULL AND timer_frozen_remaining > 0",
                (now.timestamp(), now.isoformat(), session_id),
            )
        conn.commit()
    finally:
        conn.close()


def stop_device_timer(db_path: Path = DB_PATH, session_id: str = None) -> int:
    """Clears the countdown and hands the screen back to the eyes."""
    conn = get_connection(db_path)
    _device_row(conn)
    now = datetime.now(timezone.utc)
    conn.execute(
        "UPDATE device_state SET timer_frozen_remaining = "
        "COALESCE(timer_frozen_remaining, MAX(0, timer_ends_at - ?)), "
        "timer_ends_at = NULL, timer_total = NULL, "
        "timer_label = NULL, rev = rev + 1, updated_at = ? "
        "WHERE id = 1 AND timer_total IS NOT NULL"
        + (" AND timer_session_id = ?" if session_id else ""),
        [now.timestamp(), now.isoformat()] + ([session_id] if session_id else []),
    )
    conn.commit()
    rev = _device_row(conn)["rev"]
    conn.close()
    return rev


def bump_device_rev(db_path: Path = DB_PATH) -> int:
    """Signals 'something the robot displays has changed' without changing
    the timer -- used after a task is added, ticked off, or deleted, since
    the eye mode is derived from the pending count rather than stored."""
    conn = get_connection(db_path)
    rev = _bump(conn)
    conn.close()
    return rev


# ---------------------------------------------------------------------
# Focus sessions (Pomodoro logging)
# ---------------------------------------------------------------------

def insert_focus_session(started_at: str, ended_at: str, planned_minutes: int,
                         actual_seconds: int, subject: str = None, task_id: int = None,
                         completed: bool = True, db_path: Path = DB_PATH,
                         timer_session_id: str = None) -> int:
    """Logs one finished work block. Called when a Pomodoro ends -- either
    because it ran out (completed=True) or because it was stopped early
    (completed=False). See the schema comment for why both the planned and
    actual duration are stored."""
    conn = get_connection(db_path)
    now = datetime.now(timezone.utc).isoformat()
    cur = conn.execute(
        """INSERT INTO focus_sessions
           (started_at, ended_at, planned_minutes, actual_seconds, subject, task_id, completed, created_at, timer_session_id)
           VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
           ON CONFLICT(timer_session_id) DO NOTHING""",
        (started_at, ended_at, planned_minutes, actual_seconds, subject, task_id,
         1 if completed else 0, now, timer_session_id),
    )
    conn.commit()
    session_id = (conn.execute("SELECT id FROM focus_sessions WHERE timer_session_id = ?",
                              (timer_session_id,)).fetchone()[0]
                  if timer_session_id else cur.lastrowid)
    conn.close()
    return session_id


def list_focus_sessions(limit: int = 200, db_path: Path = DB_PATH) -> list:
    conn = get_connection(db_path)
    rows = conn.execute(
        "SELECT * FROM focus_sessions ORDER BY started_at DESC LIMIT ?", (limit,)
    ).fetchall()
    conn.close()
    return [dict(r) for r in rows]


# ---------------------------------------------------------------------
# Journal
# ---------------------------------------------------------------------

def insert_journal_entry(subject: str = None, difficult: str = None, learned: str = None,
                         note: str = None, session_id: int = None, db_path: Path = DB_PATH) -> int:
    conn = get_connection(db_path)
    now = datetime.now(timezone.utc).isoformat()
    cur = conn.execute(
        """INSERT INTO journal_entries (session_id, subject, difficult, learned, note, created_at)
           VALUES (?, ?, ?, ?, ?, ?)""",
        (session_id, subject, difficult, learned, note, now),
    )
    conn.commit()
    entry_id = cur.lastrowid
    conn.close()
    return entry_id


def list_journal_entries(limit: int = 100, db_path: Path = DB_PATH) -> list:
    conn = get_connection(db_path)
    rows = conn.execute(
        "SELECT * FROM journal_entries ORDER BY created_at DESC LIMIT ?", (limit,)
    ).fetchall()
    conn.close()
    return [dict(r) for r in rows]


def delete_journal_entry(entry_id: int, db_path: Path = DB_PATH) -> bool:
    conn = get_connection(db_path)
    cur = conn.execute("DELETE FROM journal_entries WHERE id = ?", (entry_id,))
    conn.commit()
    conn.close()
    return cur.rowcount > 0


# ---------------------------------------------------------------------
# Exams
# ---------------------------------------------------------------------

def insert_exam(subject: str, title: str, exam_date: str, notes: str = None,
                db_path: Path = DB_PATH) -> int:
    conn = get_connection(db_path)
    now = datetime.now(timezone.utc).isoformat()
    cur = conn.execute(
        "INSERT INTO exams (subject, title, exam_date, notes, created_at) VALUES (?, ?, ?, ?, ?)",
        (subject, title, exam_date, notes, now),
    )
    conn.commit()
    exam_id = cur.lastrowid
    _bump(conn)
    conn.close()
    return exam_id


def list_exams(upcoming_only: bool = False, db_path: Path = DB_PATH) -> list:
    """Sorted soonest-first. `upcoming_only` filters out past exams using
    SQLite's own date() so the comparison happens in the same place the
    data lives, rather than pulling every row into Python to filter it."""
    conn = get_connection(db_path)
    query = "SELECT * FROM exams"
    if upcoming_only:
        query += " WHERE exam_date >= date('now')"
    query += " ORDER BY exam_date ASC"
    rows = conn.execute(query).fetchall()
    conn.close()
    return [dict(r) for r in rows]


def delete_exam(exam_id: int, db_path: Path = DB_PATH) -> bool:
    conn = get_connection(db_path)
    cur = conn.execute("DELETE FROM exams WHERE id = ?", (exam_id,))
    if cur.rowcount:
        _bump(conn)
    conn.commit()
    conn.close()
    return cur.rowcount > 0


# ---------------------------------------------------------------------
# Progress stats
# ---------------------------------------------------------------------

def _study_day_set(db_path: Path = DB_PATH) -> set:
    """The set of local calendar dates (YYYY-MM-DD) that have at least one
    focus session. Shared by both streak calculations."""
    conn = get_connection(db_path)
    rows = conn.execute("SELECT DISTINCT substr(started_at, 1, 10) AS d FROM focus_sessions").fetchall()
    conn.close()
    return {r["d"] for r in rows if r["d"]}


def study_streaks(db_path: Path = DB_PATH) -> dict:
    """Returns {"current": n, "longest": n} in days.

    Honest caveat worth knowing: session timestamps are stored in UTC, so
    a late-night session after ~6pm Bangladesh time (UTC+6) lands on the
    NEXT UTC calendar day and can look like two separate study days. For
    a personal single-timezone tool that's a minor skew, not a
    correctness disaster, but it's the reason a streak might occasionally
    read one higher than it feels. Fixing it properly means storing a
    local-date column at write time rather than deriving it here.
    """
    from datetime import date, timedelta

    days = _study_day_set(db_path)
    if not days:
        return {"current": 0, "longest": 0}

    sorted_days = sorted(date.fromisoformat(d) for d in days)

    longest = 1
    run = 1
    for i in range(1, len(sorted_days)):
        if (sorted_days[i] - sorted_days[i - 1]).days == 1:
            run += 1
            longest = max(longest, run)
        else:
            run = 1

    # Current streak counts back from today. Starting from yesterday is
    # deliberate: not having studied *yet today* shouldn't zero out a
    # streak you've been building, it should only break once a full day
    # passes with nothing logged.
    today = date.today()
    current = 0
    cursor = today if today in {date.fromisoformat(d) for d in days} else today - timedelta(days=1)
    day_objs = {date.fromisoformat(d) for d in days}
    while cursor in day_objs:
        current += 1
        cursor -= timedelta(days=1)

    return {"current": current, "longest": longest}


def progress_stats(db_path: Path = DB_PATH) -> dict:
    """Everything the Progress page needs, in one round trip."""
    conn = get_connection(db_path)

    total_seconds = conn.execute(
        "SELECT COALESCE(SUM(actual_seconds), 0) FROM focus_sessions"
    ).fetchone()[0]
    session_count = conn.execute("SELECT COUNT(*) FROM focus_sessions").fetchone()[0]
    tasks_done = conn.execute("SELECT COUNT(*) FROM tasks WHERE done = 1").fetchone()[0]
    tasks_total = conn.execute("SELECT COUNT(*) FROM tasks").fetchone()[0]

    # Last 14 days of study minutes, for the bar chart.
    daily = conn.execute(
        """SELECT substr(started_at, 1, 10) AS day,
                  SUM(actual_seconds) AS seconds,
                  COUNT(*) AS sessions
           FROM focus_sessions
           WHERE started_at >= datetime('now', '-14 days')
           GROUP BY day ORDER BY day ASC"""
    ).fetchall()

    by_subject = conn.execute(
        """SELECT COALESCE(NULLIF(subject, ''), 'Unlabelled') AS subject,
                  SUM(actual_seconds) AS seconds,
                  COUNT(*) AS sessions
           FROM focus_sessions
           GROUP BY subject ORDER BY seconds DESC"""
    ).fetchall()

    conn.close()

    return {
        "total_minutes": round(total_seconds / 60),
        "session_count": session_count,
        "tasks_done": tasks_done,
        "tasks_total": tasks_total,
        "streaks": study_streaks(db_path),
        "daily": [dict(r) for r in daily],
        "by_subject": [dict(r) for r in by_subject],
    }
