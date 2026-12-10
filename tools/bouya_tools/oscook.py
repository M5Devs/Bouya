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

"""Cook a slim Android 7.1 x86_64 console firmware ("Bouya OS").

A stock Android 7.1 x86_64 image carries a phone/tablet userland: telephony,
messaging, cameras, printers, live wallpapers, Bluetooth/NFC and the Google
apps.  A console needs none of it, and every megabyte left in ``/system`` is a
megabyte the guest has to page in from the host.

This module removes that bloat by name, keeps the pieces a VirGL console
actually needs (virtio drivers, Mesa, SurfaceFlinger/AudioFlinger, the ARM
bridge), and repacks the result as a compressed qcow2 or a read-only
squashfs.

Two rules shape the implementation:

* nothing is mounted and no loop device is used, because the tool runs in
  containers where neither is available (see :mod:`bouya_tools.ext4`);
* the keep list is verified, not assumed.  A cooking run that strips a needed
  library reports it instead of producing a quietly broken image.
"""

from __future__ import annotations

import os
import shutil
import tempfile
from dataclasses import dataclass, field

from . import qcow2
from .errors import ImageError
from .ext4 import Ext4Image
from .shell import require_tool, run

# Directories that hold installable apps on Android 7.1.
APP_ROOTS: tuple[str, ...] = (
    "/system/app",
    "/system/priv-app",
    "/system/product/app",
    "/system/product/priv-app",
    "/system/vendor/app",
)

# Google apps.  OUYA titles do not use Play services, and the store/entitlement
# checks they do make are answered by the local mock (see ouya_store_mock.py).
GAPPS: frozenset[str] = frozenset({
    "GoogleAccountManager", "GoogleBackupTransport", "GoogleCalendar",
    "GoogleCalendarSyncAdapter", "GoogleCamera", "GoogleContactsSyncAdapter",
    "GoogleFeedback", "GoogleLoginService", "GoogleOneTimeInitializer",
    "GooglePackageInstaller", "GooglePartnerSetup",
    "GooglePrintRecommendationService", "GoogleRestore",
    "GoogleServicesFramework", "GoogleTTS", "Gmail", "Gmail2", "Phonesky",
    "Velvet", "Chrome", "YouTube", "Maps", "Hangouts", "Drive", "PlayGames",
    "Photos", "Videos", "Music2", "Duo", "Messenger", "Keep", "Newsstand",
    "Books", "Docs", "Sheets", "Slides", "CalendarGooglePrebuilt",
})

# Phone/tablet userland: dialer, contacts, SMS, camera, printing, wallpapers.
PHONE_TABLET: frozenset[str] = frozenset({
    "Dialer", "Contacts", "ContactsProvider", "Phone", "PhoneCommon",
    "TelephonyProvider", "TeleService", "MmsService", "Mms", "Messaging",
    "Calendar", "CalendarProvider", "Camera2", "Camera", "Gallery", "Gallery2",
    "PrintSpooler", "PrintRecommendationService", "LiveWallpapers",
    "LiveWallpapersPicker", "MagicSmokeWallpapers", "VisualizationWallpapers",
    "NoiseField", "PhaseBeam", "HoloSpiralWallpaper", "Galaxy4", "BasicDreams",
    "PhotoTable", "Email", "Exchange2", "QuickSearchBox", "SoundRecorder",
    "SpeechRecorder", "UserDictionaryProvider", "OpenWnn", "PicoTts",
    "VpnDialogs", "CompanionDeviceManager", "ManagedProvisioning",
    "FusedLocation", "NetworkRecommendation",
})

# First-run wizards.  A console boots straight into its launcher, so these are
# not merely unwanted: whichever one resolves the HOME intent holds the screen
# until somebody taps through it, which a gamepad-only box cannot do.
SETUP_WIZARD: frozenset[str] = frozenset({
    "SetupWizard",
    "SetupWizardStub",
    "LineageSetupWizard",
    "CyanogenSetupWizard",
    "Provision",
    "OneTimeInitializer",
    "GoogleOneTimeInitializer",
    "PartnerSetup",
    "GooglePartnerSetup",
    "GmsCoreSetup",
})

# The Android-x86 taskbar shell is a second HOME app.  With two of them and no
# stored preference a fresh data partition stops at the "Select a Home app"
# chooser instead of the console launcher, so the shell ships without it.
CONSOLE_SHELL: frozenset[str] = frozenset({"Taskbar"})

# Radios a console never uses.  Removing the daemons and their HALs also drops
# the permission XML, so the framework stops advertising the hardware.
RADIO_APPS: frozenset[str] = frozenset({
    "Bluetooth", "BluetoothMidiService", "NfcNci", "Tag", "Nfc",
})

RADIO_FILES: tuple[str, ...] = (
    "/system/bin/rild",
    "/system/bin/bluetoothd",
    "/system/bin/nfc",
    "/system/bin/nfc_nci",
    "/system/lib/libril.so",
    "/system/lib/librilutils.so",
    "/system/lib/libreference-ril.so",
    "/system/lib/libbluetooth_jni.so",
    "/system/lib/libnfc_nci_jni.so",
    "/system/lib64/libril.so",
    "/system/lib64/librilutils.so",
    "/system/lib64/libreference-ril.so",
    "/system/lib64/libbluetooth_jni.so",
    "/system/lib64/libnfc_nci_jni.so",
    "/system/lib/hw/bluetooth.default.so",
    "/system/lib/hw/nfc_nci.default.so",
    "/system/lib64/hw/bluetooth.default.so",
    "/system/lib64/hw/nfc_nci.default.so",
    "/system/etc/permissions/android.hardware.telephony.gsm.xml",
    "/system/etc/permissions/android.hardware.telephony.cdma.xml",
    "/system/etc/permissions/android.hardware.bluetooth.xml",
    "/system/etc/permissions/android.hardware.bluetooth_le.xml",
    "/system/etc/permissions/android.hardware.nfc.xml",
    "/system/etc/permissions/android.hardware.nfc.hce.xml",
)

# Pieces the console needs.  Every entry is checked after the strip pass; a
# missing one is reported (and, with --strict, treated as a failure).
REQUIRED_PATHS: tuple[str, ...] = (
    # SurfaceFlinger / AudioFlinger
    "/system/bin/surfaceflinger",
    "/system/bin/audioserver",
    "/system/lib/libsurfaceflinger.so",
    "/system/lib/libaudioflinger.so",
    # Mesa / VirGL
    "/system/lib/libEGL.so",
    "/system/lib/libGLESv2.so",
    "/system/lib/libgbm.so",
    "/system/lib/dri/virgl_dri.so",
    # ARM bridge (libhoudini): the library plus its two ABI trees
    "/system/lib/libhoudini.so",
    "/system/lib/arm",
)

# Alternates for images that place the same component elsewhere.
REQUIRED_ALTERNATES: dict[str, tuple[str, ...]] = {
    "/system/bin/audioserver": ("/system/bin/mediaserver",),
    "/system/lib/libsurfaceflinger.so": ("/system/lib64/libsurfaceflinger.so",),
    "/system/lib/libaudioflinger.so": ("/system/lib64/libaudioflinger.so",),
    "/system/lib/libEGL.so": ("/system/lib64/libEGL.so",),
    "/system/lib/libGLESv2.so": ("/system/lib64/libGLESv2.so",),
    "/system/lib/libgbm.so": ("/system/lib64/libgbm.so",),
    "/system/lib/libhoudini.so": ("/system/lib64/libhoudini.so",),
    "/system/lib/arm": ("/system/lib64/arm64",),
}

# Kernel modules that must survive: the guest boots off virtio.
VIRTIO_MODULE_PREFIXES: tuple[str, ...] = ("virtio", "9p", "9pnet")

MODULE_DIRS: tuple[str, ...] = (
    "/system/lib/modules",
    "/vendor/lib/modules",
    "/lib/modules",
)


@dataclass
class CookReport:
    """What a cooking run removed, kept, and produced."""

    removed: list[str] = field(default_factory=list)
    kept: list[str] = field(default_factory=list)
    missing: list[str] = field(default_factory=list)
    virtio_modules: list[str] = field(default_factory=list)
    source_bytes: int = 0
    output_path: str = ""
    output_bytes: int = 0
    output_format: str = "ext4"

    @property
    def removed_count(self) -> int:
        return len(self.removed)

    @property
    def savings(self) -> float:
        """Fraction of the source size the output saved (0.0-1.0)."""
        if not self.source_bytes:
            return 0.0
        return 1.0 - (self.output_bytes / self.source_bytes)

    def as_dict(self) -> dict:
        return {
            "removed": self.removed,
            "removed_count": self.removed_count,
            "kept": self.kept,
            "missing": self.missing,
            "virtio_modules": self.virtio_modules,
            "source_bytes": self.source_bytes,
            "output": self.output_path,
            "output_bytes": self.output_bytes,
            "output_format": self.output_format,
            "savings": round(self.savings, 4),
        }


def bloat_names() -> frozenset[str]:
    """Every app basename the optional ``bloat`` pass removes."""
    return GAPPS | PHONE_TABLET | RADIO_APPS | SETUP_WIZARD


def wizard_names() -> frozenset[str]:
    """The app basenames the default pass removes.

    The first-run wizards plus the taskbar shell, so a fresh data partition
    boots into the one remaining launcher with no chooser.
    """
    return SETUP_WIZARD | CONSOLE_SHELL


def strip_apps(img: Ext4Image, names: frozenset[str], report: CookReport) -> None:
    """Delete app directories under :data:`APP_ROOTS` whose name is in *names*."""
    wanted = {n.lower() for n in names}
    for root in APP_ROOTS:
        if not img.is_dir(root):
            continue
        for entry in img.listdir(root):
            if entry.lower() in wanted:
                path = f"{root}/{entry}"
                img.rm_rf(path)
                report.removed.append(path)


def strip_files(img: Ext4Image, paths: tuple[str, ...], report: CookReport) -> None:
    """Delete the specific files in *paths* that exist."""
    for path in paths:
        if img.exists(path):
            img.rm_rf(path)
            report.removed.append(path)


def find_virtio_modules(img: Ext4Image) -> list[str]:
    """Return the virtio/9p kernel modules present in the image."""
    found: list[str] = []
    for moddir in MODULE_DIRS:
        if not img.is_dir(moddir):
            continue
        for entry in img.listdir(moddir):
            if entry.lower().startswith(VIRTIO_MODULE_PREFIXES):
                found.append(f"{moddir}/{entry}")
    return sorted(found)


def check_required(img: Ext4Image, report: CookReport) -> None:
    """Fill ``report.kept``/``report.missing`` from :data:`REQUIRED_PATHS`."""
    for path in REQUIRED_PATHS:
        if img.exists(path):
            report.kept.append(path)
            continue
        alternate = next(
            (p for p in REQUIRED_ALTERNATES.get(path, ()) if img.exists(p)), None)
        if alternate:
            report.kept.append(alternate)
        else:
            report.missing.append(path)


def export_tree(img: Ext4Image, dest_dir: str) -> None:
    """Copy the whole filesystem out to *dest_dir* with ``debugfs rdump``."""
    require_tool("debugfs")
    os.makedirs(dest_dir, exist_ok=True)
    run(["debugfs", "-R", f"rdump / {dest_dir}", img.path])


def make_squashfs(tree_dir: str, dest: str, *, compression: str = "zstd") -> str:
    """Pack *tree_dir* into a read-only squashfs at *dest*."""
    require_tool("mksquashfs")
    run([
        "mksquashfs", tree_dir, dest,
        "-noappend", "-all-root", "-no-progress",
        "-comp", compression,
    ])
    return dest


def cook_image(
    image: str,
    output: str,
    *,
    fmt: str = "qcow2",
    strip_extra: tuple[str, ...] = (),
    keep_extra: tuple[str, ...] = (),
    strict: bool = False,
    bloat: bool = False,
    workdir: str | None = None,
) -> CookReport:
    """Strip *image* in place and write a slimmed copy to *output*.

    ``fmt`` is ``qcow2`` (compressed, the default), ``ext4`` (a raw copy of the
    slimmed filesystem) or ``squashfs`` (read-only packing, for a system
    partition that never needs to be written).

    The default pass removes only the first-run wizards.  ``bloat`` adds the
    phone/Google/radio userland; it is opt-in because removing that set has
    been observed to leave the Android-x86 7.1 test image spinning on the boot
    animation, and an image that boots matters more than a small one.
    """
    if fmt not in ("qcow2", "ext4", "squashfs"):
        raise ImageError(f"unsupported output format '{fmt}'")
    if not os.path.exists(image):
        raise ImageError(f"no such image: {image}")

    report = CookReport(source_bytes=os.path.getsize(image), output_format=fmt)
    names = (bloat_names() if bloat else wizard_names()) | set(strip_extra)

    with Ext4Image(image, readonly=False) as img:
        strip_apps(img, frozenset(names), report)
        if bloat:
            strip_files(img, RADIO_FILES, report)
        for path in keep_extra:
            if img.exists(path):
                report.kept.append(path)
            else:
                report.missing.append(path)
        report.virtio_modules = find_virtio_modules(img)
        check_required(img, report)
        img.flush()

    if strict and report.missing:
        raise ImageError(
            "required components are missing from the image: "
            + ", ".join(report.missing))

    os.makedirs(os.path.dirname(os.path.abspath(output)) or ".", exist_ok=True)
    if fmt == "ext4":
        shutil.copyfile(image, output)
    elif fmt == "qcow2":
        qcow2.convert(image, output, fmt="qcow2", compress=True, sparse=True)
    else:
        tmp = workdir or tempfile.mkdtemp(prefix="bouya-squash-")
        try:
            tree = os.path.join(tmp, "root")
            export_tree(Ext4Image(image, readonly=True), tree)
            make_squashfs(tree, output)
        finally:
            if workdir is None:
                shutil.rmtree(tmp, ignore_errors=True)

    report.output_path = output
    report.output_bytes = os.path.getsize(output)
    return report
