"""
StudyBot Backend -- transcription dispatch
------------------------------------------
One function, `transcribe(path)`, behind which sits either local Whisper or
Groq's hosted Whisper depending on config.TRANSCRIBER.

WHY A DISPATCH LAYER RATHER THAN JUST CALLING ONE. The choice between them is
not settled and should not be hard to reverse. Local keeps classroom audio on
one machine; Groq is roughly fifteen times faster again and lets the backend
run on hardware too small to load a model at all. Which is right depends on a
conversation with a teacher that hasn't happened yet, and on where the backend
ends up living. Both of those can change after this is written, so switching
between them is one environment variable rather than an edit.

It also makes them comparable. Running the same lecture through both and
diffing the transcripts is the only honest way to find out whether the faster
option costs accuracy, and that's much easier when they're interchangeable.
"""
import math
import tempfile
import wave
from pathlib import Path

import config


class TranscriptionError(RuntimeError):
    """Raised when transcription fails for a reason worth showing the user."""


# ---------------------------------------------------------------------
# Local Whisper
# ---------------------------------------------------------------------

def _transcribe_local(path: str) -> str:
    # Imported lazily: whisper pulls in torch, which is slow to import and
    # unnecessary weight when TRANSCRIBER=groq. On a small cloud instance it
    # may not be installed at all, and this module still needs to work there.
    import sys
    sys.path.insert(0, str(Path(__file__).parent.parent / "Whisper"))
    import transcribe as whisper_transcribe

    return whisper_transcribe.transcribe(path)


# ---------------------------------------------------------------------
# Groq hosted Whisper
# ---------------------------------------------------------------------

def _split_for_upload(path: Path):
    """Cuts a WAV into pieces that each fit under the API's size limit.

    Yields (chunk_path, is_temporary). A file already small enough yields
    itself once, so short recordings cost nothing.

    WHY SPLITTING RATHER THAN COMPRESSING. The first version re-encoded to
    FLAC by shelling out to ffmpeg, which is lossless and produces a single
    request -- genuinely nicer, and unusable where it matters. Render's Python
    runtime has no ffmpeg, so a full-length lecture would have failed on the
    hosted backend with an error about a missing binary, which is a baffling
    thing to hit when you asked it to transcribe a file.

    The `wave` module is in the standard library and a 16kHz mono PCM file is
    trivially divisible: read N frames, write them with a fresh header. No
    dependency, no build step, and no ceiling on lecture length -- an hour
    splits into three pieces as happily as twenty minutes splits into one.

    The cost is a seam. A word straddling a boundary may be clipped, and the
    joined transcript loses a little context there. For pulling homework
    deadlines out of a lecture that is an acceptable trade: chunks are around
    ten minutes, so there are very few seams, and an assignment is unlikely to
    be announced across exactly one of them.
    """
    size = path.stat().st_size
    limit = config.GROQ_MAX_UPLOAD_BYTES
    if size <= limit:
        yield path, False
        return

    with wave.open(str(path), "rb") as src:
        params = src.getparams()
        frame_bytes = params.nchannels * params.sampwidth
        total_frames = params.nframes

        # 44 bytes of header per chunk, plus headroom, so a chunk sized right
        # at the limit doesn't tip over it once the header is added.
        frames_per_chunk = max(1, (limit - 4096) // frame_bytes)
        chunks = math.ceil(total_frames / frames_per_chunk)
        print(f"transcription: {path.name} is {size / 1e6:.1f}MB -- splitting "
              f"into {chunks} chunk(s) of ~{frames_per_chunk / params.framerate / 60:.0f} min",
              flush=True)

        for index in range(chunks):
            src.setpos(index * frames_per_chunk)
            frames = src.readframes(frames_per_chunk)
            tmp = Path(tempfile.gettempdir()) / f"{path.stem}.part{index}.wav"
            with wave.open(str(tmp), "wb") as out:
                out.setnchannels(params.nchannels)
                out.setsampwidth(params.sampwidth)
                out.setframerate(params.framerate)
                out.writeframes(frames)
            yield tmp, True


def _transcribe_groq(path: str) -> str:
    if not config.GROQ_API_KEY:
        raise TranscriptionError(
            "TRANSCRIBER=groq but GROQ_API_KEY isn't set in Backend/.env")

    try:
        from groq import Groq
    except ImportError:
        raise TranscriptionError("the groq package isn't installed (pip install groq)")

    client = Groq(api_key=config.GROQ_API_KEY)
    pieces = []

    for chunk, is_temp in _split_for_upload(Path(path)):
        try:
            with open(chunk, "rb") as fh:
                result = client.audio.transcriptions.create(
                    file=(chunk.name, fh.read()),
                    model=config.GROQ_WHISPER_MODEL,
                    response_format="text",
                )
        except Exception as e:  # noqa: BLE001
            # Surfaced rather than swallowed: the job record is the only place
            # a failure is visible, and "transcription failed" with no reason
            # is not something you can act on.
            raise TranscriptionError(
                f"Groq transcription failed: {type(e).__name__}: {e}")
        finally:
            # Only ever delete a temporary chunk, never the original
            # recording -- that one is the user's, and on a failed job it is
            # the only copy left.
            if is_temp:
                chunk.unlink(missing_ok=True)

        # response_format="text" returns a plain string on current SDKs, but
        # has returned an object with .text on others. Handle both rather than
        # break on a library upgrade.
        text = result if isinstance(result, str) else getattr(result, "text", "")
        pieces.append((text or "").strip())

    return " ".join(p for p in pieces if p).strip()


# ---------------------------------------------------------------------

def transcribe(path: str) -> str:
    """Transcribes an audio file using whichever backend is configured."""
    backend = config.TRANSCRIBER
    if backend == "groq":
        return _transcribe_groq(path)
    if backend == "local":
        return _transcribe_local(path)
    raise TranscriptionError(
        f"unknown TRANSCRIBER '{backend}' -- use 'local' or 'groq'")


def describe_backend() -> str:
    """Human-readable summary, for logs and the job UI."""
    if config.TRANSCRIBER == "groq":
        return f"Groq ({config.GROQ_WHISPER_MODEL})"
    return "local Whisper"
