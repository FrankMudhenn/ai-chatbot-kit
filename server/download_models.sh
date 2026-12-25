#!/bin/sh
# Lädt die Modelle nach server/models (nicht eingecheckt).
# - Parakeet TDT 0.6B v3, int8, ONNX (CC-BY-4.0, NVIDIA; Export von istupakov), etwa 660 MB
# - Piper-Stimme für den Rückfall der Sprachausgabe
# Whisper (nur mit STT_ENGINE=whisper) lädt der Server beim ersten Start selbst.
set -e
cd "$(dirname "$0")"
VOICE="${PIPER_VOICE:-de_DE-thorsten-low}"
mkdir -p models/piper models/whisper models/parakeet
.venv/bin/python - <<'PY'
from huggingface_hub import snapshot_download
snapshot_download("istupakov/parakeet-tdt-0.6b-v3-onnx", local_dir="models/parakeet",
                  allow_patterns=["*.int8.onnx", "nemo128.onnx", "vocab.txt", "config.json"])
PY
.venv/bin/python -m piper.download_voices --download-dir models/piper "$VOICE"
