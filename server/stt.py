"""Spracherkennung lokal. Standard: NVIDIA Parakeet TDT 0.6B v3 (int8) über onnx-asr,
Alternative: faster-whisper. Auswahl mit STT_ENGINE=parakeet|whisper."""

import logging
import os
import time
from pathlib import Path
from typing import Protocol

import numpy as np

log = logging.getLogger("sprachassistent.stt")

PARAKEET_MODEL = "nemo-parakeet-tdt-0.6b-v3"
PARAKEET_REPO = "istupakov/parakeet-tdt-0.6b-v3-onnx"   # ONNX-Export, Lizenz CC-BY-4.0 (NVIDIA)


class Transcriber(Protocol):
    def transcribe(self, pcm16: bytes) -> str:
        """PCM 16 Bit mono 16 kHz -> Text. Blockiert, also in einem Thread aufrufen."""
        ...


def _to_float(pcm16: bytes) -> np.ndarray:
    return np.frombuffer(pcm16, dtype=np.int16).astype(np.float32) / 32768.0


class WhisperTranscriber:
    def __init__(self, model_dir: Path) -> None:
        from faster_whisper import WhisperModel
        name = os.environ.get("WHISPER_MODEL", "small")
        t = time.monotonic()
        self._model = WhisperModel(
            name, device="cpu", compute_type="int8",
            cpu_threads=int(os.environ.get("STT_THREADS", "4")),
            download_root=str(model_dir / "whisper"),
        )
        log.info("Whisper %s geladen in %.1f s", name, time.monotonic() - t)

    def transcribe(self, pcm16: bytes) -> str:
        segments, _ = self._model.transcribe(
            _to_float(pcm16),
            language="de",
            beam_size=1,                  # schneller, für kurze Sätze ausreichend
            vad_filter=True,              # Stille am Anfang und Ende abschneiden
            condition_on_previous_text=False,
        )
        return " ".join(s.text.strip() for s in segments).strip()


class ParakeetTranscriber:
    def __init__(self, model_dir: Path) -> None:
        import onnx_asr
        import onnxruntime as ort
        path = model_dir / "parakeet"
        if not (path / "encoder-model.int8.onnx").exists():
            raise SystemExit(f"Parakeet fehlt in {path}. Erst ./download_models.sh ausführen.")
        opts = ort.SessionOptions()
        opts.intra_op_num_threads = int(os.environ.get("STT_THREADS", "4"))
        t = time.monotonic()
        self._model = onnx_asr.load_model(PARAKEET_MODEL, path, quantization="int8", sess_options=opts)
        log.info("Parakeet geladen in %.1f s", time.monotonic() - t)

    def transcribe(self, pcm16: bytes) -> str:
        audio = _to_float(pcm16)
        if np.sqrt(np.mean(audio ** 2)) < 0.003:      # praktisch Stille, Parakeet hat keinen VAD
            return ""
        return self._model.recognize(audio, sample_rate=16000).strip()


def create(model_dir: Path) -> Transcriber:
    if os.environ.get("STT_ENGINE", "parakeet") == "whisper":
        return WhisperTranscriber(model_dir)
    return ParakeetTranscriber(model_dir)
