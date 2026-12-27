"""The patcher's version: the date of the change (year.month.day), with a letter added for a second
change on the same day (2026.12.22b). Shown in the window's title, at the top of its log, and by --version."""

VERSION = "2026.12.27"

# The last version that changed how a patched game finds its sounds: audio_fallback.as, loader_patch.py, fmod_bank.py,
# fmod-overrides.json, or the sound steps in jackbox_patcher.py. Jackbox Doctor redoes that part of a game done by an
# older version, so set this to the new VERSION when a change touches any of those.
SOUNDS_CHANGED = "2026.12.23"
