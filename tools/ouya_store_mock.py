#!/usr/bin/env python3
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

"""Serve the offline OUYA store/entitlement responder.

Start it before the guest boots; ``ouya_provision.py`` already points the OUYA
hostnames at the slirp gateway, so the guest reaches this process without any
network access.

Examples
--------
Run on the default port::

    tools/ouya_store_mock.py --port 8099

Claim ownership of the bundled sample titles only::

    tools/ouya_store_mock.py --games my-library.json

Check that the responder answers correctly, then exit::

    tools/ouya_store_mock.py --check
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import threading
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from bouya_tools import ouyastore  # noqa: E402


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="ouya_store_mock",
        description="Local OUYA store/entitlement responder for offline play.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    p.add_argument("--port", type=int, default=8099,
                   help="port to listen on (default: %(default)s)")
    p.add_argument("--host", default="127.0.0.1",
                   help="address to bind (default: %(default)s)")
    p.add_argument("--games", metavar="JSON",
                   help="JSON array of {uuid,title,price_cents} to report as owned")
    p.add_argument("--strict", action="store_true",
                   help="answer 404 for unknown endpoints instead of success")
    p.add_argument("--log", metavar="FILE",
                   help="append one JSON line per answered request")
    p.add_argument("--check", action="store_true",
                   help="start on an ephemeral port, verify the endpoints, exit")
    p.add_argument("--quiet", "-q", action="store_true")
    return p


def _check(host: str) -> int:
    games = ouyastore.DEFAULT_GAMES
    server, _log = ouyastore.serve(0, host=host, games=games)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    port = server.server_address[1]
    base = f"http://{host}:{port}"
    try:
        with urllib.request.urlopen(f"{base}/health", timeout=5) as resp:
            health = json.load(resp)
        with urllib.request.urlopen(f"{base}/api/v1/entitlements", timeout=5) as resp:
            entitlements = json.load(resp)
        req = urllib.request.Request(
            f"{base}/api/v1/games/{games[0].uuid}/purchase",
            data=json.dumps({"uuid": games[0].uuid}).encode(),
            headers={"Content-Type": "application/json"})
        with urllib.request.urlopen(req, timeout=5) as resp:
            purchase = json.load(resp)
    finally:
        server.shutdown()
        server.server_close()

    ok = (health.get("status") == "ok"
          and entitlements.get("success") is True
          and entitlements.get("entitlements")
          and purchase.get("entitlement", {}).get("owned") is True)
    print(f"ouya_store_mock: health={health.get('status')} "
          f"entitlements={len(entitlements.get('entitlements', []))} "
          f"purchase_owned={purchase.get('entitlement', {}).get('owned')}")
    print("ouya_store_mock: OK" if ok else "ouya_store_mock: FAILED")
    return 0 if ok else 1


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)

    if args.check:
        return _check(args.host)

    games = ouyastore.DEFAULT_GAMES
    if args.games:
        try:
            games = ouyastore.games_from_json(args.games)
        except (OSError, ValueError, KeyError) as exc:
            print(f"ouya_store_mock: {exc}", file=sys.stderr)
            return 1

    log = ouyastore.RequestLog()
    server, log = ouyastore.serve(
        args.port, host=args.host, games=games, strict=args.strict, log=log)

    if not args.quiet:
        print(f"ouya_store_mock: {len(games)} owned titles, "
              f"listening on http://{args.host}:{server.server_address[1]}")
        print("ouya_store_mock: point the guest at this address with "
              "tools/ouya_provision.py --store-url ...")

    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()

    if args.log:
        with open(args.log, "w", encoding="utf-8") as fh:
            for entry in log.entries:
                fh.write(json.dumps(entry) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
