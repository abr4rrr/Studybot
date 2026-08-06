#!/usr/bin/env python3
"""
StudyBot -- demo data seeder
-------------------------------
Populates a FRESH studybot.db with realistic, clearly fictional sample
data, so a public demo deployment isn't an empty shell when someone opens
the link. This is for the Render/public demo build ONLY.

Never run this against Backend/studybot.db on your own laptop -- that's
your real data. This script has no special protection against that
beyond this warning; it just writes to whatever db.py's DB_PATH resolves
to, same as the real app does. Keep it in a deploy copy of Backend, not
your working one, if that's not obvious enough.

Idempotent: if focus_sessions already has rows, it assumes seeding
already happened and does nothing. Safe to call on every boot, which is
the point -- Render's free tier disk isn't guaranteed to survive a
redeploy, so re-seeding on every startup is what keeps the demo populated
without needing a persistent disk at all.

Dates are computed relative to "now" at run time, not hardcoded, so the
demo still looks current whenever someone actually opens it.
"""
from datetime import datetime, timedelta, timezone

import db


def _iso_date(days_from_now: int) -> str:
    return (datetime.now(timezone.utc) + timedelta(days=days_from_now)).date().isoformat()


def _iso_dt(days_from_now: int, hour: int, minute: int = 0) -> str:
    d = datetime.now(timezone.utc) + timedelta(days=days_from_now)
    return d.replace(hour=hour, minute=minute, second=0, microsecond=0).isoformat()


# Each subject gets its own fictional "lecture" so lecture_source/lecture_date
# stay consistent per task instead of every task claiming to come from the
# same file. insert_tasks() applies one lecture_source/lecture_date to a
# whole batch, so tasks are grouped by subject and inserted per-group.
def _demo_tasks_by_subject() -> dict:
    return {
        "Biology": (
            "demo_biology_lecture.wav", _iso_date(-1),
            [
                dict(subject="Biology",
                     title="Paragraph comparing glycolysis and the electron transport chain",
                     due_date=_iso_date(3), due_date_raw="this Thursday", submission_format=None,
                     source_quote="for actual homework, I want you to write a short paragraph, maybe six to "
                                  "eight sentences, comparing glycolysis and the electron transport chain in "
                                  "terms of how much ATP each one produces and why",
                     confidence="high"),
                dict(subject="Biology",
                     title="Read chapter 12: anaerobic respiration and fermentation",
                     due_date=_iso_date(1), due_date_raw="before Tuesday", submission_format=None,
                     source_quote="please read chapter twelve, the section on anaerobic respiration and "
                                  "fermentation, before our next class on Tuesday",
                     confidence="high"),
            ],
        ),
        "Physics": (
            "demo_physics_lecture.wav", _iso_date(-4),
            [
                dict(subject="Physics", title="Section 3 homework problems",
                     due_date=_iso_date(5), due_date_raw="by next Monday",
                     submission_format="handwritten, submitted in class",
                     source_quote="please do the homework of Physics section 3 by next Monday",
                     confidence="high"),
            ],
        ),
        "Mathematics": (
            "demo_math_lecture.wav", _iso_date(-2),
            [
                dict(subject="Mathematics", title="Problem set 7, questions 1 through 12",
                     due_date=_iso_date(2), due_date_raw="Wednesday",
                     submission_format="PDF upload to ManageBac",
                     source_quote="problem set seven, questions one through twelve, uploaded as a PDF by "
                                  "Wednesday",
                     confidence="medium"),
            ],
        ),
        "English": (
            "demo_english_lecture.wav", _iso_date(-6),
            [
                dict(subject="English", title="First page of the personal essay draft",
                     due_date=_iso_date(-1), due_date_raw="yesterday", submission_format=None,
                     source_quote="bring a first draft of at least one page of your personal essay",
                     confidence="high"),
            ],
        ),
    }


def seed() -> None:
    if db.list_focus_sessions(limit=1):
        print("seed_demo_data: focus_sessions already has rows, skipping (already seeded).")
        return

    # ---- Tasks, grouped and inserted per fictional lecture. ----
    total_inserted = 0
    for subject, (lecture_source, lecture_date, subject_tasks) in _demo_tasks_by_subject().items():
        stats = db.insert_tasks(subject_tasks, lecture_source=lecture_source, lecture_date=lecture_date)
        total_inserted += stats["inserted"]

    # The finished essay task is marked done, so the demo shows both states
    # and the pending count isn't maximally stressed by default.
    for t in db.list_tasks():
        if "personal essay" in t["title"]:
            db.mark_done(t["id"], True)

    # ---- Focus sessions: spread over the last 9 days, mostly completed,
    # a couple stopped early, two skipped days, so Progress shows a real
    # (imperfect) streak and chart rather than a suspiciously flawless one. ----
    subjects_cycle = ["Biology", "Physics", "Mathematics", "English", "Biology", "Physics"]
    session_count = 0
    for i, day_offset in enumerate(range(-9, 0)):
        if day_offset in (-7, -3):
            continue
        planned = 25
        stopped_early = (i % 4 == 0)
        actual = 9 * 60 if stopped_early else planned * 60
        started = _iso_dt(day_offset, hour=16 + (i % 3))
        ended = _iso_dt(day_offset, hour=16 + (i % 3), minute=(actual // 60))
        db.insert_focus_session(
            started_at=started, ended_at=ended, planned_minutes=planned, actual_seconds=actual,
            subject=subjects_cycle[i % len(subjects_cycle)], completed=(not stopped_early),
        )
        session_count += 1

    # ---- Journal entries: a few reflective notes, matching the app's
    # three prompts. ----
    db.insert_journal_entry(
        subject="Biology",
        difficult="Keeping the three stages of respiration straight, especially where each one physically "
                  "happens in the cell.",
        learned="Glycolysis doesn't need the mitochondria at all, that's what I kept getting wrong.",
        note="Worth re-drawing the diagram from memory tomorrow before it fades.",
    )
    db.insert_journal_entry(
        subject="Physics",
        difficult="The section 3 problems on momentum conservation took much longer than the 25 minutes I "
                  "planned.",
        learned="Drawing the before/after diagram first saves time overall, even though it feels slower to "
                "start.",
        note=None,
    )
    db.insert_journal_entry(
        subject="Mathematics",
        difficult=None,
        learned="Problem set 7 clicked faster once I stopped trying to do it in my head.",
        note="Ask about question 9 tomorrow, not fully sure the method generalises.",
    )

    # ---- Exams: a couple upcoming, so the Planner's exam view isn't empty. ----
    db.insert_exam("Physics", "Unit test: momentum and energy", _iso_date(12),
                    notes="Covers chapters 6-8, mostly problem-solving.")
    db.insert_exam("Mathematics", "Term exam", _iso_date(20),
                    notes="Cumulative, includes everything since the last term exam.")

    print(f"seed_demo_data: inserted {total_inserted} tasks, {session_count} focus sessions, "
          f"3 journal entries, 2 exams.")


if __name__ == "__main__":
    seed()
