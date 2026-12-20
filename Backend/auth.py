"""
StudyBot Backend -- login
-------------------------
Single-user authentication. There is one person using this, so there is no
users table, no registration, no password reset flow -- one password hash in
.env and a signed session cookie.

WHY THIS EXISTS. Until now every route was open to anyone who could reach the
server, which was fine while that meant "this laptop". It stops being fine the
moment there is a public URL, because the app holds journal entries: what was
difficult, what was confusing, written honestly precisely because nobody else
was going to read it. Task lists leaking would be annoying. Reflections
leaking would be a different kind of thing entirely, and it is the reason
login lands before deployment rather than after.

DENY BY DEFAULT. is_public_path() is an allowlist, not a blocklist. Every new
route is protected the moment it is written, and making something public
requires deliberately naming it here. The reverse -- listing what to protect --
means every route added in a hurry is exposed until someone remembers, and
the failure is silent.

WHAT THIS DELIBERATELY DOES NOT DO. No rate limiting on login attempts. For a
single user on a URL nobody else knows, a slow brute force is not the
realistic threat, and a lockout would more likely lock out the only legitimate
user. Worth revisiting if this is ever shared.
"""
import hmac
import ipaddress

from flask import request, session
from werkzeug.security import check_password_hash, generate_password_hash

import config

SESSION_KEY = "authed"

# Paths reachable without logging in.
#
# The device endpoints are here because the robot authenticates with its own
# bearer secret instead (see _device_authorised in app.py) -- it has no
# browser, no cookie jar, and no way to complete a login form. They are not
# unprotected, just protected differently.
# EXACT paths, not a "/api/device/" prefix. The prefix version of this list
# looked tidier and was wrong: it also exempted /api/device/files, which
# despite its name is called by the BROWSER (the Lecture Sync page listing
# recordings) and carries no bearer token of its own. The prefix therefore
# left it completely unauthenticated -- an endpoint that reports the contents
# of the robot's SD card, reachable by anyone, on what is about to become a
# public URL.
#
# The lesson generalises: an allowlist entry should name what it exempts, not
# describe a shape that future routes might accidentally match.
PUBLIC_PATHS = frozenset((
    "/login",
    "/logout",
    "/healthz",
    "/api/device/state",    # authenticated by DEVICE_SECRET bearer token
    "/api/device/upload",   # authenticated by DEVICE_SECRET bearer token
    "/api/device/planner",
    "/api/device/timer/stop",
    "/api/device/timer/pause",
))

# Static assets are a genuine prefix -- there is no per-file list to keep, and
# nothing under it reads the database.
PUBLIC_PREFIXES = ("/static/",)


def best_hash_method() -> str:
    """Picks the strongest password hash this Python build can actually do.

    Werkzeug defaults to scrypt, which is the better choice -- it is
    deliberately memory-hard, so it resists GPU cracking far better than
    pbkdf2. But hashlib.scrypt only exists if Python was compiled against
    OpenSSL 1.1+, and plenty of builds (including the 3.9 in this project's
    venv) simply don't have it. Calling generate_password_hash() without
    checking crashes with a bare AttributeError deep inside werkzeug, which
    is a baffling thing to hit while setting a password.

    pbkdf2:sha256 is the fallback: universally available, and at werkzeug's
    default iteration count entirely adequate for a single-user app whose
    hash isn't in a leaked database somewhere.
    """
    import hashlib
    return "scrypt" if hasattr(hashlib, "scrypt") else "pbkdf2:sha256"


def hash_password(plain: str) -> str:
    return generate_password_hash(plain, method=best_hash_method())


def password_is_set() -> bool:
    return bool(config.AUTH_PASSWORD_HASH)


def check_password(plain: str) -> bool:
    if not password_is_set():
        return False
    return check_password_hash(config.AUTH_PASSWORD_HASH, plain)


def is_public_path(path: str) -> bool:
    return path in PUBLIC_PATHS or path.startswith(PUBLIC_PREFIXES)


def is_logged_in() -> bool:
    return session.get(SESSION_KEY) is True


def log_in() -> None:
    session[SESSION_KEY] = True
    session.permanent = True


def log_out() -> None:
    session.pop(SESSION_KEY, None)


def _client_ip() -> str:
    """Best-effort client address.

    X-Forwarded-For is trusted ONLY when TRUSTED_PROXY is set, because a
    client can send that header themselves. Trusting it unconditionally would
    let anyone claim to be 127.0.0.1 and walk straight through the
    no-password-set local exemption below -- turning a convenience into a
    hole. Render and similar hosts set it legitimately, hence the opt-in.
    """
    import os
    if os.environ.get("TRUSTED_PROXY") == "1":
        fwd = request.headers.get("X-Forwarded-For", "")
        if fwd:
            return fwd.split(",")[0].strip()
    return request.remote_addr or ""


# What counts as "the same building as the server".
#
# Spelled out explicitly rather than using ipaddress.is_private, which is
# wider than it sounds: Python treats anything not globally routable as
# private, including 100.64.0.0/10. That range is carrier-grade NAT, which
# real mobile networks hand out to real internet clients -- so a phone on
# mobile data would have counted as local and walked straight through the
# no-password exemption below. The documentation ranges (192.0.2.0/24 and
# friends) are likewise "private" to Python and are not a home network either.
#
# These are the actual RFC1918 home/office ranges, plus loopback and
# link-local, and nothing else.
_LOCAL_NETWORKS = tuple(ipaddress.ip_network(n) for n in (
    "127.0.0.0/8",      # loopback
    "10.0.0.0/8",       # RFC1918
    "172.16.0.0/12",    # RFC1918
    "192.168.0.0/16",   # RFC1918 -- this is the one your router uses
    "169.254.0.0/16",   # link-local
    "::1/128",          # IPv6 loopback
    "fc00::/7",         # IPv6 unique local
    "fe80::/10",        # IPv6 link-local
))


def request_is_local() -> bool:
    """True only for callers on the same private network as the server.

    This is what makes an unconfigured install usable without being open: with
    no password set, the app still works from your own machine and your own
    WiFi, but anything arriving from the public internet is refused rather
    than waved through. The alternatives were both bad -- defaulting to open
    means a forgotten password setting silently publishes a journal, and
    defaulting to fully closed locks you out of your own app with no way in.
    """
    try:
        ip = ipaddress.ip_address(_client_ip())
    except ValueError:
        return False
    return any(ip in net for net in _LOCAL_NETWORKS if ip.version == net.version)


def constant_time_equals(a: str, b: str) -> bool:
    return hmac.compare_digest(a or "", b or "")
