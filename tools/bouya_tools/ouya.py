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

"""Turn a cooked Android image into an OUYA-shaped console.

Three things make the difference between "Android boots" and "OUYA games
launch":

* the device identity.  THD titles and the OUYA framework check
  ``ro.product.model``/``ro.board.platform`` before enabling console UI and
  Tegra-specific effects;
* a launcher that comes up on its own, so the console is usable without a
  keyboard;
* somewhere for the store and entitlement calls to go.  The guest is pointed
  at the host through the slirp gateway address, where
  :mod:`bouya_tools.ouyastore` answers them.

Everything here edits the image offline with ``debugfs`` (see
:mod:`bouya_tools.ext4`); nothing is mounted.
"""

from __future__ import annotations

from dataclasses import dataclass, field

from .android import BuildProp
from .errors import ImageError
from .ext4 import Ext4Image

# The slirp gateway address: from inside the guest this is the host's loopback,
# so a mock server bound to 127.0.0.1 on the host is reachable here.
DEFAULT_GATEWAY = "10.0.2.2"
DEFAULT_STORE_PORT = 8099
DEFAULT_STORE_URL = f"http://{DEFAULT_GATEWAY}:{DEFAULT_STORE_PORT}"

DEFAULT_LAUNCHER = "tv.ouya.console.launcher"

# Hostnames OUYA titles and the framework resolve for store, entitlement and
# receipt traffic.  They are redirected to the local mock so the console works
# with no network at all.
OUYA_HOSTS: tuple[str, ...] = (
    "api.ouya.tv",
    "store.ouya.tv",
    "devs.ouya.tv",
    "cdn.ouya.tv",
    "purchase.ouya.tv",
    "entitlements.ouya.tv",
    "www.ouya.tv",
    "ouya.tv",
)

HOSTS_PATH = "/system/etc/hosts"
CONSOLE_DIR = "/system/etc/bouya"
CONSOLE_CONF = f"{CONSOLE_DIR}/console.conf"
AUTOBOOT_SCRIPT = f"{CONSOLE_DIR}/autoboot.sh"
AUTOBOOT_RC = "/system/etc/init/bouya-console.rc"
GL_SPOOF_ENV = f"{CONSOLE_DIR}/gl-spoof.env"
FIRST_BOOT_SCRIPT = f"{CONSOLE_DIR}/first-boot.sh"
FIRST_BOOT_RC = "/system/etc/init/bouya-first-boot.rc"

# A console boots into its launcher, not into a phone's first-run flow.  The
# wizard apps themselves are removed by :mod:`bouya_tools.oscook`; these
# properties are the framework's side of the same decision.
CONSOLE_BOOT_PROPS: dict[str, str] = {
    "ro.setupwizard.mode": "DISABLED",
    "ro.setupwizard.wifi_required": "false",
    "ro.lockscreen.disable.default": "true",
    "ro.bouya.console": "1",
}

# OUYA shipped a Tegra 3 (T30L) with 1 GiB of RAM, a 1280x720 panel and
# GLES 2.0.  Reporting the same identity is what makes THD builds pick their
# console path instead of the phone path.
OUYA_TEGRA3_PROPS: dict[str, str] = {
    "ro.product.brand": "OUYA",
    "ro.product.manufacturer": "OUYA",
    "ro.product.model": "OUYA",
    "ro.product.device": "ouya",
    "ro.product.name": "ouya",
    "ro.product.board": "cardhu",
    "ro.product.cpu.abi": "x86_64",
    "ro.product.cpu.abilist": "x86_64,x86,armeabi-v7a,armeabi",
    "ro.product.cpu.abilist32": "x86,armeabi-v7a,armeabi",
    "ro.product.cpu.abilist64": "x86_64",
    "ro.build.characteristics": "tv",
    "ro.board.platform": "tegra",
    "ro.hardware": "tegra",
    "ro.hardware.egl": "tegra",
    "ro.opengles.version": "131072",
    "ro.sf.lcd_density": "160",
    "ro.ouya.product": "ouya",
    "ro.ouya.console": "true",
    "ro.ouya.model": "OUYA",
    "ro.ouya.manufacturer": "OUYA",
    # ARM bridge: OUYA titles ship armeabi-v7a only.
    "ro.dalvik.vm.native.bridge": "libhoudini.so",
    "ro.dalvik.vm.isa.arm": "x86",
    "ro.dalvik.vm.isa.arm64": "x86_64",
    "ro.enable.native.bridge.exec": "1",
}

GL_SPOOF_BODY = """\
# Bouya GL spoof for THD titles.
#
# The guest's Mesa accepts these two overrides, which is what the Tegra
# detection in most THD builds looks at after the build.prop check:
MESA_GL_VERSION_OVERRIDE=3.3
MESA_GLSL_VERSION_OVERRIDE=330
#
# The renderer/vendor *strings* come from the host GL driver through virgl and
# cannot be rewritten from inside the guest.  Spoofing those requires a host
# driver that reports the desired strings (or a virgl build with them patched
# in); Bouya documents this rather than pretending otherwise.
"""


@dataclass
class ProvisionReport:
    """What a provisioning run changed."""

    profile: str = ""
    props_changed: dict[str, str] = field(default_factory=dict)
    hosts_added: list[str] = field(default_factory=list)
    files_written: list[str] = field(default_factory=list)
    launcher: str = ""
    store_url: str = ""
    stub_apk: str = ""

    def as_dict(self) -> dict:
        return {
            "profile": self.profile,
            "props_changed": self.props_changed,
            "hosts_added": self.hosts_added,
            "files_written": self.files_written,
            "launcher": self.launcher,
            "store_url": self.store_url,
            "stub_apk": self.stub_apk,
        }


def build_prop_path(img: Ext4Image) -> str:
    """Return the build.prop the image actually uses."""
    for candidate in ("/system/build.prop", "/build.prop", "/vendor/build.prop"):
        if img.exists(candidate):
            return candidate
    return "/system/build.prop"


def apply_profile(
    img: Ext4Image,
    *,
    store_url: str = DEFAULT_STORE_URL,
    extra_props: dict[str, str] | None = None,
) -> dict[str, str]:
    """Write the OUYA/Tegra 3 identity into ``build.prop``.

    Returns the properties whose value actually changed.
    """
    path = build_prop_path(img)
    text = img.read_file(path) if img.exists(path) else b""
    prop = BuildProp.from_bytes(text)
    before = prop.as_dict()

    values = dict(OUYA_TEGRA3_PROPS)
    values.update(CONSOLE_BOOT_PROPS)
    values["ro.ouya.store.url"] = store_url
    if extra_props:
        values.update(extra_props)

    prop.update(values, comment="Bouya console profile (ouya-tegra3)")
    img.write_file(path, prop.to_bytes(), mode=0o644)
    return {k: v for k, v in values.items() if before.get(k) != v}


def _hosts_redirect(line: str, hostnames: set[str]) -> bool:
    """True if *line* maps one of *hostnames*."""
    body = line.split("#", 1)[0].strip()
    if not body:
        return False
    parts = body.split()
    return len(parts) >= 2 and any(p in hostnames for p in parts[1:])


def write_hosts(
    img: Ext4Image,
    *,
    hostnames: tuple[str, ...] = OUYA_HOSTS,
    address: str = DEFAULT_GATEWAY,
    path: str = HOSTS_PATH,
) -> list[str]:
    """Point *hostnames* at *address* in the guest's ``/etc/hosts``.

    Existing entries for those names are replaced, so running the tool twice
    does not accumulate duplicates.  Returns the lines that were added.
    """
    wanted = set(hostnames)
    if img.exists(path):
        existing = img.read_file(path).decode("utf-8", "replace").splitlines()
    else:
        existing = ["127.0.0.1 localhost", "::1 localhost"]

    kept = [line for line in existing if not _hosts_redirect(line, wanted)]
    added = [f"{address} {name}" for name in hostnames]
    img.write_file(path, ("\n".join(kept + added) + "\n").encode(), mode=0o644)
    return added


def write_console_conf(
    img: Ext4Image,
    *,
    launcher: str = DEFAULT_LAUNCHER,
    store_url: str = DEFAULT_STORE_URL,
) -> str:
    """Write the console configuration and the auto-boot launcher script."""
    img.mkdir_p(CONSOLE_DIR)
    conf = (
        "# Bouya console configuration\n"
        "# Written by tools/ouya_provision.py\n"
        f"profile=ouya-tegra3\n"
        f"launcher={launcher}\n"
        "autoboot=1\n"
        f"store.url={store_url}\n"
    )
    img.write_file(CONSOLE_CONF, conf.encode(), mode=0o644)

    script = (
        "#!/system/bin/sh\n"
        "# Bouya console auto-boot: start the launcher once the framework is up.\n"
        "pkg=$(getprop ro.bouya.launcher)\n"
        '[ -n "$pkg" ] || pkg=' + launcher + "\n"
        '[ -n "$pkg" ] || exit 0\n'
        'am start -a android.intent.action.MAIN '
        '-c android.intent.category.LAUNCHER -n "$pkg" >/dev/null 2>&1\n'
    )
    img.write_file(AUTOBOOT_SCRIPT, script.encode(), mode=0o755)

    rc = (
        "# Bouya console auto-boot\n"
        "on property:sys.boot_completed=1\n"
        f"    setprop persist.bouya.launcher {launcher}\n"
        f"    exec - root root -- /system/bin/sh {AUTOBOOT_SCRIPT}\n"
    )
    img.mkdir_p("/system/etc/init")
    img.write_file(AUTOBOOT_RC, rc.encode(), mode=0o644)
    return CONSOLE_CONF


FIRST_BOOT_BODY = """\
#!/system/bin/sh
# Bouya first-boot provisioning, written by tools/ouya_provision.py.
#
# The setup wizard apps are stripped from /system and build.prop disables the
# wizard mode, but the flags the framework checks live in the settings
# database on /data -- which a cooked image boots as a fresh tmpfs.  Seeding
# them here, on every boot, is what makes the console come up on the launcher
# instead of the welcome screen.  Every command is idempotent.

settings put global device_provisioned 1
settings put secure user_setup_complete 1
settings put secure user_setup_personalization_state 1

# No lock screen, no screen timeout: a console is always on.
settings put secure lockscreen.disabled 1
settings put secure lock_screen_lock_after_timeout 0
settings put secure screensaver_enabled 0
settings put system screen_off_timeout 2147483647
settings put global stay_on_while_plugged_in 7
locksettings set-disabled true 2>/dev/null
wm dismiss-keyguard 2>/dev/null

launcher='%LAUNCHER%'

# Android 7.1 cannot pin a default HOME, so the console launcher is started by
# name.  The image carries no competing HOME app, so no chooser intervenes.
am start -n "$launcher/.Launcher" >/dev/null 2>&1 \
    || monkey -p "$launcher" -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1
"""

FIRST_BOOT_RC_BODY = """\
# Bouya first-boot provisioning
on property:sys.boot_completed=1
    setprop persist.bouya.launcher %LAUNCHER%
    exec - root root -- /system/bin/sh %SCRIPT%
"""


def write_first_boot(img: Ext4Image, *, launcher: str = DEFAULT_LAUNCHER) -> list[str]:
    """Write the script and init hook that skip the wizard and lock screen."""
    img.mkdir_p(CONSOLE_DIR)
    script = FIRST_BOOT_BODY.replace("%LAUNCHER%", launcher)
    img.write_file(FIRST_BOOT_SCRIPT, script.encode(), mode=0o755)
    rc = FIRST_BOOT_RC_BODY.replace("%LAUNCHER%", launcher).replace(
        "%SCRIPT%", FIRST_BOOT_SCRIPT)
    img.mkdir_p("/system/etc/init")
    img.write_file(FIRST_BOOT_RC, rc.encode(), mode=0o644)
    return [FIRST_BOOT_SCRIPT, FIRST_BOOT_RC]


def write_gl_spoof(img: Ext4Image) -> str:
    """Write the guest-side GL override file used by THD titles."""
    img.mkdir_p(CONSOLE_DIR)
    img.write_file(GL_SPOOF_ENV, GL_SPOOF_BODY.encode(), mode=0o644)
    return GL_SPOOF_ENV


def install_stub_apk(img: Ext4Image, apk_path: str) -> str:
    """Install the OUYA framework stub APK as a privileged system app."""
    import os

    if not os.path.exists(apk_path):
        raise ImageError(f"no such APK: {apk_path}")
    target = "/system/priv-app/OuyaConsole/OuyaConsole.apk"
    img.copy_in(apk_path, target, mode=0o644)
    return target


def provision(
    image: str,
    *,
    launcher: str = DEFAULT_LAUNCHER,
    store_url: str = DEFAULT_STORE_URL,
    stub_apk: str | None = None,
    extra_props: dict[str, str] | None = None,
    hostnames: tuple[str, ...] = OUYA_HOSTS,
    address: str = DEFAULT_GATEWAY,
) -> ProvisionReport:
    """Apply the whole console profile to *image* in place."""
    report = ProvisionReport(
        profile="ouya-tegra3", launcher=launcher, store_url=store_url)
    with Ext4Image(image, readonly=False) as img:
        report.props_changed = apply_profile(
            img, store_url=store_url, extra_props=extra_props)
        report.hosts_added = write_hosts(
            img, hostnames=hostnames, address=address)
        report.files_written.append(write_console_conf(
            img, launcher=launcher, store_url=store_url))
        report.files_written.append(AUTOBOOT_SCRIPT)
        report.files_written.append(AUTOBOOT_RC)
        report.files_written.append(write_gl_spoof(img))
        report.files_written.extend(write_first_boot(img, launcher=launcher))
        if stub_apk:
            report.stub_apk = install_stub_apk(img, stub_apk)
            report.files_written.append(report.stub_apk)
        img.flush()
    return report
