# Run StudyBot's backend automatically at login (no more `python app.py`)

This uses `launchd`, the same system macOS itself uses to start background
services. It runs the backend as a normal user process (not admin/root),
under your login only, exactly like running it in a terminal, just without
you having to open a terminal.

It changes nothing about the app itself: still local, still on your WiFi,
still the same SQLite database and the same privacy model. It just removes
the manual step.

## Install (one time)

```bash
cp "/Users/abrar/Documents/Subjects/Personal Project/Backend/com.abrar.studybot.plist" ~/Library/LaunchAgents/
launchctl load ~/Library/LaunchAgents/com.abrar.studybot.plist
```

Then open `http://localhost:5000` — it should just load, no terminal
needed. From now on it will also start automatically every time you log in,
you only run the two commands above once.

## Check it's actually running

```bash
launchctl list | grep studybot
```

A `0` in the first column means it's running cleanly. Anything else is a
crash exit code, check the log:

```bash
tail -n 50 "/Users/abrar/Documents/Subjects/Personal Project/Backend/studybot_server.err.log"
```

## Stop it

```bash
launchctl unload ~/Library/LaunchAgents/com.abrar.studybot.plist
```

Use this before running the app manually for debugging, otherwise the
manual run and the background one will fight over port 5000.

## After you edit app.py, config.py, or anything it imports

The running background process is still the old code until you restart it:

```bash
launchctl unload ~/Library/LaunchAgents/com.abrar.studybot.plist
launchctl load ~/Library/LaunchAgents/com.abrar.studybot.plist
```

## One known macOS gotcha

Port 5000 is also used by AirPlay Receiver on modern macOS. If
`localhost:5000` shows something that isn't StudyBot, that's almost
certainly what's happening. Either turn off AirPlay Receiver in System
Settings → General → AirDrop & Handoff, or change `FLASK_PORT` in
`Backend/.env` to something else, e.g. `5050`, and reload the service.

## Uninstall completely

```bash
launchctl unload ~/Library/LaunchAgents/com.abrar.studybot.plist
rm ~/Library/LaunchAgents/com.abrar.studybot.plist
```
