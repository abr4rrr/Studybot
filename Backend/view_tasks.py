#!/usr/bin/env python3
"""
StudyBot Phase 4 -- quick CLI to inspect the tasks database.

Not part of the extraction pipeline -- just a convenience for checking
what extract_tasks.py has stored, without needing a separate SQLite
browser tool. Phase 5's web app will eventually replace this with a
proper UI, reading through the same db.py functions.

USAGE:
    python view_tasks.py            # pending tasks only
    python view_tasks.py --all      # include tasks already marked done
"""

import argparse

import db


def main():
    parser = argparse.ArgumentParser(description="List tasks currently stored in studybot.db")
    parser.add_argument("--all", action="store_true", help="Include tasks already marked done")
    args = parser.parse_args()

    tasks = db.list_tasks(include_done=args.all)
    if not tasks:
        print("No tasks stored yet -- run extract_tasks.py on a transcript first.")
        return

    print(f"{len(tasks)} task(s):\n")
    for t in tasks:
        status = "[x]" if t["done"] else "[ ]"
        if t["due_date"]:
            due = t["due_date"]
        elif t["due_date_raw"]:
            due = f"(unresolved: {t['due_date_raw']})"
        else:
            due = "(no deadline stated)"

        print(f"{status} #{t['id']} [{t['subject']}] {t['title']} -- due {due} -- confidence: {t['confidence']}")
        print(f"      from {t['lecture_source']} ({t['lecture_date']})")

    pending = db.pending_count()
    print(f"\n{pending} pending task(s) -- this is the number Phase 5 will use to pick the robot's eye mode.")


if __name__ == "__main__":
    main()
