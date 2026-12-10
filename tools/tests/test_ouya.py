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

"""Tests for the OUYA console profile and the offline store responder.

The provisioning tests run against a real ext4 image and read the result back
with ``debugfs``.  The store tests run the real HTTP server on an ephemeral
port and talk to it with ``urllib``.
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import threading
import urllib.error
import urllib.request

import pytest

from conftest import TOOLS_DIR, make_ext4, requires_e2fsprogs

from bouya_tools import ouya, ouyastore
from bouya_tools.android import BuildProp
from bouya_tools.errors import ImageError
from bouya_tools.ext4 import Ext4Image


@pytest.fixture
def android_image(tmp_path):
    return make_ext4(str(tmp_path / "system.img"), size_mb=32, tree={
        "/system/build.prop": (
            "ro.product.brand=Android-x86\n"
            "ro.product.model=Android-x86\n"
            "ro.build.version.sdk=25\n"
            "ro.build.version.release=7.1.2\n"),
        "/system/etc/hosts": "127.0.0.1 localhost\n",
        "/system/etc/init/.keep": "",
        "/system/bin/.keep": "",
    })


# ---------------------------------------------------------------------------
# build.prop profile
# ---------------------------------------------------------------------------

@requires_e2fsprogs
def test_profile_writes_ouya_identity(android_image):
    with Ext4Image(android_image, readonly=False) as img:
        changed = ouya.apply_profile(img)
        img.flush()

    with Ext4Image(android_image) as img:
        prop = BuildProp.from_bytes(img.read_file("/system/build.prop"))

    assert prop.get("ro.product.model") == "OUYA"
    assert prop.get("ro.product.manufacturer") == "OUYA"
    assert prop.get("ro.product.brand") == "OUYA"
    assert prop.get("ro.board.platform") == "tegra"
    assert prop.get("ro.hardware.egl") == "tegra"
    assert prop.get("ro.opengles.version") == "131072"
    assert prop.get("ro.ouya.console") == "true"
    assert prop.get("ro.dalvik.vm.native.bridge") == "libhoudini.so"
    assert prop.get("ro.ouya.store.url") == ouya.DEFAULT_STORE_URL
    # Unrelated properties are preserved.
    assert prop.get("ro.build.version.sdk") == "25"
    assert "ro.product.model" in changed


@requires_e2fsprogs
def test_profile_is_idempotent(android_image):
    with Ext4Image(android_image, readonly=False) as img:
        ouya.apply_profile(img)
        img.flush()

    with Ext4Image(android_image, readonly=False) as img:
        changed = ouya.apply_profile(img)
        img.flush()

    assert changed == {}, "second run should not change anything"


@requires_e2fsprogs
def test_extra_props_override_the_profile(android_image):
    with Ext4Image(android_image, readonly=False) as img:
        ouya.apply_profile(img, extra_props={"ro.product.model": "OUYA-CUSTOM"})
        img.flush()

    with Ext4Image(android_image) as img:
        prop = BuildProp.from_bytes(img.read_file("/system/build.prop"))
    assert prop.get("ro.product.model") == "OUYA-CUSTOM"


@requires_e2fsprogs
def test_build_prop_falls_back_to_root(android_image):
    with Ext4Image(android_image, readonly=False) as img:
        assert ouya.build_prop_path(img) == "/system/build.prop"


# ---------------------------------------------------------------------------
# hosts redirect
# ---------------------------------------------------------------------------

@requires_e2fsprogs
def test_hosts_redirect_is_written_and_idempotent(android_image):
    with Ext4Image(android_image, readonly=False) as img:
        added = ouya.write_hosts(img, hostnames=("api.ouya.tv", "store.ouya.tv"),
                                 address="10.0.2.2")
        img.flush()
        again = ouya.write_hosts(img, hostnames=("api.ouya.tv", "store.ouya.tv"),
                                 address="10.0.2.2")
        img.flush()

    assert added == ["10.0.2.2 api.ouya.tv", "10.0.2.2 store.ouya.tv"]
    assert again == added

    with Ext4Image(android_image) as img:
        text = img.read_file("/system/etc/hosts").decode()

    assert text.count("api.ouya.tv") == 1, "redirect must not duplicate"
    assert "127.0.0.1 localhost" in text, "existing entries are preserved"


@requires_e2fsprogs
def test_hosts_creates_the_file_when_missing(tmp_path):
    image = make_ext4(str(tmp_path / "no-hosts.img"), size_mb=24,
                      tree={"/system/build.prop": "ro.product.model=x\n"})
    with Ext4Image(image, readonly=False) as img:
        ouya.write_hosts(img, hostnames=("ouya.tv",))
        img.flush()
    with Ext4Image(image) as img:
        text = img.read_file("/system/etc/hosts").decode()
    assert "10.0.2.2 ouya.tv" in text
    assert "127.0.0.1 localhost" in text


# ---------------------------------------------------------------------------
# console launcher + GL spoof
# ---------------------------------------------------------------------------

@requires_e2fsprogs
def test_console_launcher_files(android_image):
    with Ext4Image(android_image, readonly=False) as img:
        ouya.write_console_conf(img, launcher="com.example.launcher")
        ouya.write_gl_spoof(img)
        img.flush()

    with Ext4Image(android_image) as img:
        conf = img.read_file(ouya.CONSOLE_CONF).decode()
        script = img.read_file(ouya.AUTOBOOT_SCRIPT).decode()
        rc = img.read_file(ouya.AUTOBOOT_RC).decode()
        gl = img.read_file(ouya.GL_SPOOF_ENV).decode()

    assert "launcher=com.example.launcher" in conf
    assert "autoboot=1" in conf
    assert "am start" in script and "com.example.launcher" in script
    assert "on property:sys.boot_completed=1" in rc
    assert "MESA_GL_VERSION_OVERRIDE=3.3" in gl


@requires_e2fsprogs
def test_first_boot_skips_wizard_and_lock_screen(android_image):
    with Ext4Image(android_image, readonly=False) as img:
        paths = ouya.write_first_boot(img, launcher="tv.ouya.console.launcher")
        img.flush()

    assert paths == [ouya.FIRST_BOOT_SCRIPT, ouya.FIRST_BOOT_RC]

    with Ext4Image(android_image) as img:
        script = img.read_file(ouya.FIRST_BOOT_SCRIPT).decode()
        rc = img.read_file(ouya.FIRST_BOOT_RC).decode()

    # Provisioning flags the framework reads before it shows the wizard.
    assert "settings put global device_provisioned 1" in script
    assert "settings put secure user_setup_complete 1" in script
    # No lock screen and no screen timeout on a console.
    assert "settings put secure lockscreen.disabled 1" in script
    assert "screen_off_timeout 2147483647" in script
    assert "locksettings set-disabled true" in script
    assert "stay_on_while_plugged_in" in script
    # The console launcher is started by name; no chooser can intervene.
    assert 'am start -n "$launcher/.Launcher"' in script
    assert "tv.ouya.console.launcher" in script
    assert "on property:sys.boot_completed=1" in rc
    assert ouya.FIRST_BOOT_SCRIPT in rc


@requires_e2fsprogs
def test_profile_disables_the_setup_wizard(android_image):
    with Ext4Image(android_image, readonly=False) as img:
        changed = ouya.apply_profile(img)
        img.flush()

    assert changed["ro.setupwizard.mode"] == "DISABLED"
    assert changed["ro.lockscreen.disable.default"] == "true"

    with Ext4Image(android_image) as img:
        prop = BuildProp.from_bytes(img.read_file("/system/build.prop"))

    assert prop.as_dict()["ro.setupwizard.mode"] == "DISABLED"


# ---------------------------------------------------------------------------
# full provision
# ---------------------------------------------------------------------------

@requires_e2fsprogs
def test_provision_report_covers_every_step(android_image):
    report = ouya.provision(android_image, launcher="tv.ouya.console.launcher")

    assert report.profile == "ouya-tegra3"
    assert report.props_changed["ro.product.model"] == "OUYA"
    assert len(report.hosts_added) == len(ouya.OUYA_HOSTS)
    assert ouya.CONSOLE_CONF in report.files_written
    assert ouya.GL_SPOOF_ENV in report.files_written
    assert report.stub_apk == ""

    data = report.as_dict()
    assert data["launcher"] == "tv.ouya.console.launcher"


@requires_e2fsprogs
def test_stub_apk_is_installed_as_a_system_app(android_image, tmp_path):
    apk = tmp_path / "OuyaConsole.apk"
    apk.write_bytes(b"PK\x03\x04stub")

    report = ouya.provision(android_image, stub_apk=str(apk))
    assert report.stub_apk == "/system/priv-app/OuyaConsole/OuyaConsole.apk"

    with Ext4Image(android_image) as img:
        assert img.read_file(report.stub_apk) == b"PK\x03\x04stub"


@requires_e2fsprogs
def test_missing_stub_apk_is_an_error(android_image, tmp_path):
    with pytest.raises(ImageError, match="no such APK"):
        ouya.provision(android_image, stub_apk=str(tmp_path / "absent.apk"))


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

@requires_e2fsprogs
def test_cli_show_profile():
    proc = subprocess.run(
        [sys.executable, os.path.join(TOOLS_DIR, "ouya_provision.py"),
         "--show-profile"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    assert proc.returncode == 0, proc.stderr
    assert "ro.product.model=OUYA" in proc.stdout
    assert "ro.board.platform=tegra" in proc.stdout


@requires_e2fsprogs
def test_cli_provisions_and_reports_json(android_image, tmp_path):
    proc = subprocess.run(
        [sys.executable, os.path.join(TOOLS_DIR, "ouya_provision.py"),
         "--image", android_image,
         "--launcher", "com.example.launcher",
         "--store-url", "http://10.0.2.2:9999",
         "--prop", "ro.debuggable=1",
         "--host", "extra.ouya.tv",
         "--json"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    assert proc.returncode == 0, proc.stderr

    report = json.loads(proc.stdout)
    assert report["launcher"] == "com.example.launcher"
    assert report["store_url"] == "http://10.0.2.2:9999"
    assert "10.0.2.2 extra.ouya.tv" in report["hosts_added"]
    assert report["props_changed"]["ro.debuggable"] == "1"

    with Ext4Image(android_image) as img:
        prop = BuildProp.from_bytes(img.read_file("/system/build.prop"))
    assert prop.get("ro.ouya.store.url") == "http://10.0.2.2:9999"


def test_cli_rejects_a_bad_prop(android_image):
    proc = subprocess.run(
        [sys.executable, os.path.join(TOOLS_DIR, "ouya_provision.py"),
         "--image", android_image, "--prop", "novalue"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    assert proc.returncode == 1
    assert "KEY=VALUE" in proc.stderr


# ---------------------------------------------------------------------------
# store responder (pure)
# ---------------------------------------------------------------------------

def test_responder_reports_every_title_as_owned():
    responder = ouyastore.StoreResponder()
    status, body = responder.respond("GET", "/api/v1/entitlements")
    assert status == 200
    assert body["success"] is True
    assert len(body["entitlements"]) == len(ouyastore.DEFAULT_GAMES)
    assert all(item["owned"] for item in body["entitlements"])


def test_responder_answers_purchase_from_the_body_uuid():
    responder = ouyastore.StoreResponder()
    target = ouyastore.DEFAULT_GAMES[2]
    status, body = responder.respond(
        "POST", "/api/v1/games/purchase",
        json.dumps({"uuid": target.uuid}).encode())
    assert status == 200
    assert body["entitlement"]["uuid"] == target.uuid
    assert body["entitlement"]["owned"] is True


def test_responder_validates_receipts():
    status, body = ouyastore.StoreResponder().respond(
        "POST", "/api/v1/receipts/validate", b"{}")
    assert status == 200 and body["valid"] is True


def test_responder_is_permissive_unless_strict():
    status, body = ouyastore.StoreResponder().respond("GET", "/some/unknown/endpoint")
    assert status == 200 and body["success"] is True

    status, body = ouyastore.StoreResponder(strict=True).respond(
        "GET", "/some/unknown/endpoint")
    assert status == 404 and body["success"] is False


# ---------------------------------------------------------------------------
# store responder (real HTTP)
# ---------------------------------------------------------------------------

@pytest.fixture
def store_server():
    server, log = ouyastore.serve(0)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    yield f"http://127.0.0.1:{server.server_address[1]}", log
    server.shutdown()
    server.server_close()
    thread.join(timeout=5)


def test_http_health_and_entitlements(store_server):
    base, log = store_server
    with urllib.request.urlopen(f"{base}/health", timeout=5) as resp:
        assert json.load(resp)["status"] == "ok"
    with urllib.request.urlopen(f"{base}/api/v1/entitlements", timeout=5) as resp:
        assert json.load(resp)["success"] is True
    assert "/health" in log.paths()
    assert "/api/v1/entitlements" in log.paths()


def test_http_purchase_post(store_server):
    base, _log = store_server
    uuid = ouyastore.DEFAULT_GAMES[0].uuid
    req = urllib.request.Request(
        f"{base}/api/v1/games/{uuid}/purchase",
        data=json.dumps({"uuid": uuid}).encode(),
        headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=5) as resp:
        body = json.load(resp)
    assert body["entitlement"]["uuid"] == uuid
    assert body["purchase"]["owned"] is True


def test_cli_check_mode_passes():
    proc = subprocess.run(
        [sys.executable, os.path.join(TOOLS_DIR, "ouya_store_mock.py"), "--check"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=60)
    assert proc.returncode == 0, proc.stdout + proc.stderr
    assert "ouya_store_mock: OK" in proc.stdout


def test_games_from_json(tmp_path):
    path = tmp_path / "games.json"
    path.write_text(json.dumps([{"uuid": "u1", "title": "One", "price_cents": 100}]))
    games = ouyastore.games_from_json(str(path))
    assert len(games) == 1 and games[0].title == "One" and games[0].price_cents == 100
