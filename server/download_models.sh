#!/bin/sh
# Lädt die Piper-Stimme. Das Whisper-Modell lädt der Server beim ersten Start selbst.
set -e
cd "$(dirname "$0")"
VOICE="${PIPER_VOICE:-de_DE-thorsten-low}"
mkdir -p models/piper models/whisper
.venv/bin/python -m piper.download_voices --download-dir models/piper "$VOICE"
