"""Spracherkennung lokal mit faster-whisper."""

import logging
import os
import time
from pathlib import Path

import numpy as np
from faster_whisper import WhisperModel

log = logging.getLogger("sprachassistent.stt")


class Transcriber:
    def __init__(self, model_dir: Path) -> None:
        name = os.environ.get("WHISPER_MODEL", "small")
        threads = int(os.environ.get("WHISPER_THREADS", "4"))
        t = time.monotonic()
        self._model = WhisperModel(
            name, device="cpu", compute_type="int8", cpu_threads=threads,
            download_root=str(model_dir),
        )
        log.info("Whisper %s geladen in %.1f s", name, time.monotonic() - t)

    def transcribe(self, pcm16: bytes) -> str:
        """PCM 16 Bit mono 16 kHz -> Text. Blockiert, also in einem Thread aufrufen."""
        audio = np.frombuffer(pcm16, dtype=np.int16).astype(np.float32) / 32768.0
        segments, _ = self._model.transcribe(
            audio,
            language="de",
            beam_size=1,                  # schneller, für kurze Sätze ausreichend
            vad_filter=True,              # Stille am Anfang und Ende abschneiden
            condition_on_previous_text=False,
        )
        return " ".join(s.text.strip() for s in segments).strip()
