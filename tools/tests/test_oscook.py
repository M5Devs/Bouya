# Bouya provisioning tools — tests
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

"""Tests for the Bouya OS slimming pass.

Every test builds a real ext4 image with the real e2fsprogs tools, runs the
real strip pass over it, and inspects the result with the same ``debugfs``
reads the production code uses.  The qcow2 and squashfs tests convert the
image with ``qemu-img`` and ``mksquashfs`` and read the output back.
"""

from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys

import pytest

from conftest import TOOLS_DIR, make_ext4, requires_e2fsprogs, requires_qemu_img

from bouya_tools import oscook, qcow2
from bouya_tools.errors import ImageError
from bouya_tools.ext4 import Ext4Image

requires_squashfs = pytest.mark.skipif(
    not (shutil.which("mksquashfs") and shutil.which("unsquashfs")),
    reason="squashfs-tools is required")


def _system_tree(*, with_required: bool = True, extra: dict[str, str] | None = None):
    """A guest tree that looks like Android 7.1 with bloat and console pieces."""
    tree = {
        # Bloat: Google apps, phone userland, radios.
        "/system/app/Gmail2/Gmail2.apk": "apk",
        "/system/app/Phonesky/Phonesky.apk": "apk",
        "/system/app/Dialer/Dialer.apk": "apk",
        "/system/app/Messaging/Messaging.apk": "apk",
        "/system/app/Camera2/Camera2.apk": "apk",
        "/system/app/PrintSpooler/PrintSpooler.apk": "apk",
        "/system/app/LiveWallpapers/LiveWallpapers.apk": "apk",
        "/system/priv-app/Contacts/Contacts.apk": "apk",
        "/system/priv-app/Bluetooth/Bluetooth.apk": "apk",
        "/system/priv-app/NfcNci/NfcNci.apk": "apk",
        "/system/priv-app/Calendar/Calendar.apk": "apk",
        # First-run wizards: a console boots into its launcher instead.
        "/system/priv-app/SetupWizard/SetupWizard.apk": "apk",
        "/system/priv-app/Provision/Provision.apk": "apk",
        "/system/priv-app/OneTimeInitializer/OneTimeInitializer.apk": "apk",
        "/system/priv-app/LineageSetupWizard/LineageSetupWizard.apk": "apk",
        # A second HOME app would raise the "Select a Home app" chooser.
        "/system/app/Taskbar/Taskbar.apk": "apk",
        "/system/bin/rild": "elf",
        "/system/lib/libreference-ril.so": "elf",
        "/system/lib/hw/bluetooth.default.so": "elf",
        "/system/etc/permissions/android.hardware.nfc.xml": "<xml/>",
        # Console pieces that must survive.
        "/system/app/Settings/Settings.apk": "apk",
        "/system/priv-app/SystemUI/SystemUI.apk": "apk",
        "/system/app/Launcher3/Launcher3.apk": "apk",
        "/system/lib/modules/virtio_blk.ko": "ko",
        "/system/lib/modules/virtio_net.ko": "ko",
        "/system/lib/modules/9pnet_virtio.ko": "ko",
        "/system/lib/modules/i915.ko": "ko",
    }
    if with_required:
        tree.update({
            "/system/bin/surfaceflinger": "elf",
            "/system/bin/audioserver": "elf",
            "/system/lib/libsurfaceflinger.so": "elf",
            "/system/lib/libaudioflinger.so": "elf",
            "/system/lib/libEGL.so": "elf",
            "/system/lib/libGLESv2.so": "elf",
            "/system/lib/libgbm.so": "elf",
            "/system/lib/dri/virgl_dri.so": "elf",
            "/system/lib/libhoudini.so": "elf",
            "/system/lib/arm/libc.so": "elf",
        })
    if extra:
        tree.update(extra)
    return tree


@pytest.fixture
def system_image(tmp_path):
    return make_ext4(str(tmp_path / "system.img"), size_mb=48,
                     tree=_system_tree())


@requires_e2fsprogs
def test_default_pass_strips_only_the_wizard_family(system_image, tmp_path):
    out = str(tmp_path / "wizard.img")
    report = oscook.cook_image(system_image, out, fmt="ext4")

    removed = {os.path.basename(p) for p in report.removed}
    assert removed == {"SetupWizard", "Provision", "OneTimeInitializer",
                       "LineageSetupWizard", "Taskbar"}

    with Ext4Image(out) as img:
        assert img.exists("/system/app/Gmail2")
        assert img.exists("/system/bin/rild")


@requires_e2fsprogs
def test_bloat_pass_removes_the_phone_userland(system_image, tmp_path):
    out = str(tmp_path / "bloat.img")
    report = oscook.cook_image(system_image, out, fmt="ext4", bloat=True)

    removed = {os.path.basename(p) for p in report.removed}
    assert {"Gmail2", "Dialer", "Bluetooth", "rild"} <= removed

    with Ext4Image(out) as img:
        assert not img.exists("/system/app/Gmail2")
        assert not img.exists("/system/bin/rild")


@requires_e2fsprogs
def test_bloat_pass_keeps_console_pieces(system_image, tmp_path):
    out = str(tmp_path / "slim.img")
    report = oscook.cook_image(system_image, out, fmt="ext4", bloat=True)

    with Ext4Image(out) as img:
        for gone in (
            "/system/app/Gmail2",
            "/system/app/Phonesky",
            "/system/app/Dialer",
            "/system/app/Messaging",
            "/system/app/Camera2",
            "/system/app/PrintSpooler",
            "/system/app/LiveWallpapers",
            "/system/priv-app/Contacts",
            "/system/priv-app/Bluetooth",
            "/system/priv-app/NfcNci",
            "/system/priv-app/Calendar",
            "/system/bin/rild",
            "/system/lib/libreference-ril.so",
            "/system/lib/hw/bluetooth.default.so",
        ):
            assert not img.exists(gone), f"{gone} should have been removed"

        for kept in (
            "/system/app/Settings/Settings.apk",
            "/system/priv-app/SystemUI/SystemUI.apk",
            "/system/app/Launcher3/Launcher3.apk",
            "/system/bin/surfaceflinger",
            "/system/lib/libhoudini.so",
            "/system/lib/arm/libc.so",
            "/system/lib/dri/virgl_dri.so",
            "/system/lib/modules/i915.ko",
        ):
            assert img.exists(kept), f"{kept} should have survived"

    assert report.removed_count >= 10
    assert report.missing == []
    assert "/system/lib/libhoudini.so" in report.kept


@requires_e2fsprogs
@requires_e2fsprogs
def test_setup_wizard_family_is_stripped(system_image, tmp_path):
    report = oscook.cook_image(system_image, str(tmp_path / "out.img"),
                               fmt="ext4")

    removed = {os.path.basename(p) for p in report.removed}
    assert {"SetupWizard", "Provision", "OneTimeInitializer",
            "LineageSetupWizard"} <= removed

    with Ext4Image(str(tmp_path / "out.img")) as img:
        assert not img.exists("/system/priv-app/SetupWizard")
        assert not img.exists("/system/priv-app/Provision")
        assert img.exists("/system/app/Launcher3")


def test_bloat_names_cover_every_first_run_wizard():
    names = {n.lower() for n in oscook.bloat_names()}
    assert {"setupwizard", "lineage setupwizard".replace(" ", ""),
            "provision", "onetimeinitializer"} <= names


def test_virtio_modules_are_reported_and_kept(system_image, tmp_path):
    report = oscook.cook_image(system_image, str(tmp_path / "slim.img"), fmt="ext4")
    assert report.virtio_modules == [
        "/system/lib/modules/9pnet_virtio.ko",
        "/system/lib/modules/virtio_blk.ko",
        "/system/lib/modules/virtio_net.ko",
    ]


@requires_e2fsprogs
def test_missing_required_component_is_reported(tmp_path):
    image = make_ext4(str(tmp_path / "thin.img"), size_mb=32,
                      tree=_system_tree(with_required=False))
    out = str(tmp_path / "thin-out.img")

    report = oscook.cook_image(image, out, fmt="ext4")
    assert "/system/bin/surfaceflinger" in report.missing

    with pytest.raises(ImageError, match="surfaceflinger"):
        oscook.cook_image(image, str(tmp_path / "strict.img"), fmt="ext4",
                          strict=True)


@requires_e2fsprogs
def test_extra_strip_and_keep(tmp_path):
    image = make_ext4(str(tmp_path / "system.img"), size_mb=48, tree=_system_tree(
        extra={"/system/app/MyRomExtra/MyRomExtra.apk": "apk",
               "/system/lib/libcustom.so": "elf"}))
    report = oscook.cook_image(
        image, str(tmp_path / "out.img"), fmt="ext4",
        strip_extra=("MyRomExtra",),
        keep_extra=("/system/lib/libcustom.so",))

    with Ext4Image(str(tmp_path / "out.img")) as img:
        assert not img.exists("/system/app/MyRomExtra")
        assert img.exists("/system/lib/libcustom.so")
    assert "/system/lib/libcustom.so" in report.kept


@requires_e2fsprogs
@requires_qemu_img
def test_qcow2_output_is_compressed(system_image, tmp_path):
    out = str(tmp_path / "bouya-os.qcow2")
    report = oscook.cook_image(system_image, out, fmt="qcow2")

    assert report.output_format == "qcow2"
    info = qcow2.info(out)
    assert info.format == "qcow2"
    assert info.disk_size < info.virtual_size, "qcow2 should be compressed/sparse"
    assert os.path.getsize(out) == report.output_bytes


@requires_e2fsprogs
@requires_squashfs
def test_squashfs_output_keeps_console_pieces(system_image, tmp_path):
    out = str(tmp_path / "system.squashfs")
    oscook.cook_image(system_image, out, fmt="squashfs")

    listing = subprocess.run(
        ["unsquashfs", "-l", out], check=True,
        stdout=subprocess.PIPE).stdout.decode()
    assert "libhoudini.so" in listing
    assert "surfaceflinger" in listing
    # The default pass strips only the first-run wizards, so userland bloat stays.
    assert "Gmail2" in listing
    assert "SetupWizard" not in listing


@requires_e2fsprogs
def test_cli_json_report(system_image, tmp_path):
    out = str(tmp_path / "cli-out.img")
    proc = subprocess.run(
        [sys.executable, os.path.join(TOOLS_DIR, "cook_bouya_os.py"),
         "--image", system_image, "--out", out, "--format", "ext4", "--json"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    assert proc.returncode == 0, proc.stderr

    report = json.loads(proc.stdout)
    assert report["output_format"] == "ext4"
    assert report["removed_count"] > 0
    assert report["missing"] == []
    assert os.path.exists(out)


def test_cli_lists_bloat_without_an_image():
    proc = subprocess.run(
        [sys.executable, os.path.join(TOOLS_DIR, "cook_bouya_os.py"), "--list-bloat"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    assert proc.returncode == 0, proc.stderr
    names = proc.stdout.split()
    assert "Gmail2" in names
    assert "Dialer" in names
    assert "PrintSpooler" in names


@requires_e2fsprogs
def test_cli_requires_image_and_out(tmp_path):
    proc = subprocess.run(
        [sys.executable, os.path.join(TOOLS_DIR, "cook_bouya_os.py")],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    assert proc.returncode == 2
    assert "--image and --out are required" in proc.stderr
