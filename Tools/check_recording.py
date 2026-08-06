#!/usr/bin/env python3
"""
check_recording.py -- is this WAV actually audio, or is it zeros?

WHY THIS EXISTS
---------------
A misconfigured I2S audio codec does not raise an error. It writes a
perfectly valid WAV file of the correct length, containing silence. Every
downstream step then behaves "correctly": the file transfers fine, Whisper
runs without complaint and returns an empty transcript, and the extractor
honestly reports that no assignments were mentioned.

The result is a pipeline that looks like it works and produces nothing,
with no error anywhere to point at the real cause. That is the single most
likely way Phase 3 fails, so it gets its own check before anything
downstream is blamed.

USAGE
-----
    python3 check_recording.py lecture_1.wav
    python3 check_recording.py *.wav

Exit code 0 if the file looks like real audio, 1 if it doesn't.
"""

import struct
import sys
import wave
from pathlib import Path

# ---- thresholds -------------------------------------------------------
# For 16-bit audio, full scale is 32767. Speech recorded at a sensible
# level on a MEMS mic typically lands somewhere around RMS 300-3000.
#
# These are deliberately loose. The goal is to separate "the mic works"
# from "the mic is dead", not to judge recording quality.
RMS_DEAD = 15          # below this, effectively silence
RMS_VERY_QUIET = 80    # works, but you would struggle to transcribe it
PEAK_CLIPPING = 32000  # at/near full scale -- distorted


def analyse(path: Path) -> dict:
    with wave.open(str(path), "rb") as w:
        channels = w.getnchannels()
        width = w.getsampwidth()
        rate = w.getframerate()
        frames = w.getnframes()
        raw = w.readframes(frames)

    duration = frames / rate if rate else 0

    if width != 2:
        return {"error": f"expected 16-bit samples, got {width * 8}-bit",
                "channels": channels, "rate": rate, "duration": duration}

    count = len(raw) // 2
    samples = struct.unpack("<%dh" % count, raw[: count * 2]) if count else ()

    if not samples:
        return {"error": "file contains no sample data",
                "channels": channels, "rate": rate, "duration": duration}

    peak = max(max(samples), -min(samples))
    # Mean square computed in a plain loop rather than with numpy so this
    # script has zero dependencies and can run anywhere, including on a
    # machine where the venv is broken (which has happened on this project).
    total = 0
    zeros = 0
    for s in samples:
        total += s * s
        if s == 0:
            zeros += 1
    rms = (total / len(samples)) ** 0.5

    return {
        "channels": channels, "rate": rate, "duration": duration,
        "samples": len(samples), "peak": peak, "rms": rms,
        "zero_pct": zeros * 100.0 / len(samples),
        "size_bytes": path.stat().st_size,
    }


def verdict(a: dict) -> tuple:
    """Returns (ok, headline, advice)."""
    if "error" in a:
        return False, "UNREADABLE", a["error"]

    if a["peak"] == 0:
        return False, "SILENT -- all samples are exactly zero", (
            "The recording path ran but captured nothing. This is a codec or "
            "wiring problem, not a Whisper problem.\n"
            "  - Check the ES7210 register init actually ran (watch the serial log at boot)\n"
            "  - Check the mic is enabled and not muted in the codec config\n"
            "  - Check the I2S pin assignment matches the board\n"
            "  - Confirm audio_hardware_ready is true in GET /status"
        )

    if a["rms"] < RMS_DEAD:
        return False, f"EFFECTIVELY SILENT (RMS {a['rms']:.1f})", (
            "There is signal, but far below speech level -- most likely noise "
            "floor only. Same checks as a fully silent file, plus mic gain."
        )

    if a["rms"] < RMS_VERY_QUIET:
        return True, f"VERY QUIET (RMS {a['rms']:.1f})", (
            "Real audio, but weak. Whisper may transcribe poorly. Try speaking "
            "closer, or raising the codec's mic gain."
        )

    if a["peak"] >= PEAK_CLIPPING:
        return True, f"LOUD, POSSIBLY CLIPPING (peak {a['peak']})", (
            "Real audio, but hitting full scale. Distortion hurts transcription "
            "accuracy -- consider lowering gain."
        )

    return True, f"LOOKS LIKE REAL AUDIO (RMS {a['rms']:.1f})", (
        "Signal level is in the normal range for speech. If Whisper still "
        "returns nothing, the problem is downstream, not the microphone."
    )


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 1

    all_ok = True
    for name in args:
        path = Path(name)
        print("=" * 62)
        print(path.name)
        print("=" * 62)

        if not path.exists():
            print("  file not found\n")
            all_ok = False
            continue

        try:
            a = analyse(path)
        except wave.Error as e:
            print(f"  not a readable WAV: {e}\n")
            all_ok = False
            continue

        print(f"  size          {a['size_bytes'] / 1024:.0f} KB")
        print(f"  format        {a['rate']} Hz, {a['channels']} ch")
        print(f"  duration      {a['duration']:.1f} s")
        if "error" not in a:
            print(f"  peak          {a['peak']}  ({a['peak'] / 327.67:.1f}% of full scale)")
            print(f"  RMS           {a['rms']:.1f}")
            print(f"  exact zeros   {a['zero_pct']:.1f}% of samples")

        # Whisper wants 16 kHz mono. The firmware already records that, so
        # a mismatch here means something changed and is worth flagging.
        if a.get("rate") and a["rate"] != 16000:
            print(f"  NOTE: {a['rate']} Hz, expected 16000 for Whisper")
        if a.get("channels") and a["channels"] != 1:
            print(f"  NOTE: {a['channels']} channels, expected mono")

        ok, headline, advice = verdict(a)
        all_ok &= ok
        print()
        print(f"  {'PASS' if ok else 'FAIL'}: {headline}")
        for line in advice.split("\n"):
            print(f"    {line}")
        print()

    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
