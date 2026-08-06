#!/usr/bin/env bash
#
# Start the StudyBot backend.
#
#   ./run.sh          production-ish server (gunicorn) -- use this normally
#   ./run.sh dev      Flask dev server, auto-reloads on code changes
#
# Exists because every command in this project needs the venv activated
# first, and forgetting produces confusing errors that look like missing
# software rather than a missing activation ("command not found: pip",
# "No module named 'werkzeug'"). This does it for you.

set -euo pipefail
cd "$(dirname "$0")"

VENV="../Whisper/.venv"

if [[ ! -d "$VENV" ]]; then
  echo "No virtualenv at $VENV -- create it first." >&2
  exit 1
fi

# shellcheck disable=SC1091
source "$VENV/bin/activate"

MODE="${1:-prod}"

# Port 5000 already taken?
#
# Almost always an older copy of this server still running in another
# terminal window. gunicorn's own message for this ("Address already in use",
# repeated five times, then "Can't connect") doesn't say what is holding the
# port or what to do about it, so say both.
PORT="${PORT:-5000}"

# -sTCP:LISTEN is essential, not a refinement.
#
# Without it, `lsof -ti :5000` matches EVERY socket involving port 5000 --
# including the browser's established *outgoing* connection to this very app.
# The first version of this check did exactly that and offered to kill a
# Google Chrome Helper process, which was not holding the port at all; it was
# simply a tab with the dashboard open. Only a process in LISTEN state can
# actually be the thing blocking the bind.
if HOLDER_PID=$(lsof -ti ":$PORT" -sTCP:LISTEN 2>/dev/null | head -1) && [[ -n "${HOLDER_PID:-}" ]]; then
  HOLDER_CMD=$(ps -p "$HOLDER_PID" -o comm= 2>/dev/null || echo "unknown")

  # Refuse to touch anything that isn't plausibly one of our own servers.
  # Killing the wrong process is far worse than making you sort it out by
  # hand, and a name check is cheap insurance against a mistake like the one
  # above.
  case "$HOLDER_CMD" in
    *python*|*gunicorn*|*Python*)
      echo "Port $PORT is held by PID $HOLDER_PID ($HOLDER_CMD) -- looks like an old StudyBot server."
      read -r -p "Stop it and continue? [y/N] " REPLY
      if [[ "${REPLY:-}" =~ ^[Yy]$ ]]; then
        kill "$HOLDER_PID"
        for _ in 1 2 3 4 5 6 7 8 9 10; do
          lsof -ti ":$PORT" -sTCP:LISTEN >/dev/null 2>&1 || break
          sleep 0.3
        done
        echo "Stopped."
      else
        echo "Leaving it alone. Nothing started."
        exit 1
      fi
      ;;
    *)
      echo "Port $PORT is held by PID $HOLDER_PID ($HOLDER_CMD)."
      echo "That doesn't look like a StudyBot server, so this script won't touch it."
      echo "Either stop it yourself, or run on another port:  PORT=5001 ./run.sh"
      exit 1
      ;;
  esac
fi

if [[ "$MODE" == "dev" ]]; then
  echo "Starting Flask dev server (auto-reload on)."
  echo "NOTE: single-process, and it struggles with the robot's large uploads."
  echo "Use ./run.sh (no argument) when testing recording uploads."
  exec python app.py
fi

if ! command -v gunicorn >/dev/null 2>&1; then
  echo "gunicorn isn't installed in the venv. Installing it now..."
  pip install gunicorn
fi

# --threads 4: the robot polls /api/device/state every 5 seconds AND uploads
#   recordings that take minutes. With a single thread the polls queue up
#   behind an upload and time out (HTTP -11 on the device).
# --timeout 600: a slow 29MB upload is normal here, not a hung worker.
#   gunicorn's default 30s would kill the worker mid-transfer.
# -w 1: one process, so the transcription worker thread and its job queue
#   live in a single predictable place.
echo "Starting gunicorn on http://0.0.0.0:$PORT"
exec gunicorn -w 1 --threads 4 --timeout 600 --access-logfile - \
     -b "0.0.0.0:$PORT" app:app
