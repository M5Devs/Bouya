# Bouya provisioning tools
#
# Copyright (C) 2026 Bouya contributors
#
# This program is free software: you can redistribute it and/or modify it under
# the terms of the GNU General Public License as published by the Free Software
# Foundation, either version 2 of the License, or (at your option) any later
# version.
#
# This program is distributed in the hope that it will be useful, but WITHOUT
# ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
# FOR A PARTICULAR PURPOSE.  See the GNU General Public License for more
# details.
#
# You should have received a copy of the GNU General Public License along with
# this program.  If not, see <https://www.gnu.org/licenses/>.

"""A local stand-in for the OUYA store and entitlement service.

OUYA titles ask the console whether the player owns them before they start.
With the service unreachable, a paid title either refuses to launch or drops
into its demo mode.  The console is offline by design, so the guest is pointed
at this responder instead (see :mod:`bouya_tools.ouya`) and every purchase and
entitlement check is answered locally with "owned".

The responder is deliberately small and permissive: OUYA's wire format was
never published in full, so unknown endpoints answer ``{"success": true}``
rather than 404.  ``strict`` mode turns that into a 404 for debugging.
"""

from __future__ import annotations

import json
import threading
from dataclasses import dataclass, field
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any

MOCK_NAME = "bouya-ouya-store"


@dataclass
class Game:
    """A title the mock claims the player owns."""

    uuid: str
    title: str
    price_cents: int = 0

    def as_dict(self) -> dict[str, Any]:
        return {
            "uuid": self.uuid,
            "title": self.title,
            "priceInCents": self.price_cents,
            "owned": True,
            "entitlement": "owned",
        }


DEFAULT_GAMES: tuple[Game, ...] = (
    Game(uuid="00000000-0000-0000-0000-000000000001", title="No Brakes Valet"),
    Game(uuid="00000000-0000-0000-0000-000000000002", title="Stalagflight"),
    Game(uuid="00000000-0000-0000-0000-000000000003", title="Fruit Ninja THD",
         price_cents=299),
)


@dataclass
class RequestLog:
    """Thread-safe record of the requests the mock answered."""

    entries: list[dict[str, Any]] = field(default_factory=list)
    _lock: threading.Lock = field(default_factory=threading.Lock, repr=False)

    def add(self, method: str, path: str, status: int) -> None:
        with self._lock:
            self.entries.append({"method": method, "path": path, "status": status})

    def paths(self) -> list[str]:
        with self._lock:
            return [e["path"] for e in self.entries]

    def __len__(self) -> int:
        with self._lock:
            return len(self.entries)


class StoreResponder:
    """Pure request -> (status, body) mapping, usable without a socket."""

    def __init__(self, games: tuple[Game, ...] = DEFAULT_GAMES, *,
                 strict: bool = False) -> None:
        self.games = list(games)
        self.strict = strict

    def respond(self, method: str, path: str, body: bytes = b"") -> tuple[int, dict]:
        route = path.split("?", 1)[0].rstrip("/") or "/"

        if route == "/health":
            return 200, {"status": "ok", "mock": MOCK_NAME}

        if route == "/api/v1/games":
            return 200, {"success": True,
                         "games": [g.as_dict() for g in self.games]}

        if route == "/api/v1/entitlements" or route.startswith("/api/v1/entitlements/"):
            uuid = route.rsplit("/", 1)[-1]
            owned = [g.as_dict() for g in self.games
                     if uuid == "entitlements" or g.uuid == uuid]
            return 200, {"success": True, "entitlements": owned}

        if "purchase" in route:
            uuid = self._uuid_from(body) or route.rsplit("/", 2)[-2]
            game = next((g for g in self.games if g.uuid == uuid), None)
            return 200, {
                "success": True,
                "purchase": {"state": "complete", "owned": True},
                "entitlement": (game or self.games[0]).as_dict(),
            }

        if "receipt" in route or "validate" in route or "verify" in route:
            return 200, {"success": True, "valid": True, "owned": True}

        if self.strict:
            return 404, {"success": False, "error": "not found", "path": route}
        return 200, {"success": True, "mock": MOCK_NAME, "path": route}

    @staticmethod
    def _uuid_from(body: bytes) -> str:
        if not body:
            return ""
        try:
            data = json.loads(body.decode("utf-8", "replace"))
        except json.JSONDecodeError:
            return ""
        if isinstance(data, dict):
            return str(data.get("uuid") or data.get("game_uuid") or "")
        return ""


def make_handler(responder: StoreResponder, log: RequestLog):
    class Handler(BaseHTTPRequestHandler):
        server_version = f"Bouya/{MOCK_NAME}"

        def _handle(self) -> None:
            length = int(self.headers.get("Content-Length") or 0)
            body = self.rfile.read(length) if length else b""
            status, payload = responder.respond(self.command, self.path, body)
            log.add(self.command, self.path, status)
            data = json.dumps(payload).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        do_GET = _handle
        do_POST = _handle
        do_PUT = _handle

        def log_message(self, fmt: str, *args) -> None:  # keep stderr quiet
            return

    return Handler


def serve(
    port: int = 8099,
    *,
    host: str = "127.0.0.1",
    games: tuple[Game, ...] = DEFAULT_GAMES,
    strict: bool = False,
    log: RequestLog | None = None,
) -> tuple[ThreadingHTTPServer, RequestLog]:
    """Create a server; the caller decides whether to ``serve_forever``."""
    log = log or RequestLog()
    responder = StoreResponder(games, strict=strict)
    server = ThreadingHTTPServer((host, port), make_handler(responder, log))
    server.daemon_threads = True
    return server, log


def games_from_json(path: str) -> tuple[Game, ...]:
    """Load a game list from a JSON file (``[{"uuid":..,"title":..}]``)."""
    with open(path, "r", encoding="utf-8") as fh:
        data = json.load(fh)
    if not isinstance(data, list):
        raise ValueError("game list must be a JSON array")
    return tuple(
        Game(uuid=str(item["uuid"]), title=str(item.get("title", item["uuid"])),
             price_cents=int(item.get("price_cents", 0)))
        for item in data)
