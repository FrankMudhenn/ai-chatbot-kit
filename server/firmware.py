"""Firmware-Updates über WLAN: Der Server hält je Board ein Image bereit (firmware/<board>.bin,
nicht im Repo) und bietet es Geräten dieses Boards an, die sich mit einer anderen Version melden.

Die Version steht im Image selbst (esp_app_desc_t direkt hinter dem ersten Segmentkopf),
deshalb braucht es keine eigene Versionsdatei.
"""

import logging
import struct
from pathlib import Path

log = logging.getLogger("sprachassistent.firmware")

APP_DESC_OFFSET = 24 + 8          # Image-Kopf + erster Segmentkopf
APP_DESC_MAGIC = 0xABCD5432


class Firmware:
    def __init__(self, path: Path) -> None:
        self.path = path
        self._mtime = None
        self._data = b""
        self._version = None

    def _load(self) -> None:
        try:
            mtime = self.path.stat().st_mtime
        except FileNotFoundError:
            self._mtime, self._data, self._version = None, b"", None
            return
        if mtime == self._mtime:
            return
        data = self.path.read_bytes()
        version = None
        if len(data) > APP_DESC_OFFSET + 48 and data[0] == 0xE9:
            magic = struct.unpack_from("<I", data, APP_DESC_OFFSET)[0]
            if magic == APP_DESC_MAGIC:
                raw = data[APP_DESC_OFFSET + 16:APP_DESC_OFFSET + 48]
                version = raw.split(b"\0", 1)[0].decode(errors="replace")
        if version is None:
            log.warning("%s ist kein gültiges ESP32-Image, Updates aus", self.path.name)
        else:
            log.info("Firmware %s bereit (%d Bytes)", version, len(data))
        self._mtime, self._data, self._version = mtime, data, version

    def version(self) -> str | None:
        self._load()
        return self._version

    def data(self) -> bytes:
        self._load()
        return self._data if self._version else b""
