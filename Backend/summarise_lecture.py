#!/usr/bin/env python3
"""
StudyBot -- lecture notes (summary + key points) from a transcript
------------------------------------------------------------------
Second consumer of the transcript that transcription.py already produces and
db.save_transcript() already stores. Reads the text, asks a model on Groq for
a short summary and a handful of key points, and stores them in lecture_notes.

WHY THIS IS A SEPARATE FILE FROM extract_tasks.py, despite calling the same
API with a similar shape. Two reasons, both practical:

  1. The prompts pull in opposite directions and must stay separately
     tunable. extract_tasks.py is tuned to extract as LITTLE as possible
     (rules 7 and 8 exist purely to suppress false positives, because a
     phantom task makes the robot look stressed for work that does not
     exist). Notes are tuned for coverage: missing a key point is the common
     failure, not inventing one. Merging them would mean every fix to one
     risks regressing the other.
  2. A failure here must not be a failure there. Assignments are the primary
     output of a lecture sync. Notes are a bonus. jobs.py runs this in its
     own try/except after the tasks are already committed, so a Groq outage
     during summarising loses the notes and nothing else.

THE HARD PART IS NOT THE CODE, IT IS TRUST.
Task extraction is *extractive*: every row carries a verbatim source_quote,
so a wrong task sits next to the evidence that contradicts it. Summarisation
is *abstractive* -- the model rewrites in its own words, and there is no
equivalent check. Two failure modes matter, in order of how much damage they
do:

  a) LAUNDERED MISHEARINGS. Whisper garbles domain terms ("enthalpy" comes
     back as "and Alpi", "the mole" as "the mall"). extract_tasks.py rule 5
     handles this by lowering confidence. A summariser does the opposite: it
     quietly repairs the garbled word into fluent, authoritative prose. A
     wrong task is annoying. A wrong fact in a revision note gets memorised
     before an exam, which is worse than having no notes at all.
  b) HELPFUL ADDITIONS. The model knows physics. Asked to summarise a physics
     lecture it will happily add correct-sounding context the teacher never
     said, which is indistinguishable from the lecture content once written
     down, and is exactly the wrong thing when the student is revising for
     THIS teacher's test.

Three defences, all in the prompt below:
  - every key point carries a verbatim source_quote, same contract as the
    task extractor, so any point can be checked against what was actually
    said (rule 2);
  - garbled terms are preserved as heard and marked low confidence rather
    than silently repaired (rule 5);
  - insufficient_content exists so a recording of a class settling down
    returns nothing instead of inventing structure (rule 7). Without an
    explicit escape hatch a summariser always produces something.

None of this makes the output correct. It makes the output CHECKABLE, which
is the most an abstractive step can honestly offer.

USAGE (the CLI exists to iterate on the prompt against a saved transcript,
without re-running transcription, which costs minutes per attempt):
    python summarise_lecture.py transcript.txt --lecture-date 2026-08-13
    python summarise_lecture.py transcript.txt --lecture-date 2026-08-13 --json
"""

import argparse
import json
import sys
from datetime import datetime
from pathlib import Path

import config

# Deliberately its own constant rather than importing MODEL from
# extract_tasks. Same model today, but the two jobs are different: extraction
# is instruction-following over a short answer, summarising is comprehension
# over the whole transcript, and summarising is the one that would benefit
# from a bigger model. Keeping the constants separate means trying that is a
# one-line change here and cannot affect the extractor.
MODEL = "openai/gpt-oss-20b"  # supports strict:true JSON Schema on Groq

# How many points to ask for. Not a hard cap the model can be trusted to obey
# (it is guidance in the prompt, not schema-enforced), but it sets the shape:
# a 40-minute lesson usually has 5 to 8 things worth remembering, and asking
# for 20 reliably produces filler.
MAX_KEY_POINTS = 8

NOTES_SCHEMA = {
    "type": "object",
    "properties": {
        "summary": {
            "type": "string",
            "description": "Two or three sentences on what this lecture covered. Empty string if insufficient_content is true.",
        },
        "key_points": {
            "type": "array",
            "items": {
                "type": "object",
                "properties": {
                    "point": {
                        "type": "string",
                        "description": "One idea, stated in a single short sentence, in the student's revision voice.",
                    },
                    "detail": {
                        "type": ["string", "null"],
                        "description": "One extra sentence of explanation if the teacher gave one, else null. Never add explanation the teacher did not give.",
                    },
                    "source_quote": {
                        "type": "string",
                        "description": "The exact sentence(s) from the transcript this point came from, copied verbatim. Required for every point.",
                    },
                    "confidence": {
                        "type": "string",
                        "enum": ["high", "medium", "low"],
                        "description": "How sure you are the transcript actually says this, given possible speech-to-text errors.",
                    },
                },
                "required": ["point", "detail", "source_quote", "confidence"],
                "additionalProperties": False,
            },
        },
        "insufficient_content": {
            "type": "boolean",
            "description": "true when the transcript has no teaching content worth noting. key_points must then be empty and summary an empty string.",
        },
    },
    "required": ["summary", "key_points", "insufficient_content"],
    "additionalProperties": False,
}


def build_system_prompt(lecture_date: str = None) -> str:
    when = ""
    if lecture_date:
        try:
            when = (" The lecture took place on "
                    f"{datetime.strptime(lecture_date, '%Y-%m-%d').strftime('%A, %d %B %Y')}.")
        except ValueError:
            when = ""

    return f"""You turn a classroom lecture transcript into short revision notes for the student who sat in that lesson.{when}

Produce a two or three sentence summary of what the lesson covered, and up to
{MAX_KEY_POINTS} key points: the things this student would want in front of them
a week later when revising.

Rules, follow these exactly:

1. Use ONLY what is in the transcript. Do not add background, context,
   corrections, worked examples, definitions or formulas that the teacher did
   not actually say. You may well know the subject better than the transcript
   shows, and that knowledge is not wanted here: the student is revising for
   this teacher's assessment of this lesson, so anything you add from your own
   knowledge is noise they cannot tell apart from what was taught.

2. Every key point MUST carry a source_quote copied verbatim from the
   transcript, exactly as it appears, that supports it. If you cannot find a
   supporting sentence, drop the point. The quote is what makes the note
   checkable, so a paraphrase in that field defeats the whole purpose.

3. Write each point as one short sentence stating one idea, in plain language
   the student can revise from. Not a heading, not a topic label. "Rate of
   reaction increases with temperature because particles collide more often"
   is a point. "Rates of reaction" is not.

4. Numbers, formulas, dates, names and units are copied EXACTLY as spoken.
   Never round, tidy, complete or correct one. If a figure sounds wrong to you,
   reproduce it as stated and set confidence to "low". A silently corrected
   number is indistinguishable from a taught one.

5. This transcript came from speech-to-text and WILL contain mishearings,
   especially of technical terms. When a word is clearly garbled, keep the
   point but write the term as it appears in the transcript, and set confidence
   to "low" so the student checks it. Do NOT guess what the teacher probably
   meant and write that instead. A repaired mishearing reads exactly like a
   correct note and cannot be caught later, which makes it more dangerous than
   an obviously garbled one.

6. Skip classroom management and admin: attendance, seating, noise, technology
   problems, small talk. Skip homework and deadlines too. Those are extracted
   separately and appear in the planner, and repeating them here just puts a
   second, editable copy of a deadline somewhere it can drift out of date.

7. If the transcript contains no actual teaching content, for example it is
   mostly silence, a class settling down, or a conversation about something
   else, set insufficient_content to true, return an empty key_points array
   and an empty summary. Returning nothing is a correct answer. Do not
   manufacture points to fill the space.

8. Set confidence honestly per point: "high" only when the transcript states it
   clearly and unambiguously, "medium" when the wording is loose or you had to
   join two sentences to get it, "low" when the audio was evidently garbled or
   you are unsure the teacher said this at all."""


def summarise_transcript(transcript_text: str, lecture_date: str = None) -> dict:
    """Returns a dict matching NOTES_SCHEMA.

    Raises ImportError if the groq package is missing and RuntimeError if no
    key is configured, mirroring extract_from_transcript. Real exceptions
    rather than sys.exit() because jobs.py calls this inside the worker
    thread, where sys.exit() would take the thread down and strand every job
    queued behind it. main() below is the only place either becomes a process
    exit.
    """
    try:
        from groq import Groq
    except ImportError:
        raise ImportError("The groq package isn't installed. Run: pip install -r requirements.txt")

    if not config.GROQ_API_KEY:
        raise RuntimeError(
            "GROQ_API_KEY isn't set. Get a free key at https://console.groq.com/keys, "
            "then put it in Backend/.env (see .env.example).")

    client = Groq(api_key=config.GROQ_API_KEY)
    response = client.chat.completions.create(
        model=MODEL,
        messages=[
            {"role": "system", "content": build_system_prompt(lecture_date)},
            {"role": "user", "content": transcript_text},
        ],
        response_format={
            "type": "json_schema",
            "json_schema": {
                "name": "lecture_notes",
                "strict": True,
                "schema": NOTES_SCHEMA,
            },
        },
        # Lower than the extractor's 0.2. Extraction has one right answer and a
        # little variation is harmless; here variation shows up as invented
        # phrasing, which is the exact failure mode rule 1 is fighting.
        temperature=0.1,
    )
    return json.loads(response.choices[0].message.content)


def _print_notes(notes: dict) -> None:
    if notes.get("insufficient_content"):
        print("No teaching content found in this transcript. Nothing to note.")
        return

    print(f"\nSummary\n-------\n{notes['summary']}\n")
    print(f"Key points ({len(notes['key_points'])})\n----------")
    for i, kp in enumerate(notes["key_points"], 1):
        print(f"{i}. [{kp['confidence']}] {kp['point']}")
        if kp.get("detail"):
            print(f"     {kp['detail']}")
        print(f"     quote: \"{kp['source_quote']}\"")

    low = [k for k in notes["key_points"] if k["confidence"] == "low"]
    if low:
        print(f"\n{len(low)} point(s) marked LOW confidence. Check these against "
              "the lecture before revising from them.")


def main():
    parser = argparse.ArgumentParser(
        description="Turn a lecture transcript into a summary and key points via Groq.")
    parser.add_argument("transcript_file", help="Path to a .txt transcript")
    parser.add_argument("--lecture-date", default=None,
                        help="YYYY-MM-DD, optional context for the model")
    parser.add_argument("--json", action="store_true",
                        help="Print raw JSON instead of formatted notes")
    args = parser.parse_args()

    path = Path(args.transcript_file)
    if not path.exists():
        sys.exit(f"Transcript file not found: {args.transcript_file}")
    text = path.read_text(encoding="utf-8").strip()
    if not text:
        sys.exit("Transcript file is empty, nothing to summarise.")

    print(f"Sending transcript ({len(text)} chars) to {MODEL}...")
    try:
        notes = summarise_transcript(text, args.lecture_date)
    except (ImportError, RuntimeError) as e:
        sys.exit(str(e))

    if args.json:
        print(json.dumps(notes, indent=2))
    else:
        _print_notes(notes)


if __name__ == "__main__":
    main()
