#!/usr/bin/env python3
"""
StudyBot Phase 3 -- laptop-side sync + transcription
------------------------------------------------------
Pulls a recorded lecture WAV off the ESP32 over WiFi (via the new
GET /files and GET /files/<name> routes in the firmware) and runs
Whisper on it.

SETUP (one-time, on your laptop):
    pip install openai-whisper requests
    # ffmpeg must also be installed and on PATH:
    #   macOS:   brew install ffmpeg
    #   Windows: winget install ffmpeg   (or see ffmpeg.org)
    #   Linux:   sudo apt install ffmpeg

USAGE:
    # See what's recorded on the device right now
    python transcribe.py --device studybot.local --key studybot-secret-2026 --list

    # Pull a specific recording, transcribe it, and delete it off the
    # device once transcription succeeds
    python transcribe.py --device studybot.local --key studybot-secret-2026 \\
        --file lecture_1.wav --delete-after

    # Or just transcribe a local file (e.g. a phone voice memo, for
    # testing the Whisper pipeline itself without the device)
    python transcribe.py path/to/some_audio.wav
    python transcribe.py path/to/some_audio.wav --model small --save transcript.txt

NOTES:
    - "--device" accepts either the mDNS hostname (studybot.local) or a
      raw IP address (e.g. 192.168.1.42) -- IP is more reliable if mDNS
      isn't resolving on your network.
    - "--key" must match API_KEY in the .ino file. It's currently
      hardcoded there as "studybot-secret-2026" -- change both together
      once you move to a real secrets setup.
"""

import argparse
import sys
import threading
from pathlib import Path

DOWNLOAD_DIR = Path("./downloaded_lectures")


class DeviceRequestError(Exception):
    """
    Raised for any failure talking to the ESP32 (bad key, file missing,
    still recording, unreachable, etc).

    Deliberately a real exception rather than sys.exit(): this module
    started as a CLI-only script, but Phase 5's Flask app (app.py) now
    imports these functions directly to power /api/sync. sys.exit() raises
    SystemExit, which a web server has no good way to recover from -- one
    bad request (e.g. a stale API key) would take the whole server down for
    every other user, not just fail that one request. Raising this instead
    lets each caller decide what "failure" means for it: main() below
    catches it and exits the process (correct for a CLI), while app.py can
    catch it and return a JSON error for just that one request (correct for
    a server).

    status_code mirrors the HTTP status that caused it, when there is one
    (None for connection-level failures) -- callers can use it to pick an
    appropriate response code instead of guessing.
    """
    def __init__(self, message: str, status_code: int = None):
        super().__init__(message)
        self.status_code = status_code


# Loaded Whisper models, kept between calls.
#
# load_model() reads the weights off disk and builds the network every time it
# is called -- several seconds of work that produces an identical object each
# time. That was invisible when this ran once from the CLI, and became waste
# the moment the backend started processing a queue: six or seven lectures in
# an evening meant six or seven redundant loads, and it would scale with the
# model size exactly when you can least afford it (the 'small' and 'medium'
# models are far slower to load than 'base').
#
# Keyed by model size so switching models still works. The lock matters
# because the transcription worker is a thread: without it, two threads
# arriving together could both see an empty cache and both load the same
# model, briefly holding two copies of the weights in memory.
_MODEL_CACHE = {}
_MODEL_LOCK = threading.Lock()


def _get_model(model_size: str):
    import whisper
    with _MODEL_LOCK:
        if model_size not in _MODEL_CACHE:
            print(f"Loading Whisper model '{model_size}' (first run downloads "
                  f"it, can take a minute)...")
            _MODEL_CACHE[model_size] = whisper.load_model(model_size)
            print(f"Model '{model_size}' loaded and cached for reuse.")
        return _MODEL_CACHE[model_size]


def transcribe(audio_path: str, model_size: str = "base") -> str:
    """Load a Whisper model and transcribe the given audio file.
    Raises ImportError if whisper isn't installed, FileNotFoundError if
    audio_path doesn't exist -- both are standard exceptions on purpose,
    so this behaves like any other library function whether it's called
    from the CLI below or from app.py."""
    try:
        import whisper
    except ImportError:
        raise ImportError(
            "Whisper isn't installed. Run: pip install openai-whisper "
            "(and make sure ffmpeg is installed and on PATH)"
        )

    path = Path(audio_path)
    if not path.exists():
        raise FileNotFoundError(f"File not found: {audio_path}")

    model = _get_model(model_size)

    print(f"Transcribing {path.name}...")
    result = model.transcribe(str(path))

    return result["text"].strip()


def _base_url(esp32_host: str) -> str:
    # Accept a host the user already typed with a scheme, or a bare
    # hostname/IP (the common case: "studybot.local" or "192.168.1.42").
    if esp32_host.startswith("http://") or esp32_host.startswith("https://"):
        return esp32_host.rstrip("/")
    return f"http://{esp32_host}"


def list_device_files(esp32_host: str, api_key: str) -> list:
    """GET /files?key=... -> [{"name": "lecture_1.wav", "size": 123456}, ...]"""
    import requests

    url = f"{_base_url(esp32_host)}/files"
    try:
        r = requests.get(url, params={"key": api_key}, timeout=10)
    except requests.RequestException as e:
        raise DeviceRequestError(f"Could not reach {esp32_host}: {e}")
    if r.status_code == 401:
        raise DeviceRequestError("Device rejected the API key -- check --key matches API_KEY in the .ino file.", 401)
    r.raise_for_status()
    return r.json()


def fetch_from_device(esp32_host: str, filename: str, api_key: str) -> str:
    """
    Downloads one recording via GET /files/<filename>?key=... and saves it
    into DOWNLOAD_DIR. Returns the local path as a string.
    """
    import requests

    url = f"{_base_url(esp32_host)}/files/{filename}"
    print(f"Downloading {filename} from {esp32_host}...")
    try:
        r = requests.get(url, params={"key": api_key}, timeout=60)
    except requests.RequestException as e:
        raise DeviceRequestError(f"Could not reach {esp32_host}: {e}")
    if r.status_code == 401:
        raise DeviceRequestError("Device rejected the API key -- check --key matches API_KEY in the .ino file.", 401)
    if r.status_code == 404:
        raise DeviceRequestError(f"Device has no file named {filename} -- run --list to see what's available.", 404)
    if r.status_code == 409:
        raise DeviceRequestError(f"{filename} is still being recorded -- stop recording on the device first.", 409)
    r.raise_for_status()

    DOWNLOAD_DIR.mkdir(exist_ok=True)
    local_path = DOWNLOAD_DIR / filename
    local_path.write_bytes(r.content)
    print(f"Saved to {local_path} ({len(r.content)} bytes)")
    return str(local_path)


def delete_from_device(esp32_host: str, filename: str, api_key: str) -> None:
    """DELETE /files/<filename>?key=... -- frees up SD card space. Failures
    here are deliberately non-fatal (just printed) even from the CLI --
    the file staying on the device is harmless, unlike a failed fetch."""
    import requests

    url = f"{_base_url(esp32_host)}/files/{filename}"
    try:
        r = requests.delete(url, params={"key": api_key}, timeout=10)
    except requests.RequestException as e:
        print(f"Warning: could not reach device to delete {filename}: {e}")
        return
    if r.status_code == 200:
        print(f"Deleted {filename} from the device.")
    else:
        print(f"Warning: could not delete {filename} from the device "
              f"(status {r.status_code}) -- it's still on the SD card, harmless "
              f"but worth clearing manually later.")


def main():
    parser = argparse.ArgumentParser(description="Sync + transcribe lecture recordings for StudyBot Phase 3.")
    parser.add_argument("audio_file", nargs="?", help="Path to a local WAV/MP3 file to transcribe (skip this if using --device)")
    parser.add_argument("--model", default="base", choices=["tiny", "base", "small", "medium", "large"],
                         help="Whisper model size (default: base -- good balance of speed/accuracy on a laptop CPU)")
    parser.add_argument("--save", help="Optional path to save the transcript as a .txt file")

    parser.add_argument("--device", help="StudyBot's hostname or IP, e.g. studybot.local or 192.168.1.42")
    parser.add_argument("--key", help="API key matching API_KEY in the .ino firmware")
    parser.add_argument("--list", action="store_true", help="List recordings on the device and exit")
    parser.add_argument("--file", help="Filename on the device to download, e.g. lecture_1.wav")
    parser.add_argument("--delete-after", action="store_true",
                         help="Delete the recording off the device once transcription succeeds")

    args = parser.parse_args()

    # Everything that can fail at runtime (device unreachable, bad key, missing
    # file, whisper not installed) now raises a real exception instead of
    # calling sys.exit() directly -- this is the one place in the CLI path
    # where turning that into an exit code + message is actually correct.
    try:
        if args.list:
            if not args.device or not args.key:
                sys.exit("--list requires --device and --key")
            files = list_device_files(args.device, args.key)
            if not files:
                print("No recordings on the device.")
            else:
                for f in files:
                    print(f"  {f['name']}  ({f['size']} bytes)")
            return

        if args.file:
            if not args.device or not args.key:
                sys.exit("--file requires --device and --key")
            audio_path = fetch_from_device(args.device, args.file, args.key)
        elif args.audio_file:
            audio_path = args.audio_file
        else:
            sys.exit("Provide a local audio file, or use --device/--key with --list or --file. See --help.")

        text = transcribe(audio_path, args.model)
    except (DeviceRequestError, ImportError, FileNotFoundError) as e:
        sys.exit(str(e))

    print("\n--- Transcript ---")
    print(text if text else "(empty -- model returned no text, check the audio has speech in it)")

    if args.save:
        Path(args.save).write_text(text, encoding="utf-8")
        print(f"\nSaved to {args.save}")

    if args.delete_after:
        if not (args.file and args.device and args.key):
            print("\n--delete-after was set but this wasn't a device download -- nothing to delete.")
        elif not text:
            print("\nTranscript was empty -- leaving the file on the device rather than deleting it.")
        else:
            delete_from_device(args.device, args.file, args.key)


if __name__ == "__main__":
    main()
