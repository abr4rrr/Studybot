#!/usr/bin/env bash
#
# Stop the StudyBot LaunchAgent crash loop.
#
#   cd ~/Documents/Subjects/Personal\ Project
#   ./fix_autostart.sh
#
# ---------------------------------------------------------------------------
# WHAT IS ACTUALLY WRONG
#
# com.abrar.studybot has been failing at launch and being restarted by launchd
# immediately, forever, because the plist sets KeepAlive=true. The error is the
# same every time:
#
#   PermissionError: [Errno 1] Operation not permitted:
#     '.../Personal Project/Whisper/.venv/pyvenv.cfg'
#
# This is macOS TCC, not a file-permission bug. ~/Documents is a protected
# location, and a process launched by launchd does not inherit the Full Disk
# Access that Terminal has. The interpreter itself lives outside Documents (the
# venv's `python` is a symlink to the Command Line Tools build), so exec
# succeeds -- and then the very first thing Python does is open pyvenv.cfg
# inside Documents, which is denied. Hence a crash before a single line of
# app.py runs.
#
# ---------------------------------------------------------------------------
# WHY THE FIX IS "REMOVE IT", NOT "GRANT PERMISSION"
#
# Granting Full Disk Access would make it start. It should still be removed:
#
#   1. The backend is about to live on Render. The entire point of hosting is
#      that the laptop no longer has to be switched on for the robot to sync.
#      A machine-local autostart is redundant the moment that deploy lands.
#
#   2. Worse than redundant -- wrong. Both instances would talk to the SAME
#      Turso database, and both run the jobs.py worker. Claiming is atomic, so
#      they never double-process; but the local worker can win a job whose .wav
#      is sitting on Render's disk. It then fails to find the file and marks the
#      job `error`. A lecture that uploaded perfectly would show up broken, and
#      the cause would be a second server you forgot was running.
#
#   3. It launches `python app.py` -- the Flask development server. run.sh says
#      in its own comments that this is too slow for uploads. Autostart has been
#      running the configuration you explicitly decided not to use.
#
#   4. It points into Whisper/.venv, which after the move to Groq exists only
#      for history.
#
# Local development still works, deliberately and on purpose: `cd Backend &&
# ./run.sh`. Started by hand, visible in a terminal, stopped with Ctrl-C.
# ---------------------------------------------------------------------------

set -euo pipefail
cd "$(dirname "$0")"

LABEL="com.abrar.studybot"
AGENT_DIR="$HOME/Library/LaunchAgents"
PLIST="$AGENT_DIR/$LABEL.plist"
DISABLED_DIR="$AGENT_DIR/disabled"
ERR_LOG="Backend/studybot_server.err.log"
OUT_LOG="Backend/studybot_server.log"

echo "StudyBot autostart cleanup"
echo

# ---- 1. what is the current state -----------------------------------------
if launchctl list 2>/dev/null | grep -q "$LABEL"; then
  echo "  agent is loaded:"
  launchctl list | grep "$LABEL" | sed 's/^/    /'
else
  echo "  agent is not currently loaded"
fi

if [[ -f "$ERR_LOG" ]]; then
  echo "  error log: $(du -h "$ERR_LOG" | cut -f1), $(grep -c PermissionError "$ERR_LOG" || true) crashes recorded"
fi
echo

# ---- 2. stop it -----------------------------------------------------------
# `bootout` is the modern command; `unload` is kept as a fallback because the
# agent may have been loaded by the older command and older macOS versions do
# not have bootout at all. Both are allowed to fail without killing the script,
# since "it was already stopped" is a perfectly good outcome.
echo "Stopping the agent..."
launchctl bootout "gui/$(id -u)/$LABEL" 2>/dev/null \
  || launchctl unload "$PLIST" 2>/dev/null \
  || echo "  (nothing to stop)"

# ---- 3. make sure it cannot come back at login ----------------------------
# Moved, not deleted. If a local autostart is ever wanted again the file is
# right there, and the move is trivially reversible; a delete is not.
if [[ -f "$PLIST" ]]; then
  mkdir -p "$DISABLED_DIR"
  mv "$PLIST" "$DISABLED_DIR/$LABEL.plist.$(date +%Y%m%d)"
  echo "  plist moved out of LaunchAgents -> $DISABLED_DIR"
else
  echo "  no plist in $AGENT_DIR (already removed, or it was loaded from elsewhere)"
fi
echo

# ---- 4. reclaim the log ---------------------------------------------------
# Truncated in place rather than deleted, so anything still holding the file
# open keeps a valid descriptor instead of writing into an unlinked inode.
for f in "$ERR_LOG" "$OUT_LOG"; do
  if [[ -f "$f" ]]; then
    before=$(du -h "$f" | cut -f1)
    : > "$f"
    echo "  truncated $f ($before -> 0)"
  fi
done
echo

# ---- 5. verify, rather than assume ---------------------------------------
# The failure mode being fixed is "it restarts itself", so the only convincing
# check is that the log is still empty after enough time for several restarts.
echo "Verifying (waiting 12s -- long enough for launchd to have retried)..."
sleep 12

fail=0
if launchctl list 2>/dev/null | grep -q "$LABEL"; then
  echo "  STILL LOADED -- the agent is registered somewhere else. Check:"
  echo "    /Library/LaunchAgents  and  /Library/LaunchDaemons"
  fail=1
else
  echo "  not loaded"
fi

if [[ -f "$ERR_LOG" && -s "$ERR_LOG" ]]; then
  echo "  STILL CRASHING -- error log grew again:"
  tail -3 "$ERR_LOG" | sed 's/^/    /'
  fail=1
else
  echo "  error log still empty -- the crash loop has stopped"
fi

echo
if [[ $fail -eq 0 ]]; then
  echo "Done. Nothing starts automatically now."
  echo "For local development:  cd Backend && ./run.sh"
else
  echo "Not fully resolved -- see above."
  exit 1
fi
