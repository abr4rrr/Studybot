"""
StudyBot Backend -- talks to the ESP32 over HTTP
----------------------------------------------------
Wraps the firmware's /status and /mode endpoints (see Studybot code.ino)
so the rest of the backend doesn't deal with hostnames, API keys, or raw
HTTP calls directly.

IMPORTANT DESIGN CHOICE: every function here catches its own network
errors and returns a {"ok": False, "error": ...} dict instead of raising.
The robot being unplugged, off WiFi, or mid-reboot should never take the
web app down or block a task being marked done -- it should just mean the
eyes don't update until the robot's reachable again. Task state in
SQLite is the source of truth; the robot is a best-effort display of it.

EYE MODE POLICY (deliberately simple -- read this before trusting it):
pending_count_to_mode() maps eye mode to a flat count of not-done tasks.
That treats a task due in three weeks exactly the same as one due
tomorrow, which isn't actually right -- a truer "stress level" would
weight by proximity to due_date, not raw count. This is a known MVP
simplification, not an oversight: guessing at better thresholds/weights
before you have real tasks and real usage to react to would just be
trading one arbitrary rule for a different arbitrary rule. Revisit this
once the task list has real data in it and the current mapping starts to
feel wrong in practice.
"""
import requests

import config


def pending_count_to_mode(pending: int) -> str:
    """0 -> calm, 1-2 -> awake, 3-4 -> angry, 5+ -> urgent.
    The existing 'relaxed' and 'sleepy' wire values stay compatible with
    uploaded firmware; the face renderers define their current appearance.
    See the module docstring for why this is count-based, not date-based."""
    if pending <= 0:
        return "relaxed"
    if pending <= 2:
        return "sleepy"
    if pending <= 4:
        return "angry"
    return "urgent"


def _base_url() -> str:
    return f"http://{config.STUDYBOT_HOST}"


def push_mode(mode: str, timeout: float = 5.0) -> dict:
    """POST /mode -- sets the robot's eye mode directly. Returns
    {"ok": True, "mode": ...} on success, {"ok": False, "error": ...}
    otherwise -- never raises, see module docstring."""
    try:
        r = requests.post(
            f"{_base_url()}/mode",
            json={"mode": mode, "key": config.STUDYBOT_API_KEY},
            timeout=timeout,
        )
    except requests.RequestException as e:
        return {"ok": False, "error": f"could not reach device: {e}"}

    if r.status_code == 200:
        return {"ok": True, "mode": mode}
    return {"ok": False, "error": f"device returned {r.status_code}: {r.text}"}


def get_status(timeout: float = 3.0) -> dict:
    """GET /status -- no key required, matches the firmware's read-only
    endpoint. Returns the device's JSON plus "ok": True, or
    {"ok": False, "error": ...} if it's unreachable."""
    try:
        r = requests.get(f"{_base_url()}/status", timeout=timeout)
        r.raise_for_status()
        data = r.json()
    except requests.RequestException as e:
        return {"ok": False, "error": f"could not reach device: {e}"}
    except ValueError as e:  # malformed JSON -- shouldn't happen, but don't crash on it
        return {"ok": False, "error": f"device returned invalid JSON: {e}"}

    data["ok"] = True
    return data


def push_timer(remaining_seconds: int, total_seconds: int, label: str = "FOCUS",
               timeout: float = 4.0) -> dict:
    """POST /timer -- takes over the robot's screen with a countdown ring.

    The firmware counts down on its own between calls, so this only needs
    to be sent at the start of a session and occasionally afterwards to
    correct drift. Sending it every second would be 1500 requests per
    Pomodoro and would make the display stutter whenever one was dropped.

    Same never-raises contract as the rest of this module: a robot that's
    off or unreachable must not break the timer running in the browser.
    """
    try:
        r = requests.post(
            f"{_base_url()}/timer",
            json={
                "remaining": int(remaining_seconds),
                "total": int(total_seconds),
                "label": label,
                "key": config.STUDYBOT_API_KEY,
            },
            timeout=timeout,
        )
    except requests.RequestException as e:
        return {"ok": False, "error": f"could not reach device: {e}"}

    if r.status_code == 200:
        return {"ok": True, "remaining": int(remaining_seconds), "total": int(total_seconds)}
    return {"ok": False, "error": f"device returned {r.status_code}: {r.text}"}


def stop_timer(timeout: float = 4.0) -> dict:
    """POST /timer/stop -- hands the screen back to the eyes."""
    try:
        r = requests.post(
            f"{_base_url()}/timer/stop",
            json={"key": config.STUDYBOT_API_KEY},
            timeout=timeout,
        )
    except requests.RequestException as e:
        return {"ok": False, "error": f"could not reach device: {e}"}

    if r.status_code == 200:
        return {"ok": True}
    return {"ok": False, "error": f"device returned {r.status_code}: {r.text}"}


def sync_eyes_to_pending_count(pending: int) -> dict:
    """Convenience used by app.py after any task change: compute the right
    mode for the current pending count and push it in one call."""
    mode = pending_count_to_mode(pending)
    return push_mode(mode)


# ---------------------------------------------------------------------
# PULL MODEL -- what replaces everything above, eventually
#
# Every function above this line opens a connection TO the robot. That only
# works while the backend and the robot are on the same network, which stops
# being true the moment either one moves: the backend to a cloud host, or
# the robot to school WiFi. Neither can be fixed by choosing a different
# host or a different port -- a device behind a NAT router simply has no
# address that the outside world can dial.
#
# So the direction inverts. The robot opens the connection (outbound HTTPS,
# which every network permits) and asks "what should I be showing?". The
# function below answers that question. Nothing here does any I/O -- it
# reads the database and returns a dict, which makes it trivially testable
# without a robot, a network, or a mock.
#
# The push functions above are deliberately left in place rather than
# deleted: they still work on your home network, they're what the current
# UI calls, and keeping both paths alive means the firmware migration can
# happen incrementally instead of as one flag-day change where nothing
# works until everything works.
# ---------------------------------------------------------------------

import math
from datetime import datetime, timezone

import db


def desired_state() -> dict:
    """The complete answer to 'what should the robot display right now?'.

    Shape returned to the device:
        {"mode": "urgent",
         "timer": {"active": true, "remaining": 1420, "total": 1500,
                   "label": "FOCUS"},
         "rev": 42,
         "server_time": 1754083200.0}

    `remaining` is recomputed from the stored deadline on every call, so it
    is correct no matter how long ago the timer was started or how long the
    device was offline in between. A device that reboots mid-Pomodoro polls
    once and picks the countdown back up at the right number.

    `server_time` is included so the firmware can measure round-trip delay
    and, later, correct its own clock drift -- the ESP32 has no RTC and its
    millis() counter starts from zero at every boot.
    """
    state = db.get_device_state()
    now = datetime.now(timezone.utc).timestamp()

    ends_at = state.get("timer_ends_at")
    if ends_at is None:
        timer = {"active": False, "session_id": state.get("timer_session_id")}
    else:
        remaining = ends_at - now
        if remaining <= 0:
            # The deadline passed while nobody was looking. Report it as
            # finished rather than as a negative countdown, but do NOT clear
            # the stored row here: this function is called from a GET and
            # must stay free of side effects, or two devices polling at once
            # would race each other. Whoever owns session completion clears
            # it explicitly via stop_device_timer().
            timer = {"active": False, "just_finished": True,
                     "session_id": state.get("timer_session_id")}
        else:
            timer = {
                "active": True,
                # ceil, not int(): with 0.4s left, int() says 0 and the
                # device would blank the last second of every session.
                "remaining": int(math.ceil(remaining)),
                "total": state.get("timer_total"),
                "label": state.get("timer_label") or "FOCUS",
                "session_id": state.get("timer_session_id"),
                "ends_at": ends_at,
            }

    return {
        "mode": pending_count_to_mode(db.pending_count()),
        "timer": timer,
        "rev": state.get("rev", 0),
        "server_time": now,
    }
