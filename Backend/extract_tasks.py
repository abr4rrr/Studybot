#!/usr/bin/env python3
"""
StudyBot Phase 4 -- AI task extraction (Groq)
-------------------------------------------------
Reads a lecture transcript (produced by transcribe.py in Phase 3) and
asks an LLM on Groq's free API to pull out any assignments/deadlines
that were EXPLICITLY mentioned, then stores them in SQLite via db.py.

WHY GROQ INSTEAD OF THE CLAUDE API:
Groq's free tier costs nothing (no card, generous token limits) and is
fast, which matters more here than raw model reasoning power --
extracting "what did the teacher say is due and when" from a clean
transcript is a straightforward instruction-following task. This script
uses openai/gpt-oss-20b specifically because it's one of the few models
on Groq that supports strict JSON Schema mode (response_format with
strict: true) -- that GUARANTEES the output matches EXTRACTION_SCHEMA
below, rather than just "probably" matching it the way plain JSON mode
does. That removes a whole category of bugs (malformed JSON, missing
fields) without hand-written retry/validation logic.

WHAT STRICT MODE DOES *NOT* FIX: it guarantees valid JSON *shape*, not
correct JSON *content*. The model can still hallucinate a deadline that
was never said, or get "next Friday" wrong. Two things here push back
against that:
  1. The prompt explicitly forbids inventing anything not in the
     transcript and requires a verbatim source_quote for every item --
     if a row's due_date doesn't look supported by its own quote, that's
     your signal to distrust it.
  2. --lecture-date is required and gets converted to readable text
     ("Thursday, 30 July 2026") in the prompt, so the model isn't also
     silently guessing what day of the week the lecture happened on
     before it tries to resolve "next Friday".
Treat every due_date as a first draft to glance at against due_date_raw
and source_quote -- not ground truth, especially until you've seen how
gpt-oss-20b actually handles your real lecture transcripts (Whisper
mishearings included).

SETUP (one-time):
    pip install -r requirements.txt
    cp .env.example .env      # then edit .env and paste in your real GROQ_API_KEY
                               # (read by config.py -- see that file for details)

USAGE:
    python extract_tasks.py transcript.txt --lecture-date 2026-07-30 --source lecture_1.wav
    python extract_tasks.py transcript.txt --lecture-date 2026-07-30 --source lecture_1.wav --show

    # Typical full chain, using Phase 3's transcribe.py first:
    python ../Whisper/transcribe.py --device studybot.local --key studybot-secret-2026 \\
        --file lecture_1.wav --save transcript.txt
    python extract_tasks.py transcript.txt --lecture-date 2026-07-30 --source lecture_1.wav

    # Check what's stored afterwards:
    python view_tasks.py
"""

import argparse
import json
import os
import sys
from datetime import datetime
from pathlib import Path

import config
import db

MODEL = "openai/gpt-oss-20b"  # one of the few Groq models supporting strict:true JSON Schema (see console.groq.com/docs/structured-outputs)

EXTRACTION_SCHEMA = {
    "type": "object",
    "properties": {
        "assignments": {
            "type": "array",
            "items": {
                "type": "object",
                "properties": {
                    "subject": {
                        "type": "string",
                        "description": "The class/subject this was mentioned in, e.g. 'Physics'. Use 'Unknown' if genuinely unclear from context.",
                    },
                    "title": {
                        "type": "string",
                        "description": "Short description of the assignment/task, e.g. 'Chapter 4 problem set'",
                    },
                    "due_date": {
                        "type": ["string", "null"],
                        "description": "Resolved absolute date in YYYY-MM-DD format, or null if it can't be confidently resolved from the given lecture date",
                    },
                    "due_date_raw": {
                        "type": ["string", "null"],
                        "description": "The exact phrase used for the deadline, e.g. 'next Friday', or null if no deadline was stated at all",
                    },
                    "submission_format": {
                        "type": ["string", "null"],
                        "description": "How/where it should be submitted, if stated, e.g. 'upload PDF to ManageBac', else null",
                    },
                    "source_quote": {
                        "type": "string",
                        "description": "The exact sentence(s) from the transcript this was extracted from -- required for every item, verbatim",
                    },
                    "confidence": {
                        "type": "string",
                        "enum": ["high", "medium", "low"],
                        "description": "Your own confidence that this is a real assignment with a correctly resolved date",
                    },
                },
                "required": ["subject", "title", "due_date", "due_date_raw", "submission_format", "source_quote", "confidence"],
                "additionalProperties": False,
            },
        },
        "no_assignments_found": {
            "type": "boolean",
            "description": "true if the transcript genuinely contains no assignment/deadline mentions -- in that case assignments must be an empty array",
        },
    },
    "required": ["assignments", "no_assignments_found"],
    "additionalProperties": False,
}


def build_system_prompt(lecture_date: str) -> str:
    try:
        dt = datetime.strptime(lecture_date, "%Y-%m-%d")
        date_readable = dt.strftime("%A, %d %B %Y")
    except ValueError:
        sys.exit(f"--lecture-date must be YYYY-MM-DD, got: {lecture_date}")

    return f"""You extract assignments and deadlines from a classroom lecture transcript.

The lecture took place on {date_readable} ({lecture_date}). Resolve any relative
date the teacher mentions (e.g. "next Friday", "in two weeks", "by the end of the
month") into an absolute YYYY-MM-DD date relative to that lecture date.

DISAMBIGUATING "next <weekday>" (this is the single most common source of errors):
When a weekday is named WITHOUT the word "next" (e.g. "Friday", "this Friday"),
it means the closest upcoming occurrence of that weekday, even if that's tomorrow.
When the word "next" is used before a weekday (e.g. "next Friday"), it means the
occurrence of that weekday in the FOLLOWING calendar week -- i.e. skip the closest
upcoming one, even if that means the resolved date is 8-13 days away rather than
1-6 days away. A speaker who meant the very next occurrence would normally have
just said "Friday" or "tomorrow", not "next Friday" -- the word "next" is doing
real work and should not be treated as filler.
Example: if today is Thursday and the transcript says "next Friday", resolve to
the Friday 8 days from today, NOT tomorrow.
This convention is a widely-used default, not a certainty -- some speakers do mean
the imminent one. Because of that, treat any "next <weekday>" resolution as
inherently ambiguous: cap confidence at "medium" even if everything else about the
extraction is clear, and always preserve the exact phrase in due_date_raw so a
human can double-check your resolution against what they actually meant.

Rules -- follow these exactly:
1. Only extract assignments/tasks/deadlines that are EXPLICITLY mentioned in the
   transcript. Never invent, assume, or infer one that isn't actually stated.
2. Every extracted item MUST include a verbatim source_quote copied directly from
   the transcript that supports it. If you cannot find a supporting quote, do not
   include the item.
3. If a deadline is mentioned but you cannot confidently resolve it to a specific
   date, set due_date to null and still fill in due_date_raw with the phrase used
   -- do not guess a specific date you're not confident in.
4. If the transcript contains no assignment or deadline mentions at all, return
   an empty assignments array and set no_assignments_found to true. Do not force
   an extraction just to return something.
5. Transcripts come from Whisper speech-to-text and may contain mishearings or
   garbled words. If a plausible assignment mention is garbled beyond confident
   interpretation, set confidence to "low" rather than skip it, so a human can
   review it.
6. Apply the "next <weekday>" rule above, and cap confidence at "medium" for any
   item whose due_date was resolved from that specific pattern.
7. Extract ONLY work the student has to carry out of the lesson -- something they
   must do on their own time, or hand in. A teacher narrating what the class will
   do during the lesson itself is NOT an assignment. Openers like "today we are
   going to...", "in class we'll...", "let's now look at..." describe the lesson,
   not homework.
   This matters more than it might seem: by the time the student reads their task
   list, an in-class activity has already happened. Listing it adds a task they can
   never meaningfully complete, and every false task makes the whole list less
   trustworthy.
   Worked example -- "Hello, so today we are going to finish Physics exam 2 and
   please do the homework of Physics section 3 by third August." contains exactly
   ONE assignment: the Physics section 3 homework, due 3rd August. "Finish Physics
   exam 2" is the teacher describing the lesson and must NOT be extracted.
8. Treat a missing deadline AND missing submission method as a warning sign. Real
   homework is usually given with at least one of the two. An item with neither is
   more often a lesson activity that slipped through rule 7. Do not extract it at
   all unless the transcript clearly frames it as independent work; if you do
   extract it, set confidence to "low" so it gets reviewed."""


def extract_from_transcript(transcript_text: str, lecture_date: str) -> dict:
    """Raises ImportError if groq isn't installed, RuntimeError if no API
    key is configured -- both real exceptions rather than sys.exit(),
    since app.py (Flask) calls this function directly too, and sys.exit()
    inside a request handler would take the whole server down instead of
    just failing that one request. main() below is the only place that
    should turn either of these into a process exit."""
    try:
        from groq import Groq
    except ImportError:
        raise ImportError("The groq package isn't installed. Run: pip install -r requirements.txt")

    api_key = config.GROQ_API_KEY  # reads Backend/.env via config.py -- see that file
    if not api_key:
        raise RuntimeError(
            "GROQ_API_KEY isn't set. Get a free key at https://console.groq.com/keys, "
            "then put it in Backend/.env (see .env.example)."
        )

    client = Groq(api_key=api_key)

    response = client.chat.completions.create(
        model=MODEL,
        messages=[
            {"role": "system", "content": build_system_prompt(lecture_date)},
            {"role": "user", "content": transcript_text},
        ],
        response_format={
            "type": "json_schema",
            "json_schema": {
                "name": "lecture_assignments",
                "strict": True,
                "schema": EXTRACTION_SCHEMA,
            },
        },
        temperature=0.2,  # low but nonzero -- this is extraction, not creative writing; keep it literal
    )

    raw = response.choices[0].message.content
    return json.loads(raw)  # strict:true guarantees this matches EXTRACTION_SCHEMA -- no defensive parsing needed


def main():
    parser = argparse.ArgumentParser(description="Extract assignments/deadlines from a lecture transcript via Groq, store in SQLite.")
    parser.add_argument("transcript_file", help="Path to a .txt transcript (from transcribe.py)")
    parser.add_argument("--lecture-date", required=True, help="Date the lecture happened, YYYY-MM-DD -- used to resolve relative dates like 'next Friday'")
    parser.add_argument("--source", required=True, help="Originating filename for reference, e.g. lecture_1.wav")
    parser.add_argument("--show", action="store_true", help="Print every extracted item, not just the summary")
    args = parser.parse_args()

    path = Path(args.transcript_file)
    if not path.exists():
        sys.exit(f"Transcript file not found: {args.transcript_file}")
    transcript_text = path.read_text(encoding="utf-8").strip()
    if not transcript_text:
        sys.exit("Transcript file is empty -- nothing to extract.")

    print(f"Sending transcript ({len(transcript_text)} chars) to {MODEL}...")
    try:
        result = extract_from_transcript(transcript_text, args.lecture_date)
    except (ImportError, RuntimeError) as e:
        sys.exit(str(e))

    assignments = result["assignments"]
    if result["no_assignments_found"] or not assignments:
        print("No assignments/deadlines found in this transcript.")
        return

    stats = db.insert_tasks(assignments, lecture_source=args.source, lecture_date=args.lecture_date)
    print(f"Found {len(assignments)} item(s) -- stored {stats['inserted']} new, "
          f"updated {stats['updated']} existing row(s) with fresh extraction results.")

    low_conf = [a for a in assignments if a["confidence"] == "low"]
    if low_conf:
        print(f"\n{len(low_conf)} item(s) marked LOW confidence -- worth double-checking against the lecture:")
        for a in low_conf:
            print(f"  - {a['title']} (\"{a['due_date_raw']}\") -- quote: \"{a['source_quote']}\"")

    if args.show:
        print("\n--- All extracted items ---")
        for a in assignments:
            print(f"[{a['confidence']}] {a['subject']}: {a['title']}")
            print(f"    due: {a['due_date'] or '(unresolved)'}  (\"{a['due_date_raw']}\")")
            print(f"    format: {a['submission_format'] or '(not stated)'}")
            print(f"    quote: \"{a['source_quote']}\"")


if __name__ == "__main__":
    main()
