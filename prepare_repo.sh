#!/usr/bin/env bash
#
# Prepare this project for pushing to GitHub, safely.
#
#   cd ~/Documents/Subjects/Personal\ Project
#   ./prepare_repo.sh
#
# Initialises git if needed, stages everything, and then REFUSES TO COMMIT if
# anything secret is about to go in. That check is the whole point: a secret
# committed once stays in the git history even after the file is deleted, and
# it travels with every clone. Catching it before the first commit is easy;
# afterwards it means rewriting history or rotating every credential.

set -euo pipefail
cd "$(dirname "$0")"

echo "Preparing $(pwd)"
echo

if [[ ! -d .git ]]; then
  git init -q
  echo "  git repository initialised"
else
  echo "  git repository already exists"
fi

if [[ ! -f .gitignore ]]; then
  echo "  ERROR: no .gitignore. Refusing to continue." >&2
  exit 1
fi

git add -A

# ---- the safety check -------------------------------------------------
# Look at what is actually STAGED, not what exists on disk. A file being
# present is fine; a file being about to be committed is not.
STAGED=$(git diff --cached --name-only)

BAD=""
while IFS= read -r f; do
  [[ -z "$f" ]] && continue
  case "$f" in
    *.env|.env|*/.env)              BAD+="  $f  (API keys, password hash, database token)"$'\n' ;;
    *.db|*.sqlite|*.sqlite3|*.db.backup)
                                    BAD+="  $f  (your tasks and journal entries)"$'\n' ;;
    *.wav|*.mp3|*.flac)             BAD+="  $f  (lecture audio -- a real classroom)"$'\n' ;;
  esac
done <<< "$STAGED"

if [[ -n "$BAD" ]]; then
  echo
  echo "STOP. These would be committed and should not be:"
  echo
  echo "$BAD"
  echo "Unstaging everything so nothing is committed by accident."
  git reset -q
  echo "Fix .gitignore, then run this again."
  exit 1
fi

echo "  no secrets staged"
echo
echo "Files to be committed: $(echo "$STAGED" | grep -c . )"
echo

# One more explicit reassurance, because "trust the ignore file" is not the
# same as having looked.
if git diff --cached --name-only | grep -qi "env"; then
  echo "  note: filenames containing 'env' are staged -- check them:"
  git diff --cached --name-only | grep -i "env" | sed 's/^/    /'
  echo
fi

git commit -q -m "StudyBot: offline-first robot, hosted database, background transcription" || {
  echo "  nothing new to commit"
}

echo "Committed."
echo
echo "Next, on github.com: create a NEW PRIVATE repository, empty (no README,"
echo "no .gitignore, no licence -- this project already has them). Then run the"
echo "two commands GitHub shows you, which look like:"
echo
echo "    git remote add origin https://github.com/<you>/studybot.git"
echo "    git branch -M main"
echo "    git push -u origin main"
