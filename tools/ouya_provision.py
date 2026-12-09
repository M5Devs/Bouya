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

"""Give an Android image the OUYA identity, launcher and offline store.

Examples
--------
Apply the console profile to a cooked image::

    tools/ouya_provision.py --image bouya-os.qcow2 --extract bouya-os.raw

Point the store hostnames at a mock running on port 8099 of the host::

    tools/ouya_provision.py --image system.img --store-url http://10.0.2.2:8099

Install a built framework stub and a custom launcher::

    tools/ouya_provision.py --image system.img \\
        --stub-apk build/OuyaConsole.apk --launcher com.example.launcher

Show the properties the profile writes, without an image::

    tools/ouya_provision.py --show-profile
"""

from __future__ import annotations

import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from bouya_tools import ouya, qcow2  # noqa: E402
from bouya_tools.errors import ToolsError  # noqa: E402


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="ouya_provision",
        description="Apply the OUYA console profile to an Android image.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    p.add_argument("--image", "-i", help="target image (raw ext4, or qcow2 with --extract)")
    p.add_argument("--extract", metavar="RAW",
                   help="flatten a qcow2 --image into this raw file first")
    p.add_argument("--launcher", default=ouya.DEFAULT_LAUNCHER,
                   help="launcher package to auto-boot (default: %(default)s)")
    p.add_argument("--store-url", default=ouya.DEFAULT_STORE_URL,
                   help="store/entitlement base URL the guest should use "
                        "(default: %(default)s)")
    p.add_argument("--stub-apk",
                   help="OUYA framework stub APK to install as a system app")
    p.add_argument("--prop", action="append", default=[], metavar="KEY=VALUE",
                   help="extra build.prop property (repeatable)")
    p.add_argument("--host", action="append", default=[], metavar="NAME",
                   help="extra hostname to redirect at --gateway (repeatable)")
    p.add_argument("--gateway", default=ouya.DEFAULT_GATEWAY,
                   help="address the redirected hostnames resolve to "
                        "(default: %(default)s)")
    p.add_argument("--show-profile", action="store_true",
                   help="print the profile properties and exit")
    p.add_argument("--json", action="store_true", help="print the report as JSON")
    p.add_argument("--quiet", "-q", action="store_true")
    return p


def _parse_props(pairs: list[str]) -> dict[str, str]:
    props: dict[str, str] = {}
    for pair in pairs:
        key, sep, value = pair.partition("=")
        if not sep or not key:
            raise ToolsError(f"bad --prop '{pair}' (expected KEY=VALUE)")
        props[key.strip()] = value.strip()
    return props


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)

    if args.show_profile:
        for key, value in ouya.OUYA_TEGRA3_PROPS.items():
            print(f"{key}={value}")
        return 0

    if not args.image:
        print("ouya_provision: --image is required", file=sys.stderr)
        return 2
    if not os.path.exists(args.image):
        print(f"ouya_provision: no such image: {args.image}", file=sys.stderr)
        return 1

    image = args.image
    try:
        if args.extract:
            image = qcow2.to_raw(args.image, args.extract)
        report = ouya.provision(
            image,
            launcher=args.launcher,
            store_url=args.store_url,
            stub_apk=args.stub_apk,
            extra_props=_parse_props(args.prop),
            hostnames=ouya.OUYA_HOSTS + tuple(args.host),
            address=args.gateway,
        )
    except ToolsError as exc:
        print(f"ouya_provision: {exc}", file=sys.stderr)
        return 1

    if args.json:
        print(json.dumps(report.as_dict(), indent=2))
    elif not args.quiet:
        print(f"ouya_provision: profile {report.profile}")
        for key, value in sorted(report.props_changed.items()):
            print(f"  ~ {key}={value}")
        for line in report.hosts_added:
            print(f"  + hosts: {line}")
        for path in report.files_written:
            print(f"  + {path}")
        print(f"ouya_provision: launcher={report.launcher} store={report.store_url}")
        if not report.stub_apk:
            print("ouya_provision: no --stub-apk given; the framework stub was "
                  "not installed", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
