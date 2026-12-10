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

"""Slim an Android 7.1 x86_64 system image into a console firmware.

Examples
--------
Strip a raw system image and produce a compressed qcow2::

    tools/cook_bouya_os.py --image system.img --out bouya-os.qcow2

Pack a read-only squashfs instead (smallest footprint)::

    tools/cook_bouya_os.py --image system.img --out system.squashfs --format squashfs

See what the default pass would remove, without touching anything::

    tools/cook_bouya_os.py --list-bloat

Remove an extra app and keep a library the keep list does not know about::

    tools/cook_bouya_os.py --image system.img --out out.qcow2 \\
        --strip MyRomExtra --keep /system/lib/libfoo.so
"""

from __future__ import annotations

import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from bouya_tools import oscook  # noqa: E402
from bouya_tools.errors import ToolsError  # noqa: E402


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="cook_bouya_os",
        description="Strip an Android 7.1 x86_64 system image into a console firmware.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    p.add_argument("--image", "-i", help="system image to slim (raw ext4)")
    p.add_argument("--out", "-o", help="output path")
    p.add_argument("--format", "-f", default="qcow2",
                   choices=("qcow2", "ext4", "squashfs"),
                   help="output format (default: %(default)s)")
    p.add_argument("--strip", action="append", default=[], metavar="NAME",
                   help="extra app basename to remove (repeatable)")
    p.add_argument("--keep", action="append", default=[], metavar="PATH",
                   help="extra guest path that must survive (repeatable)")
    p.add_argument("--bloat", action="store_true",
                   help="also strip the phone/Google/radio userland "
                        "(experimental: regressed boot on the Android-x86 7.1 "
                        "test image)")
    p.add_argument("--strict", action="store_true",
                   help="fail when a required component is missing")
    p.add_argument("--list-bloat", action="store_true",
                   help="list the app names the default pass removes, then exit")
    p.add_argument("--json", action="store_true",
                   help="print the report as JSON")
    p.add_argument("--quiet", "-q", action="store_true")
    return p


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)

    if args.list_bloat:
        for name in sorted(oscook.bloat_names(), key=str.lower):
            print(name)
        return 0

    if not args.image or not args.out:
        print("cook_bouya_os: --image and --out are required", file=sys.stderr)
        return 2

    try:
        report = oscook.cook_image(
            args.image,
            args.out,
            fmt=args.format,
            strip_extra=tuple(args.strip),
            keep_extra=tuple(args.keep),
            strict=args.strict,
            bloat=args.bloat,
        )
    except ToolsError as exc:
        print(f"cook_bouya_os: {exc}", file=sys.stderr)
        return 1

    if args.json:
        print(json.dumps(report.as_dict(), indent=2))
    elif not args.quiet:
        print(f"cook_bouya_os: removed {report.removed_count} entries")
        for path in report.removed:
            print(f"  - {path}")
        print(f"cook_bouya_os: kept {len(report.kept)} required components")
        for path in report.missing:
            print(f"  ! missing {path}", file=sys.stderr)
        for path in report.virtio_modules:
            print(f"  = virtio module {path}")
        print(f"cook_bouya_os: {args.image} -> {args.out} "
              f"({report.output_format}, {report.output_bytes // 1024} KiB, "
              f"{report.savings * 100:.1f}% smaller)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
