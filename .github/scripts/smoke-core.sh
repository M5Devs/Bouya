#!/bin/sh
#
# Boot a staged bouya-core and confirm it reaches the QMP handshake.
#
# This catches a class of failure that "-device help" does not: the binary can
# list its devices and still be unable to start a machine because its firmware
# bundle is missing.  The script exits non-zero unless the core answers
# query-status over QMP.
#
# Usage: smoke-core.sh <path-to-bouya-core>

set -eu

core="${1:?usage: smoke-core.sh <path-to-bouya-core>}"
if [ ! -x "$core" ]; then
    echo "smoke-core: $core is missing or not executable" >&2
    exit 1
fi

work="$(mktemp -d)"
sock="$work/qmp.sock"
log="$work/core.log"
pid=

cleanup() {
    if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    fi
    rm -rf "$work"
}
trap cleanup EXIT INT TERM

# -serial none keeps the guest quiet; TCG is used because hosted runners have
# no /dev/kvm.  The user-mode netdev is added so a build without libslirp fails
# here rather than in the field, where ADB forwarding silently degrades.  The
# GPU device is required because the front-end mirrors its scanout, and
# -bouya-fb is the transport it reads.
"$core" \
    -M q35 -accel tcg -smp 1 -m 128 \
    -display none -no-reboot -serial none \
    -device virtio-gpu-pci \
    -netdev user,id=n0,hostfwd=tcp::5555-:5555 \
    -device virtio-net-pci,netdev=n0 \
    -bouya-fb "$work/frames.bin" \
    -qmp "unix:$sock,server=on,wait=off" \
    >"$log" 2>&1 &
pid=$!

# The accelerated device is optional at build time, so report it instead of
# requiring it; the front-end picks it up at runtime when it is present.
if "$core" -device help 2>/dev/null | grep -q virtio-gpu-gl-pci; then
    echo "smoke-core: virgl device virtio-gpu-gl-pci is available"
else
    echo "smoke-core: core built without virgl; software virtio-gpu-pci only"
fi

# The socket appears once the machine is built; the handshake then has to
# succeed.  Poll rather than sleep a fixed amount so a slow runner still passes.
python3 - "$sock" "$work/frame.ppm" "$work/frames.bin" <<'PY'
import json, os, socket, struct, sys, time

sock_path = sys.argv[1]
frame_path = sys.argv[2]
frames_path = sys.argv[3]
deadline = time.time() + 30

while time.time() < deadline:
    if os.path.exists(sock_path):
        try:
            conn = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            conn.settimeout(10)
            conn.connect(sock_path)
            break
        except OSError:
            conn = None
    time.sleep(0.25)
else:
    sys.exit("smoke-core: the QMP socket never appeared")

def read_reply():
    buf = b""
    while b"\n" not in buf:
        chunk = conn.recv(4096)
        if not chunk:
            raise SystemExit("smoke-core: the core closed the connection")
        buf += chunk
    return json.loads(buf.split(b"\n", 1)[0])

try:
    read_reply()  # greeting
    conn.sendall(json.dumps({"execute": "qmp_capabilities"}).encode() + b"\n")
    read_reply()
    conn.sendall(json.dumps({"execute": "query-status"}).encode() + b"\n")
    reply = read_reply()

    # Confirm slirp accepted the host-forward rule.  "info usernet" lists the
    # active user-mode network state, including hostfwd entries.
    conn.sendall(json.dumps({
        "execute": "human-monitor-command",
        "arguments": {"command-line": "info usernet"},
    }).encode() + b"\n")
    usernet = read_reply()

    # The front-end mirrors the guest by polling screendump, so a core that
    # cannot write one would leave the Bouya window blank.
    conn.sendall(json.dumps({
        "execute": "screendump",
        "arguments": {"filename": frame_path},
    }).encode() + b"\n")
    shot = read_reply()
finally:
    conn.close()

if "return" not in reply:
    raise SystemExit("smoke-core: query-status failed: %s" % reply)
if "return" not in usernet or "5555" not in usernet["return"]:
    raise SystemExit("smoke-core: user netdev hostfwd missing: %s" % usernet)

if "return" not in shot:
    raise SystemExit("smoke-core: screendump failed: %s" % shot)
with open(frame_path, "rb") as handle:
    magic = handle.read(2)
if magic != b"P6":
    raise SystemExit("smoke-core: screendump is not a binary PPM: %r" % magic)

# The front-end reads frames from the shared file rather than asking for
# screendumps, so the transport has to publish real pixels.
header = struct.Struct("<IIIIIIIIIIQQQQQ")
deadline = time.time() + 20
while time.time() < deadline:
    if os.path.exists(frames_path) and os.path.getsize(frames_path) >= 80:
        with open(frames_path, "rb") as handle:
            raw = handle.read(128)
        (magic, version, header_size, slot_count, width, height, stride,
         fmt, flags, write_index, frame_count, write_seq, ts, slots_offset,
         _reserved) = header.unpack(raw[:80])
        if magic == 0x31424642 and frame_count > 0 and width > 0:
            break
    time.sleep(0.25)
else:
    raise SystemExit("smoke-core: -bouya-fb published no frames")

with open(frames_path, "rb") as handle:
    data = handle.read()
slots = struct.unpack("<" + "QQQ" * slot_count,
                      data[slots_offset:slots_offset + 24 * slot_count])
offset, size = slots[3 * write_index + 1], slots[3 * write_index + 2]
pixels = data[offset:offset + size]
if len(pixels) < stride * height:
    raise SystemExit("smoke-core: -bouya-fb slot is truncated")
if not any(pixels[i] for i in range(0, min(len(pixels), 1 << 20), 997)):
    raise SystemExit("smoke-core: -bouya-fb published an all-black frame")

print("smoke-core: ok, status =", reply["return"].get("status"))
print("smoke-core: user netdev hostfwd 5555 is active")
print("smoke-core: screendump wrote a valid PPM frame")
print("smoke-core: -bouya-fb streamed %dx%d after %d frames"
      % (width, height, frame_count))
PY
