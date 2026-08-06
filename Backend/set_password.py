#!/usr/bin/env python3
"""
Set (or change) the StudyBot login password.

    cd Backend
    python3 set_password.py

Writes AUTH_PASSWORD_HASH into .env -- the hash, never the password itself, so
that reading .env later (a backup, a screenshot, a repo pushed by accident)
still doesn't let anyone log in. Also generates SECRET_KEY if it's missing,
since a session cookie can't be signed without one.

Run this on the machine hosting the backend, then restart the server.
"""
import getpass
import re
import secrets
import sys
from pathlib import Path

import auth

ENV_PATH = Path(__file__).parent / ".env"
MIN_LENGTH = 8


def upsert_env(path: Path, key: str, value: str) -> None:
    """Replaces KEY=... in .env if present, appends it if not.

    Rewriting the whole file from a parsed dict would be simpler but would
    throw away comments and ordering -- and this .env has comments in it that
    are worth keeping. Line-level editing preserves everything else exactly.
    """
    lines = path.read_text(encoding="utf-8").splitlines() if path.exists() else []
    pattern = re.compile(rf"^{re.escape(key)}\s*=")
    for i, line in enumerate(lines):
        if pattern.match(line):
            lines[i] = f"{key}={value}"
            break
    else:
        if lines and lines[-1].strip():
            lines.append("")
        lines.append(f"{key}={value}")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def main() -> int:
    print("StudyBot -- set login password")
    print(f"Writing to {ENV_PATH}\n")

    # getpass, not input(): keeps the password off the screen and, more
    # usefully, out of your shell history file where it would otherwise sit
    # in plain text indefinitely.
    pw = getpass.getpass("New password: ")
    if len(pw) < MIN_LENGTH:
        print(f"Too short -- use at least {MIN_LENGTH} characters.", file=sys.stderr)
        return 1
    if pw != getpass.getpass("Confirm password: "):
        print("Passwords didn't match.", file=sys.stderr)
        return 1

    method = auth.best_hash_method()
    upsert_env(ENV_PATH, "AUTH_PASSWORD_HASH", auth.hash_password(pw))
    print(f"\n  AUTH_PASSWORD_HASH written using {method} "
          "(hash only -- the password itself isn't stored).")
    if method != "scrypt":
        print("  Note: this Python has no hashlib.scrypt, so pbkdf2 was used "
              "instead. Fine here; scrypt would be preferred on a newer build.")

    existing = ENV_PATH.read_text(encoding="utf-8") if ENV_PATH.exists() else ""
    if not re.search(r"^SECRET_KEY\s*=\s*\S", existing, re.M):
        upsert_env(ENV_PATH, "SECRET_KEY", secrets.token_urlsafe(32))
        print("  SECRET_KEY generated (signs your session cookie).")
    else:
        # Deliberately not regenerated: changing it would invalidate every
        # existing login, including on your phone, for no benefit.
        print("  SECRET_KEY already present, left alone.")

    print("\nRestart the server for this to take effect.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
