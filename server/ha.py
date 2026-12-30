"""Anbindung an Home Assistant: Licht schalten und Musik über Music Assistant.

Nur Geräte aus der Erlaubnisliste ha_allow.json (nicht im Repo, Vorlage ha_allow.example.json)
sind erreichbar, und nur mit den hier fest eingebauten Aktionen. Beliebige Aktionsaufrufe
gibt es nicht. Zugang über HA_URL und HA_TOKEN (langlebiger Token) aus der Umgebung.

Aktionen laut Doku von Home Assistant (geprüft am 2026-12-25):
- switch/light: turn_on, turn_off
- music_assistant.play_media: media_id, media_type, artist, enqueue, radio_mode, shuffle
- music_assistant.get_queue (Ziel entity_id, limit, offset) und get_library
  (config_entry_id, media_type, limit), beide nur lesend, Antwort über ?return_response
- weather.get_forecasts (Ziel entity_id, type daily/hourly), nur lesend
- media_player: media_play, media_pause, media_stop, media_next_track,
  media_previous_track, volume_set (volume_level 0..1)
"""

import json
import logging
import os
from pathlib import Path

import httpx2

log = logging.getLogger("sprachassistent.ha")

MEDIA_TYPES = ["track", "album", "artist", "playlist", "radio"]
ENQUEUE = {"sofort": "replace", "als_naechstes": "next", "anhaengen": "add"}
CONTROL = {
    "weiter": "media_play",
    "pause": "media_pause",
    "stopp": "media_stop",
    "naechster": "media_next_track",
    "vorheriger": "media_previous_track",
}
VOLUME_STEP = 0.1
# Musik beim Zuhören auf diesen Anteil absenken; 1 (Standard) = aus
DUCK_FACTOR = float(os.environ.get("DUCK_FACTOR", "1.0"))


class HomeAssistant:
    def __init__(self, allow_path: Path) -> None:
        cfg = json.loads(allow_path.read_text(encoding="utf-8"))
        self.lights: dict[str, str] = cfg.get("lichter", {})
        self.players: dict[str, str] = cfg.get("player", {})
        self.default_player: str = cfg.get("standard_player") or next(iter(self.players), "")
        self.weather: str = cfg.get("wetter", "")
        for eid in list(self.lights.values()):
            if eid.split(".")[0] not in ("switch", "light"):
                raise ValueError(f"Licht {eid}: nur switch.* oder light.* erlaubt")
        if self.weather and not self.weather.startswith("weather."):
            raise ValueError(f"Wetter {self.weather}: nur weather.* erlaubt")
        for eid in self.players.values():
            if not eid.startswith("media_player."):
                raise ValueError(f"Player {eid}: nur media_player.* erlaubt")
        self._ma_entry: str | None = None             # config_entry_id von Music Assistant
        self._ducked: dict[str, float] = {}           # Player -> Lautstärke vor dem Absenken
        self._client = httpx2.AsyncClient(
            base_url=os.environ["HA_URL"].rstrip("/"),
            headers={"Authorization": f"Bearer {os.environ['HA_TOKEN']}"},
            timeout=10.0,
        )
        log.info("Home Assistant: %d Lichter, %d Player", len(self.lights), len(self.players))

    # ---------- Werkzeuge für Claude ----------

    def default_for(self, device: str) -> str:
        """Standard-Player eines Geräts: der Player mit dem Namen des Geräts, sonst standard_player."""
        return device if device in self.players else self.default_player

    def tools(self, default: str | None = None) -> list[dict]:
        player_prop = {
            "type": "string",
            "enum": list(self.players),
            "description": f"Wo die Musik läuft. Ohne Angabe: {default or self.default_player}.",
        }
        tools = []
        if self.lights:
            tools.append({
                "name": "licht_schalten",
                "description": "Schaltet ein Licht im Haus ein oder aus.",
                "input_schema": {
                    "type": "object",
                    "properties": {
                        "licht": {"type": "string", "enum": list(self.lights)},
                        "an": {"type": "boolean", "description": "true = einschalten, false = ausschalten"},
                    },
                    "required": ["licht", "an"],
                },
                "eager_input_streaming": True,
            })
        if self.players:
            tools += [
                {
                    "name": "musik_abspielen",
                    "description": (
                        "Spielt Musik über Music Assistant: einen Titel, ein Album, einen Künstler, "
                        "eine Playlist oder einen Radiosender, gesucht nach Namen."
                    ),
                    "input_schema": {
                        "type": "object",
                        "properties": {
                            "suche": {"type": "string", "description": "Name des Titels, Albums, Künstlers, der Playlist oder des Senders"},
                            "typ": {"type": "string", "enum": MEDIA_TYPES, "description": "Art des Gesuchten, wenn klar"},
                            "kuenstler": {"type": "string", "description": "Künstler, um einen Titel oder ein Album einzugrenzen"},
                            "modus": {"type": "string", "enum": list(ENQUEUE), "description": "Standard: sofort"},
                            "zufall": {"type": "boolean", "description": "Zufällige Reihenfolge"},
                            "player": player_prop,
                        },
                        "required": ["suche"],
                    },
                    "eager_input_streaming": True,
                },
                {
                    "name": "musik_steuern",
                    "description": "Pause, weiter, Stopp, nächster oder vorheriger Titel.",
                    "input_schema": {
                        "type": "object",
                        "properties": {
                            "aktion": {"type": "string", "enum": list(CONTROL)},
                            "player": player_prop,
                        },
                        "required": ["aktion"],
                    },
                    "eager_input_streaming": True,
                },
                {
                    "name": "musik_lautstaerke",
                    "description": (
                        "Stellt die Lautstärke der Musik ein: auf einen Zielwert (prozent) oder relativ "
                        "lauter oder leiser (richtung, optional um wie viele Prozentpunkte). Rechne relative "
                        "Änderungen nicht selbst aus, sondern gib richtung und um an."
                    ),
                    "input_schema": {
                        "type": "object",
                        "properties": {
                            "prozent": {"type": "integer", "minimum": 0, "maximum": 100, "description": "Zielwert in Prozent"},
                            "richtung": {"type": "string", "enum": ["lauter", "leiser"]},
                            "um": {"type": "integer", "minimum": 1, "maximum": 100, "description": "Prozentpunkte für richtung, Standard 10"},
                            "player": player_prop,
                        },
                    },
                    "eager_input_streaming": True,
                },
            ]
        if self.players:
            tools += [
                {
                    "name": "musik_warteschlange",
                    "description": "Zeigt den laufenden Titel und die nächsten Titel in der Warteschlange eines Players.",
                    "input_schema": {"type": "object", "properties": {"player": player_prop}},
                    "eager_input_streaming": True,
                },
                {
                    "name": "playlists_auflisten",
                    "description": "Listet die Playlists in Music Assistant. Abspielen dann mit musik_abspielen und typ playlist.",
                    "input_schema": {"type": "object", "properties": {}},
                    "eager_input_streaming": True,
                },
            ]
        if self.weather:
            tools.append({
                "name": "wetter",
                "description": "Aktuelles Wetter vor Ort und Vorhersage für die nächsten Stunden und Tage.",
                "input_schema": {"type": "object", "properties": {}},
                "eager_input_streaming": True,
            })
        tools.append({
            "name": "geraete_status",
            "description": "Zeigt, welche Lichter an sind und was auf welchem Player läuft.",
            "input_schema": {"type": "object", "properties": {}},
            "eager_input_streaming": True,
        })
        return tools

    def handles(self, name: str) -> bool:
        return name in ("licht_schalten", "musik_abspielen", "musik_steuern", "musik_lautstaerke", "geraete_status",
                        "musik_warteschlange", "playlists_auflisten", "wetter")

    async def run_tool(self, name: str, args: object, default: str | None = None) -> tuple[str, bool]:
        """Führt ein Werkzeug aus. Liefert (Ergebnistext, is_error). Prüft die Eingabe selbst,
        weil eager_input_streaming die Prüfung durch die API abschaltet. default ist der
        Standard-Player des fragenden Geräts."""
        if not isinstance(args, dict):
            return "Ungültige Eingabe.", True
        if default and not args.get("player"):
            args = {**args, "player": default}
        try:
            if name == "licht_schalten":
                return await self._light(args)
            if name == "musik_abspielen":
                return await self._play(args)
            if name == "musik_steuern":
                return await self._control(args)
            if name == "musik_lautstaerke":
                return await self._volume(args)
            if name == "geraete_status":
                return await self._status()
            if name == "musik_warteschlange":
                return await self._queue(args)
            if name == "playlists_auflisten":
                return await self._playlists()
            if name == "wetter" and self.weather:
                return await self._weather()
        except httpx2.HTTPStatusError as e:
            log.warning("Home Assistant meldet %s bei %s", e.response.status_code, name)
            return f"Home Assistant meldet einen Fehler ({e.response.status_code}): {e.response.text[:200]}", True
        except httpx2.HTTPError as e:
            log.warning("Home Assistant nicht erreichbar: %s", type(e).__name__)
            return "Home Assistant ist gerade nicht erreichbar.", True
        return f"Unbekanntes Werkzeug {name}.", True

    # ---------- Musik beim Zuhören absenken ----------

    async def duck(self) -> None:
        """Laufende Musik leiser stellen, damit das Gerät die Frage und ihr Ende erkennt."""
        if DUCK_FACTOR >= 1.0:
            return
        for eid in self.players.values():
            if eid in self._ducked:
                continue
            try:
                st = await self._state(eid)
                vol = st.get("attributes", {}).get("volume_level")
                if st.get("state") != "playing" or not isinstance(vol, (int, float)) or vol <= 0:
                    continue
                self._ducked[eid] = vol
                await self._call("media_player", "volume_set",
                                 {"entity_id": eid, "volume_level": round(vol * DUCK_FACTOR, 2)})
                log.info("Musik auf %s leiser (%d -> %d %%)", eid, round(vol * 100), round(vol * DUCK_FACTOR * 100))
            except httpx2.HTTPError as e:
                log.warning("Absenken auf %s fehlgeschlagen: %s", eid, type(e).__name__)

    async def unduck(self) -> None:
        """Alte Lautstärke wiederherstellen (außer der Nutzer hat sie inzwischen selbst gesetzt)."""
        for eid, vol in list(self._ducked.items()):
            self._ducked.pop(eid, None)
            try:
                await self._call("media_player", "volume_set", {"entity_id": eid, "volume_level": vol})
                log.info("Musik auf %s wieder auf %d %%", eid, round(vol * 100))
            except httpx2.HTTPError as e:
                log.warning("Wiederherstellen auf %s fehlgeschlagen: %s", eid, type(e).__name__)

    # ---------- Umsetzung ----------

    def _player(self, args: dict) -> str | None:
        name = args.get("player") or self.default_player
        return self.players.get(name) if isinstance(name, str) else None

    async def _call(self, domain: str, service: str, data: dict) -> None:
        r = await self._client.post(f"/api/services/{domain}/{service}", json=data)
        r.raise_for_status()

    async def _call_response(self, domain: str, service: str, data: dict) -> dict:
        r = await self._client.post(f"/api/services/{domain}/{service}?return_response", json=data)
        r.raise_for_status()
        return r.json().get("service_response") or {}

    async def _music_assistant_entry(self) -> str | None:
        if self._ma_entry is None:
            r = await self._client.get("/api/config/config_entries/entry", params={"domain": "music_assistant"})
            r.raise_for_status()
            entries = [e for e in r.json() if e.get("domain") == "music_assistant"]
            self._ma_entry = entries[0]["entry_id"] if entries else None
        return self._ma_entry

    async def _state(self, entity_id: str) -> dict:
        r = await self._client.get(f"/api/states/{entity_id}")
        r.raise_for_status()
        return r.json()

    async def _light(self, args: dict) -> tuple[str, bool]:
        name, on = args.get("licht"), args.get("an")
        eid = self.lights.get(name) if isinstance(name, str) else None
        if not eid or not isinstance(on, bool):
            return f"Unbekanntes Licht. Erlaubt: {', '.join(self.lights)}.", True
        await self._call(eid.split(".")[0], "turn_on" if on else "turn_off", {"entity_id": eid})
        log.info("Licht %s %s", eid, "an" if on else "aus")
        return f"{name} ist {'an' if on else 'aus'}.", False

    async def _play(self, args: dict) -> tuple[str, bool]:
        query = args.get("suche")
        eid = self._player(args)
        if not isinstance(query, str) or not query.strip() or not eid:
            return "Suche oder Player fehlt oder ist unbekannt.", True
        data = {"entity_id": eid, "media_id": query.strip()[:200],
                "enqueue": ENQUEUE.get(args.get("modus"), "replace")}
        if args.get("typ") in MEDIA_TYPES:
            data["media_type"] = args["typ"]
        if isinstance(args.get("kuenstler"), str) and args["kuenstler"].strip():
            data["artist"] = args["kuenstler"].strip()[:200]
        if isinstance(args.get("zufall"), bool):
            data["shuffle"] = args["zufall"]
        await self._call("music_assistant", "play_media", data)
        log.info("Musik auf %s (%s)", eid, data.get("media_type", "ohne Typ"))
        return "Wiedergabe gestartet.", False

    async def _control(self, args: dict) -> tuple[str, bool]:
        service = CONTROL.get(args.get("aktion"))
        eid = self._player(args)
        if not service or not eid:
            return "Aktion oder Player unbekannt.", True
        await self._call("media_player", service, {"entity_id": eid})
        return "Erledigt.", False

    async def _volume(self, args: dict) -> tuple[str, bool]:
        eid = self._player(args)
        if not eid:
            return "Player unbekannt.", True
        pct, direction = args.get("prozent"), args.get("richtung")
        original = self._ducked.get(eid)              # gerade abgesenkt: vom Wert davor ausgehen
        if isinstance(pct, int) and not isinstance(pct, bool) and 0 <= pct <= 100:
            level = pct / 100
        elif direction in ("lauter", "leiser"):
            current = original if original is not None else (await self._state(eid)).get("attributes", {}).get("volume_level")
            if not isinstance(current, (int, float)):
                return "Die aktuelle Lautstärke ist unbekannt, nenn einen Wert in Prozent.", True
            step = args.get("um")
            step = step / 100 if isinstance(step, int) and not isinstance(step, bool) and 1 <= step <= 100 else VOLUME_STEP
            level = current + (step if direction == "lauter" else -step)
        else:
            return "Prozent (0 bis 100) oder Richtung angeben.", True
        level = min(1.0, max(0.0, round(level, 2)))
        if original is not None:
            # Während er antwortet, bleibt die Musik leise; der neue Wert gilt nach der Antwort
            self._ducked[eid] = level
            return f"Lautstärke {round(level * 100)} Prozent, gilt nach deiner Antwort.", False
        await self._call("media_player", "volume_set", {"entity_id": eid, "volume_level": level})
        return f"Lautstärke {round(level * 100)} Prozent.", False

    async def _status(self) -> tuple[str, bool]:
        lines = []
        for name, eid in self.lights.items():
            st = (await self._state(eid)).get("state")
            lines.append(f"{name}: {'an' if st == 'on' else 'aus' if st == 'off' else 'nicht erreichbar'}")
        for name, eid in self.players.items():
            s = await self._state(eid)
            a = s.get("attributes", {})
            line = f"Player {name}: {s.get('state')}"
            if a.get("media_title"):
                line += f", {a.get('media_artist', '')} - {a['media_title']}"
            vol = self._ducked.get(eid, a.get("volume_level"))   # abgesenkt: den eigentlichen Wert melden
            if isinstance(vol, (int, float)):
                line += f", Lautstärke {round(vol * 100)} Prozent"
            lines.append(line)
        return "\n".join(lines), False


    async def _queue(self, args: dict) -> tuple[str, bool]:
        eid = self._player(args)
        if not eid:
            return "Player unbekannt.", True
        info = (await self._call_response("music_assistant", "get_queue", {"entity_id": eid, "limit": 0})).get(eid, {})
        if not info.get("items"):
            return "Die Warteschlange ist leer.", False
        idx = info.get("current_index") or 0
        resp = await self._call_response("music_assistant", "get_queue",
                                         {"entity_id": eid, "limit": 8, "offset": idx})
        items = [i.get("name", "?") for i in resp.get(eid, {}).get("queue_items", [])]
        lines = [f"{info.get('items')} Titel in der Warteschlange, Zufall {'an' if info.get('shuffle_enabled') else 'aus'}."]
        if items:
            lines.append(f"Läuft: {items[0]}")
            lines += [f"Danach: {n}" for n in items[1:]]
        return "\n".join(lines), False

    async def _playlists(self) -> tuple[str, bool]:
        entry = await self._music_assistant_entry()
        if not entry:
            return "Music Assistant ist in Home Assistant nicht eingerichtet.", True
        resp = await self._call_response("music_assistant", "get_library",
                                         {"config_entry_id": entry, "media_type": "playlist", "limit": 50})
        names = [i.get("name", "?") for i in resp.get("items", [])]
        return ("Playlists: " + "; ".join(names)) if names else "Keine Playlists gefunden.", False

    async def _weather(self) -> tuple[str, bool]:
        st = await self._state(self.weather)
        a = st.get("attributes", {})
        tu, wu = a.get("temperature_unit", "°C"), a.get("wind_speed_unit", "km/h")
        lines = [f"Jetzt: {CONDITIONS.get(st.get('state'), st.get('state'))}, {a.get('temperature')} {tu}, "
                 f"Luftfeuchte {a.get('humidity')} %, Wind {a.get('wind_speed')} {wu}"]
        hourly = (await self._call_response("weather", "get_forecasts",
                                            {"entity_id": self.weather, "type": "hourly"})).get(self.weather, {})
        for f in hourly.get("forecast", [])[:12:3]:
            lines.append(f"{_hour(f.get('datetime'))}: {CONDITIONS.get(f.get('condition'), f.get('condition'))}, "
                         f"{f.get('temperature')} {tu}, Niederschlag {f.get('precipitation', 0)} mm")
        daily = (await self._call_response("weather", "get_forecasts",
                                           {"entity_id": self.weather, "type": "daily"})).get(self.weather, {})
        for f in daily.get("forecast", [])[:4]:
            lines.append(f"{_day(f.get('datetime'))}: {CONDITIONS.get(f.get('condition'), f.get('condition'))}, "
                         f"{f.get('templow')} bis {f.get('temperature')} {tu}, Niederschlag {f.get('precipitation', 0)} mm")
        return "\n".join(lines), False


CONDITIONS = {
    "clear-night": "klare Nacht", "cloudy": "bewölkt", "fog": "Nebel", "hail": "Hagel",
    "lightning": "Gewitter", "lightning-rainy": "Gewitter mit Regen", "partlycloudy": "teils bewölkt",
    "pouring": "Starkregen", "rainy": "Regen", "snowy": "Schnee", "snowy-rainy": "Schneeregen",
    "sunny": "sonnig", "windy": "windig", "windy-variant": "windig und bewölkt", "exceptional": "Unwetter",
}
WEEKDAYS = ["Montag", "Dienstag", "Mittwoch", "Donnerstag", "Freitag", "Samstag", "Sonntag"]


def _local(iso: str | None):
    from datetime import datetime
    try:
        return datetime.fromisoformat(iso).astimezone()
    except (TypeError, ValueError):
        return None


def _hour(iso: str | None) -> str:
    d = _local(iso)
    return f"{d.hour} Uhr" if d else "?"


def _day(iso: str | None) -> str:
    d = _local(iso)
    return WEEKDAYS[d.weekday()] if d else "?"


def create(allow_path: Path) -> HomeAssistant | None:
    """Ohne HA_URL, HA_TOKEN oder Erlaubnisliste läuft der Assistent ohne Hausautomation."""
    if not os.environ.get("HA_URL") or not os.environ.get("HA_TOKEN"):
        log.info("Home Assistant nicht eingerichtet (HA_URL/HA_TOKEN fehlen)")
        return None
    if not allow_path.exists():
        log.warning("Home Assistant: %s fehlt, Hausautomation aus", allow_path.name)
        return None
    return HomeAssistant(allow_path)
